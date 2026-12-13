# Requirements, taken from the links we actually need

This file is the contract this line is built against. It was written after looking at five real
downlinks and at what SatDump already does with two of them, so that "modular" means something
specific instead of an adjective.

**The core is decoding.** A satellite is decoded well or badly: lock, sensitivity, and the rate at
which samples can be pushed. Everything below is judged by that, or by one of two secondary tests: it
removes a step the operator has to take, or it removes a way to be silently wrong.

**Status: none of the five links is implemented on this line yet, deliberately.** This file is the
target, not a record of work done. The code is still being assembled on top of 2.2.1, and the gaps
between it and the text below are listed at the end rather than hidden in it.

## The links, and the one thing each forces

| Link | Physical layer | What it forces that the others do not |
|---|---|---|
| **GK-2A UHRIT** | X-band, higher-order modulation (order and code rate to be confirmed from the ICD) | A **constellation as data** (a new modulation is a table, not a new stage); **AOS/VCDU** virtual-channel demux. Geostationary, so no Doppler -- which proves loop parameters must be stored per link, not shared |
| **FY-3 AHRPT (D/E/F/G)** | L-band 1704.5 MHz, 6 MS/s class, QPSK, Viterbi + RS | **APID -> instrument** mapping; one capture -> dozens of products |
| **FY-3D DPT** | QPSK, **150 Msym/s**, RRC 0.35, Viterbi + RS, file only | Performance and long unattended runs |
| **FY-3E DPT** | QPSK, **225 Msym/s**, **two demodulators in one pipeline** | Multi-chain parallelism sharing one front end; ~300 MS/s capture |
| **FY-4 LRIT** | BPSK, low rate; an encoder already exists | The **golden reference** (known bytes round-trip); the encrypted section; the simplest instrument |
| **FY-4B/4C HRIT** | DVB-S2, done | The reference for what "finished" looks like |

FY-3D DPT at 150 Msym/s and FY-3E DPT at 225 Msym/s (two streams) are the numbers everything about
performance is sized against: 2x oversampling means 300-450 MS/s of complex samples.

## What those links demand

### Signal layer

- **Wide acquisition**: `costas_max_offset` is order 1 MHz and a LEO pass sweeps it. Needs an
  acquisition stage (sweep / preamble detection) plus an adaptive loop bandwidth, not a fixed one.
- **Clock drift**: minutes at 225 Msym/s accumulate a timing error; fractional resampling and rate
  estimation, given that a recording's true sample rate is often unknown.
- **IQ imbalance / image rejection**: at 300 MHz of front end, the image and the DC spike are no
  longer cosmetic.

### Data layer

- **Gaps, duplicates, replay markers**: delayed playback comes from onboard storage. Frame
  continuity, dedup, and a gap record in the product manifest -- otherwise a user cannot tell a
  complete image from one missing rows.
- **Streaming**: hundreds of GB. Seek, chunk, resume after interruption, progress with an estimate.
- **The TLE of the recording, not of today**: a replay decoded hours later with the current TLE
  lands tens of kilometres off. This is correctness, not convenience.
- **Encryption and degradation**: FY-4 LRIT ships encrypted; GK-2A takes a key. With no key, decode
  what is clear and say which part is not.

### Use layer

- **Naming and a manifest** for dozens of products; the manifest doubles as provenance.
- **Interoperable output**: `.C10`, MERSI `.bin`, HDF5/NetCDF. A user hands results to other software.
- **Unattended operation**: start and stop on a pass, retry, stop before the disk fills.
- **Diagnostics, not `no lock`**: constellation, eye, EVM, spectrum, BER curve. Tuning a threshold
  requires seeing the thing the threshold is on.
- **A/B**: run twice, change one parameter, compare results and timings side by side.
- **VRAM budget and degradation**: 300 MS/s x float32 x several chains does not fit; chunk, half
  precision, or upload cs8 -- never crash.

## The model: one new downlink = three files, no host change

| File | Contents | Written by |
|---|---|---|
| `<satellite>.json` | frequencies, symbol rate, modulation and constellation table, RRC, loop and threshold values, frame type and code rate, key reference | operator, by clicking |
| `<instrument>.json` x N | packet layout, bit fields, channel table, line width, calibration table reference, product kind | operator, by clicking |
| a plugin DLL, only when an algorithm is missing | a new equaliser, a proprietary compression, a non-CCSDS frame | someone who writes code |

**Acceptance rule: if any of the five links needs a change in the host to run, the abstraction is
wrong and that is the bug to fix -- not something the user should work around.**

## The three stages that make it true

| Stage | In -> out | Driven by | Why it must stand alone |
|---|---|---|---|
| `records.unpack` | packets -> records (one instrument's measurements) | **data only**: bit layout, channel count, line width, sync word | This is the instrument plugin. Once it is generic, an instrument is a JSON file, not a DLL |
| `product.assemble` | records -> raster / series / table | data + optional geometry plugin | MERSI's 10-detector bowtie and the radar's range-gate x azimuth are algorithms; the assembly rules are data |
| `render.*` | raster -> PNG / calibrated / projected | data: palette, calibration table, projection | Already exists |

Consequences that are the reason for the split, not decoration:

- An instrument becomes something an operator can describe. A DLL is left for geometry that is
  genuinely an algorithm (radar binning, proprietary decompression).
- **Decode once, render many**: records on disk can be re-rendered with another palette or
  projection without re-demodulating. For a twenty-minute DPT recording that is the difference.
- Provenance lands on a layer: a wrong picture can be attributed to unpacking, assembly or palette.
- `product.assemble` must not be named after images. Raster, series, table -- or FY-3G's radar
  breaks the model a second time.

## Performance, sized by those numbers

| | Number | Consequence |
|---|---|---|
| FY-3D DPT | 150 Msym/s QPSK | ~300 MS/s complex; 2 GHz core = 6.7 cycles/sample, so the front end cannot run on the CPU |
| FY-3E DPT | 225 Msym/s x 2 | ~450+ MS/s; two chains must share one channeliser |
| Recording | 300 MB/s at cs8 | NVMe is fine; disk is not the bottleneck |
| GPU traffic | 2.4 GB/s float32 | Needs a discrete GPU; an iGPU is not enough |
| Viterbi output | ~300 Mbit/s | CPU with AVX2 is marginal; a GPU segment or a thread pool is needed |

So the GPU segment is the **demodulation front end** (mixer, matched filter, timing, carrier), with
one copy to the CPU after soft symbols -- not "FFT only" and not "the whole chain". That requires:

1. A `Buffer` kind that stays resident in device memory (backend handle + a view).
2. A runner that partitions a chain into GPU and CPU segments and copies only at their boundary,
   with the copy visible in the chain editor.
3. Per-stage shaders: the backend allocates, dispatches and synchronises; it does not know DSP.

## Customisation, narrowed to what it is

**The editor edits those two JSON files.** Three things, in this order of who uses them:

1. **Instrument tables** -- everyone, because it is how a new instrument appears.
2. **Device and link settings** -- everyone, as named presets.
3. **Chain wiring** -- advanced: pick stages, connect them, watch the bench.

An arbitrary dataflow graph is deliberately out of scope: DSP has state and latency, and a general
graph turns "why will it not lock" into an unanswerable question. A linear chain with taps covers
these five links.

## Acceleration is part of the contract: SSE / AVX / threads / Vulkan

Three accelerators, one rule: **a chain's answer must not depend on which of them is installed.**
Each is therefore a selection with a scalar, CPU, single-threaded default; a way to see what is live;
and a way to prove that turning it on did not change the decode. "Selectable" here means exactly
that, not "we compiled with `-march=native`".

### SIMD: SSE2, AVX2, AVX-512

Not one kernel -- a list, in order of what it costs at 300-450 MS/s:

| Kernel family | Where it is spent | Accuracy class |
|---|---|---|
| mixer / NCO | every sample, every chain | float, tolerance |
| FIR: RRC, halfband, decimating | every sample | float, tolerance |
| fractional resampler / delay line | every symbol, and the timing loop calls it | float, tolerance |
| sync correlator, preamble detector | every sample until lock | near-exact |
| Viterbi ACS, deinterleaver, RS syndrome | ~300 Mbit/s at DPT | **integer, bit-exact required** |
| LDPC min-sum | UHRIT, DVB-S2 | **integer, bit-exact required** |
| magnitude / log for spectrum and AGC | display and AGC | float, tolerance |

Requirements:

- **Four implementations of one function**, chosen once when a chain starts, never per block:
  `perf/simd = auto | none | sse2 | avx2 | avx512`, with `NADIR_SIMD` as an environment override for
  bisecting a difference between two machines.
- **`auto` stops at AVX2.** AVX-512 is opt-in: it downclocks, the number of machines that have it is
  small, and a default that is faster on one laptop and slower on another is not a default.
- **Per-file flags only** (`-mavx2` on that one translation unit). A binary built with `-mavx2`
  everywhere refuses to start on a pre-AVX2 machine, which is the exact bug "selectable" exists to
  avoid. Corollary: the scalar path is what the installer ships and what the tests run.
- **Alignment is the buffer's job, not the kernel's.** 64-byte-aligned storage, length a multiple of
  4 samples, plus a scalar tail. A kernel that assumes alignment and faults is worse than no kernel.
- **Bit-exact where the arithmetic is integer, tolerance where it is float**, and the tolerance is a
  number in the report, per kernel family -- not "close enough". Viterbi producing a different frame
  than scalar is a bug, not a rounding difference.
- **The regression test is `NADIR_SIMD=none`**: the same recording must give the same products
  (bit-exact for integer kernels, inside tolerance for float) as the fastest dispatch. If that test
  does not exist, no kernel ships as the default.
- **Reported**: `simd=avx2` in the About box and in every manifest line, so a result can be
  reproduced on the same dispatch or explained when it cannot.
- **Threshold to ship**: FIR and mixer >=3x scalar on AVX2 at 2048-sample blocks, Viterbi >=1.8x.
  Below that it stays an alternative, not the default.

### Threads

Three different kinds of parallelism, and conflating them is how this gets slower:

1. **Inside a stage, over one block** -- tile a 1M-sample block across cores. Legal only for
   block-independent kernels (FIR, mixer, correlator). A feedback loop (Gardner, Costas, AGC)
   tiled across samples produces a different answer, so it declares itself `Serial` and the runner
   never tiles it. The declaration is the whole mechanism: no heuristics, no guessing from the id.
2. **Between stages, over consecutive blocks** -- stage 3 on block *k* while stage 2 works on block
   *k+1*. Legal for every stage, including the serial ones, because each still sees its own blocks in
   order. This is where the real gain is at 300 MS/s, and the current runner cannot do it: it holds
   exactly two `Buffer`s and swaps them. A bounded queue per stage (a ring, depth 2-4) is the change.
3. **Between chains** -- FY-3E's two demodulators, two satellites, one channeliser. One stage
   instance per chain, never shared.

Requirements:

- `--threads N`, default `min(4, cores-1)`; `perf/threads` setting and `NADIR_THREADS` override.
- **Results do not change with thread count.** Threading reorders work, never samples; the same
  recording must produce the same bytes as the single-threaded run. Anything else is a bug to fix,
  not a tolerance to widen.
- **No mutable state at module scope.** Two instances of the same stage in one process must not see
  each other -- required by (3) above, and today each SDR plugin compiles its own `dsp.cpp`, so the
  FFT tables and windows live in module statics. Tables belong to the instance; a test runs two
  instances interleaved on two streams and compares against two sequential runs.
- **Cancellation between blocks and between tiles**, so a stop takes one block (<=100 ms at 6 MS/s)
  rather than the rest of the recording.
- **Backpressure is explicit**: queue depth, blocks dropped, and a "the consumer cannot keep up"
  status line. Silently dropping blocks at 300 MS/s is the failure mode that makes a result wrong
  without looking wrong.
- **Threshold to ship**: an existing 6 MS/s chain >=1.5x on 4 threads, and the DPT front end >=2x
  from stage pipelining alone -- before a GPU is bought to solve the same problem.

### Vulkan

The backend is a plugin and the host learns no DSP from it:

```
IDspBackend   prepare(plan) -> run(block) -> finish()     allocates, dispatches, synchronises
backends/cpu       today's code, one thread or the pool
backends/vulkan    compute shaders; each stage carries its own SPIR-V
backends/opencl    second backend, same interface, optional
```

Requirements:

- **Data stays in device memory between stages of a segment.** A `Buffer` kind that is a device
  handle plus a view; the runner partitions a chain into GPU and CPU segments at load time and copies
  **only at segment boundaries** -- for DPT, once, after soft symbols. A copy per stage erases the
  reason for the GPU; it is counted in bytes and shown in the metrics so it cannot happen quietly.
- **The GPU segment is the demodulation front end** (mixer, matched filter, timing, carrier) -- not
  "FFT only" and not "the whole chain". At 225 Msym/s x2 the CPU has 6.7 and then 3.3 cycles per
  sample, so the front end is the part that must leave.
- **A named card, a measured number**: FY-3D DPT (150 Msym/s) at >=1x real time on a mid-range
  discrete GPU, with the card and driver in the report. An integrated GPU is not covered by this
  line, and saying so is cheaper than a user discovering it.
- **Fallback is not an error**: loader absent, shader missing, device lost -> CPU path, chain
  continues, the log names the segment that fell back and why. Device loss resumes from the last
  completed block instead of restarting a twenty-minute run.
- **VRAM is budgeted before start**: compute the requirement, refuse with the number when it does not
  fit, and degrade by chunking, fp16, or uploading the device's native cs8 -- never by crashing.
- **Provenance carries the backend**: `backend=vulkan` on every product, and a chain can be pinned
  `calibrated on CPU` so that a result measured there does not silently move to a GPU path.
- **Same-output policy**: float kernels are compared against the CPU path on the golden recordings
  within a declared tolerance; integer kernels stay bit-exact. A backend that cannot meet it is not
  an option for that stage, and the runner falls back on its own.
- **OpenCL second, Vulkan first**: Vulkan ships on AMD, NVIDIA and Intel drivers already, one
  codebase covers all three, and compute can share a device with the display when the spectrum wants
  to be drawn from VRAM. OpenCL is kept as a second implementation of the same interface, not as a
  requirement.

### Rules that hold whatever is installed

- A chain in JSON never names a backend, a SIMD level or a thread count; that is the runner's
  business and a user's setting, not part of the document.
- Every accelerated path has a scalar path that produces the same answer. A missing kernel is a
  slowdown, never a refusal to run, and never a different picture.
- Every report line says what was actually used, because "it worked yesterday" is not a diagnosis.

## Beyond the five links

These do not come from any of the downlinks; they come from the software having to be usable and
maintainable by someone who is not its author.

- **Headless parity.** Everything the window can do, a command line can do: pick an input, pick a
  chain, run a file, write the products and the manifest. Unattended operation, batch processing and
  every CI test above depend on it, and it is also the honest way to test a chain.
- **Golden recordings.** A small set of captures with known-good products, checked into the repo or
  fetched by a script, that every change is run against. The FY-4 LRIT encoder gives one for free;
  the bench cannot exist without them.
- **A performance guard, not a performance wish.** The build measures cycles per sample on one fixed
  chain and fails when it regresses by more than 5%. Without it, "SIMD is selectable" becomes "SIMD
  was selectable in March".
- **Plugin discovery and reload.** Plugins are found in a directory beside the executable; adding,
  replacing or rebuilding one is picked up without restarting the application, and a plugin that
  fails to load appears in the list with its reason instead of vanishing.
- **A refused plugin says why.** Same compiler, same Qt, same ABI -- when one of those is wrong the
  message names which one, because "it does not appear" is the least useful failure in this design.
- **Offline by default.** No telemetry, no network call that is not an input. A TLE is a file the
  operator provides; a pass prediction that needs the internet is an optional extra, not a
  dependency.
- **Portable install.** The application runs from a folder, with or without an installer, and it says
  on the About page which plugin directory it actually read.
- **Every string in `lang/`, including a plugin's.** A new stage, field or error that only exists in
  English is a regression; the extractor already finds them, the rule is that it must find none.

## What the code does not have yet

Measured against the stage ABI as it stands (`IDspStage`, `Buffer`, `JsonPipeline`), these are
missing. Each one blocks something already promised above, which is why they are requirements and not
a wish list.

| Gap | Why it blocks | Lands in |
|---|---|---|
| **Blocks carry no sample index** | gap accounting, TLE at recording time, resume offsets, A/B alignment, product timestamps -- all four depend on knowing where in the stream a block sits | a block header (index, stream id, estimated wall clock) |
| **No buffer contract**: three `std::vector`s, two buffers, swapped | SIMD alignment, zero-allocation steady state, in-place/passthrough, device-resident data | `Buffer` + a pool owned by the runner |
| **A chain is one linear list** | FY-3E's two demodulators, and any 300 MHz capture with more than one signal | pipeline spec (branches from one input, or two inputs) |
| **No per-stage cost** | "why is it slow", the bench, A/B -- `metrics()` has no time in it | `metrics()` + runner |
| **No cancellation or timeout** | a twenty-minute DPT run cannot be stopped promptly, and one hung stage holds everything | runner |
| **No reconfigure without restart** | tuning a threshold costs the recording position, so nobody tunes | stage API + runner rewind |
| **Mutable module state** | two chains, two stage instances, one process -- and each SDR plugin statically links its own `dsp.cpp` | plugin rule + a two-instance test |
| **No native-format buffer** | a cu8 device is upconverted to float32 immediately: 2x the bytes at exactly the rate where bytes are the problem | `Types.h` (Iq8 kind) |
| **No precision policy** | nowhere says where fp16 is legal and where it is not | `StageInfo` |
| **No pre-flight budget** | nothing computes "this chain at this rate needs X MB and Y cores" before starting, so the failure arrives as a crash | runner + UI |
| **No provenance fields** | no place to record plugin versions, backend, SIMD set, TLE -- the manifest is promised but the data has nowhere to come from | `SessionConfig` + manifest |
| **Chain documents are unversioned** | they are user documents now, and a format change silently breaks the one they saved | pipeline JSON schema |
| **Products are not crash-safe** | a half-written PNG and a manifest that disagrees with it | outputs |

The three that unblock the most are also the cheapest: **a sample index on the block, a buffer with
an alignment and a capacity, and a timer on `metrics()`**. They are a header field, an allocator and
a `QElapsedTimer` -- and without them, gap accounting, the bench, A/B, resume, provenance and every
tuning story above stay unbuildable.

## Open questions

1. GK-2A UHRIT: modulation order, code rate, AOS frame size -- from the ICD.
2. FY-3E DPT: are the two demodulators two frequencies, two polarisations, or two sub-channels? It
   decides whether the model needs multi-input chains.
3. FY-3G: is the 300 MHz path its radar, and what is the product -- range-gate bins, or a
   reflectivity image?
4. Which instrument is the first `records.unpack` implementation: MERSI (image, well understood) or
   the radar (non-image, forces the model to be honest)?

## Acceptance, in order

**First, the ground everything else stands on. None of it is about a satellite:**

1. One command takes a recording and a chain and writes the products and a manifest that names the
   plugin versions, the backend and the SIMD set actually used.
2. The same recording run twice gives byte-identical products -- and so does a run with
   `NADIR_SIMD=none` against the fastest dispatch: bit-exact for the integer kernels, inside the
   declared tolerance for the float ones.
3. A block carries its index, so a manifest can say which samples produced which product and a
   resumed run continues at the right one instead of at the start.
4. A chain reports nanoseconds per stage per block, the runner stops within one block of being asked,
   and steady state allocates nothing.
5. `perf/simd`, `perf/threads`, `perf/backend` all take effect, all are reported, and a machine
   without AVX2 runs every chain in this file -- slower, not refused.
6. Two instances of one stage in one process do not see each other's state.

**Then the five links:**

7. A 20 GB recording of FY-3D DPT runs to completion, can be interrupted and resumed, and produces
   a manifest that says what it made and what it skipped.
8. That chain is described by `<satellite>.json` + `<instrument>.json`, with no host change.
9. Its front end runs as a GPU segment with one copy to the CPU, at no less than 1x real time on a
   named card -- and falls back to CPU with a line in the log when Vulkan is not there.
10. FY-4 LRIT round-trips through the existing encoder byte for byte.
11. FY-3E's two demodulators run as two chains sharing one channeliser, on a card that fits.
