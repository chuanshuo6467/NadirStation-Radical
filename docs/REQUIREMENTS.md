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

Contents: [who it is for](#who-this-is-for-and-on-what) · [the links](#the-links-and-the-one-thing-each-forces) ·
[what they demand](#what-those-links-demand) · [a season of running](#running-it-for-a-season) ·
[what a chain must not lose](#what-the-chain-must-not-lose) · [inputs from strangers](#inputs-from-strangers) ·
[plugins are code](#plugins-are-code-and-code-runs) · [the model](#the-model-one-new-downlink--three-files-no-host-change) ·
[acceleration](#acceleration-is-part-of-the-contract-sse--avx--threads--vulkan) ·
[shipping](#shipping-to-a-community) · [what is still missing](#what-the-code-does-not-have-yet) ·
[acceptance](#acceptance-in-order)

## Who this is for, and on what

This is an open-source receiver, not a demo tuned to one desk. The five links are the ones that drove
the design, not the ones it will be used for; **the measure of the architecture is a sixth link added
by someone else, without asking us.** Everything below is written for the four people who actually
use software like this.

| Who | What they have | What they must never be asked to do |
|---|---|---|
| **Operator** -- one SDR, one satellite | a laptop, Windows, no compiler | install a toolchain, edit a file by hand, read a stack trace |
| **Experimenter** -- writes chains and instrument tables | the same machine, patience for a text file | compile anything |
| **Plugin author** -- a new stage or driver | a compiler, quite possibly a different one | match our compiler and Qt version to be loadable |
| **Packager** -- a distro, a club, a school | a build farm, a policy, a slow link | audit a hundred dependencies or a service |

The hardware floor is a requirement, not an aspiration:

| | Floor | Comfortable | Why the floor is where it is |
|---|---|---|---|
| CPU | 4 cores, x86-64 (SSE2 is guaranteed by the architecture), 8 GB | AVX2 or AVX-512, 16 GB | a 6 MS/s chain must run in real time on a laptop that is also doing something else; the DPT links are outside this floor and say so |
| GPU | none | any Vulkan 1.1 device, integrated included | Vulkan is an optimisation; without it every chain still runs, slower |
| ARM | Linux arm64, NEON | -- | a Pi 5 with an RTL-SDR is a normal way to run this; NEON is the ARM floor exactly as SSE2 is the x86 one |
| Disk | 2x the recording size free | NVMe | 300 MB/s from a file input fills a laptop disk with no warning |

**Platforms: Windows 10/11 x64 and Linux x86-64 are supported; Linux arm64 and macOS are best-effort**
-- built and tested while someone maintains them, and never presented as supported when they are not.
A download that does not work is worse than no download, so a platform absent from CI is absent from
the download page.

Deliberately not required of anyone: an account, a network connection, a GPU, a compiler, admin
rights, or a particular vendor.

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
- **Doppler, tracked not merely tolerated**: a LEO pass at L band is a few tens of kHz with a rate of
  order 100 Hz/s at closest approach, which is more than a fixed loop can hold for a whole pass.
  Retune from the TLE per block, report the residual, and keep the parameters per link -- the
  geostationary case (UHRIT) needs none of this, which is why it cannot be a global setting.
- **Clock drift**: minutes at 225 Msym/s accumulate a timing error; fractional resampling and rate
  estimation, given that a recording's true sample rate is often unknown. The estimate is reported in
  **ppm**, because that number is the first thing to check when a lock dies halfway through.
- **Overload looks like signal**: a clipped ADC produces a spectrum that decodes briefly and fails
  later. Report the clip fraction and back the gain off before the pass is lost, live and on replay.
- **IQ imbalance / image rejection**: at 300 MHz of front end, the image and the DC spike are no
  longer cosmetic.
- **Pre-arm, because a pass is five minutes**: the device open, the chain built and validated, and the
  first block already flowing before AOS -- a twenty-second setup takes a seventh of the pass.
  End-to-end latency from sample to product is measured and reported, not guessed.

### Data layer

- **Gaps, duplicates, replay markers**: delayed playback comes from onboard storage. Frame
  continuity, dedup, and a gap record in the product manifest -- otherwise a user cannot tell a
  complete image from one missing rows.
- **Streaming**: hundreds of GB. Seek, chunk, resume after interruption, progress with an estimate.
- **A truncated recording is detectable, not mysterious.** A power cut, a full disk or a yanked USB
  leaves a file whose header claims more samples than exist -- and it arrives here from strangers all
  the time. Compare the header with the file length, decode what is there, and record where the data
  stops rather than reporting a decode failure with no cause.
- **The TLE of the recording, not of today**: a replay decoded hours later with the current TLE
  lands tens of kilometres off. This is correctness, not convenience.
- **A TLE has an age, and it is data.** Epoch, source, checksum and the object it was meant for are
  stored with the pass; a set older than a stated age produces a warning with the number of days, and
  no TLE means no geometry at all rather than a plausible guess. Same for the format: TLE text and OMM
  describe the same orbit, so the reader takes both.
- **Storage has a lifecycle, and it is never silent.** A pass at 300 MB/s is 40 GB one hour; the
  program says what a recording will take before it starts, preallocates where the filesystem needs it,
  and a retention policy that deletes anything is opt-in, per folder, with a preview of what it would
  remove.
- **Products get an index, because there will be thousands.** A local catalogue -- product, satellite,
  channel, instrument, pass, provenance -- so "what did I receive on 3 March, and with which chain" is
  a query rather than `ls` through twenty folders. It is a file, not a service.
- **Encryption and degradation**: FY-4 LRIT ships encrypted; GK-2A takes a key. With no key, decode
  what is clear and say which part is not.

### Use layer

- **Naming and a manifest** for dozens of products; the manifest doubles as provenance.
- **Geometry travels with the picture.** An imaging product carries its line time, scan geometry and
  the per-line latitude and longitude. A PNG without navigation is a photograph of the sky: it cannot
  be overlaid, compared with another pass, or handed to anyone as data.
- **Units and calibration.** Counts become radiance through a table whose provenance is recorded, and
  the product says which of the two it contains. A "calibrated" file with no stated unit is worse than
  an uncalibrated one, because it will be trusted.
- **Levels, defined.** L0 is bits and frames as received; L1 is calibrated, geolocated instrument
  data; L2 is derived products (SST, cloud mask, rain rate), which this line does not build and must
  not preclude. The README already claims Level-1 and Level-2, so the vocabulary needs a definition
  rather than a badge.
- **Never quietly below the instrument's bit depth.** Ten-bit channels rendered into an 8-bit PNG lose
  two bits and nobody notices, because the picture still looks right. Display and export default to a
  depth that keeps every code value, say so when a lossy format is chosen, and carry the depth in the
  metadata.
- **A quality mask travels with the pixels.** Saturated pixels, dead detectors, missing scan lines and
  fill values are part of the data, not something a later reader guesses from a black pixel. One mask
  per product, with the flags as a table, is enough and is what makes a product comparable between
  passes.
- **A product states its own quality.** Frames received against expected, per-virtual-channel counts,
  SNR and BER over the pass, missing lines, clip fraction: written into the manifest and the metadata,
  then a marginal image is labelled marginal instead of being trusted because it exists.
- **Interoperable output**: `.C10`, MERSI `.bin`, HDF5/NetCDF. A user hands results to other software.
- **Unattended operation**: start and stop on a pass, retry, stop before the disk fills.
- **Diagnostics, not `no lock`**: constellation, eye, EVM, spectrum, BER curve. Tuning a threshold
  requires seeing the thing the threshold is on.
- **A/B**: run twice, change one parameter, compare results and timings side by side.
- **VRAM budget and degradation**: 300 MS/s x float32 x several chains does not fit; chunk, half
  precision, or upload cs8 -- never crash.

## Running it for a season

A pass is ten minutes; a season is four hundred of them, on a machine that also does other things, run
by someone who will not read this file.

- **`--safe-mode` and `--no-plugins`.** When something breaks, the first question is whether a plugin
  did it. Starting with none of them, and with default settings, answers that in one line -- and it is
  the first thing a support thread should be able to ask for.
- **Settings carry a version, and unknown keys survive.** A newer build must not silently drop a key it
  does not know, and a downgrade must not eat the operator's configuration. Migrations are functions,
  applied in order, with a test per migration.
- **Portable mode**: a marker file beside the executable moves settings, logs and products under it, so
  a club laptop or a USB stick carries its own configuration instead of writing into somebody's
  AppData. The About page says which of the two is in use.
- **Scheduled passes are a plan, not a hope.** A pass list with a device assigned to each, conflicts
  detected before the antenna moves, and the pre-arm window from the signal section. With one SDR and
  two satellites overhead at once, the program says which one it is dropping instead of discovering it
  at AOS.
- **A device that disappears mid-pass is a normal event.** USB unplugged, network server gone, card
  removed: stop, keep the partial recording, write down why, and leave the chain loadable.
- **Thermal and clock state are measured and reported.** A laptop that throttles at minute four
  produces a pass that looks like a signal problem; the effective clock, and any GPU downclock, are
  recorded beside the timings so the manifest can be read correctly a month later.
- **An eight-hour soak, on a desk or in CI.** Memory flat, threads joined, file handles and GPU devices
  not growing. Unattended software is judged by hour eight, not minute one.
- **The package test runs on a clean machine**: no Qt installed, no compiler, a fresh user account.
  That one test catches the class of bug found today -- a release staging that copied the executable and
  forgot the plugins, which reads as a broken build rather than as a missing folder.

## What the chain must not lose

A monolith decodes; a chain of thirty stages is thirty chances to be slightly worse. These are the
tests that make "modular" mean *the same receiver*, not *a comparable one*.

- **Sensitivity, measured against the monolith.** On the same recording, within **0.2 dB Es/N0** of the
  pre-refactor implementation at the 99% frame threshold in [`THRESHOLDS.md`](THRESHOLDS.md). A tenth
  of a dB per boundary, thirty times, is a different receiver -- and nobody notices until a marginal
  pass fails at 03:00.
- **Block-size invariance.** Identical products at 4k, 64k and 1M samples per block. This one test
  catches the whole class of carving bugs: a filter that forgets its history, a resampler that restarts
  its phase, a timing loop that re-acquires, an AGC that settles per block, a frame sync that gives up
  at a boundary. Every stage that carries state has to survive a block edge, and the test is the only
  thing that proves it does.
- **Warm-up is stated, not hidden.** The first N samples of a chain are transient. N is reported per
  node, and transient output is not counted as a failed frame.
- **The same answer on both platforms.** CI runs the golden recordings on Windows and Linux and
  compares: bit-exact for integer kernels, inside the declared tolerance for float. Platform divergence
  within one project is the quietest bug in DSP.
- **One numeric policy, written once.** float32 on the signal path; float64 for filter design and for
  anything accumulated over a long window; integers only where the algorithm defines them (Viterbi
  metrics, LDPC messages, RS symbols). No stage changes width silently, and nothing accumulates in
  float32 for a whole pass.

## Inputs from strangers

Everything this program reads can come from someone else: chain documents, instrument tables,
recordings, key files, plugin manifests. That is the threat model -- not a network stack, but a file a
stranger sent.

- **A malformed document is a message, not a crash.** JSON documents, WAV and raw headers, the CCSDS
  packet parser and the instrument bit layout are fuzzed with a corpus in CI. A file from a stranger is
  the whole attack surface, and "it crashed" is the one bug report nobody can act on.
- **A bit layout is validated before it is trusted.** An instrument table declares offsets and widths;
  a wrong table must be refused with the field named, because a naive unpack reads past the buffer and
  a crash is the *good* outcome.
- **UTF-8 paths, C-locale numbers.** Chinese user directories are normal; a German locale writes `1,5`.
  A document has to parse the same on both. Two lines of code, and one class of bug report that never
  arrives.
- **Keys are never logged and never bundled**; a missing key is a degraded run with a named gap, not a
  failure.
- **A third-party stage that faults takes the process -- so say it.** Out-of-process plugins are the
  real answer and are not in this line; what is required is that the crash dump names the node and the
  plugin, and that the documentation states plainly that in-process plugins are trusted code.
- **Resource claims are checked before they are acted on.** A document asking for a 10^9-sample buffer,
  or a stage that allocates per sample, must be refused by the pre-flight budget with the number --
  not by the OOM killer five minutes into a pass.

## Plugins are code, and code runs

Nobody should discover this later, so it is written where it belongs: a plugin DLL is loaded into the
process and runs with the user's privileges. It can read the recordings, write anywhere the user can,
open the key file if there is one, and use the network. There is no sandbox and no honest way to call
the in-process path "safe". What can be done is to make the trust decision visible, bounded, and
expensive to get wrong by accident:

- **A plugin is a program you install.** Its trust is the trust of any executable: whoever wrote it can
  do what you can do. The place where plugins are added says this in one sentence, not in a legal page
  nobody reads.
- **The document format is the real security boundary.** A shared chain or instrument table is text and
  cannot execute anything. That is the practical reason to prefer JSON over a DLL, and the reason a
  sixth downlink should be a JSON pair rather than a build.
- **Loading is local and canonical.** Plugins come from one directory beside the executable, opened by
  canonical path; a path outside it is refused, `..` is refused, and a symlink that leaves the
  directory is refused. Nothing is fetched and loaded automatically, ever -- the index is a file the
  user chooses to read.
- **The first run names what it will load**: the plugin list with directory, version and hash, once,
  and again whenever that list changes. A trust decision that happens invisibly is not a decision.
- **Hashes come from a published file, not an authority.** `plugins/index.json` carries a sha256 per
  plugin. A plugin in the index whose hash matches gets no prompt; one that does not gets the path and
  the mismatch spelled out, and the choice stays with the user. There is no certificate authority here
  and no pretending of one.
- **DLL search order is hardened, because that is the Windows attack that actually happens**:
  `SetDefaultDllDirectories` with `LOAD_LIBRARY_SEARCH_DEFAULT_DIRS`, no dependency resolved through
  the current directory or `PATH`, and a plugin's own dependencies taken from its own folder.
- **The ABI check doubles as a safety check**: a DLL that is not a NADIR plugin is refused before any
  virtual call, so a stray or renamed library in the folder cannot be half-loaded.
- **Capabilities are disclosed, not enforced.** A manifest may declare `network`, `files:read`,
  `files:write`, `devices`; the list is shown when a plugin is added. Labelling it as disclosure keeps
  anyone from believing it is a permission system.
- **Out-of-process hosting is the answer for untrusted code, and it is not in this line.** If that
  future arrives, the shape is a separate host process with a narrow message boundary and a declared
  capability set -- not a "safe mode" checkbox that silently changes what a plugin can do.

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
| GPU traffic | 2.4 GB/s float32 per node, ~24 GB/s across the front end | borderline on an iGPU's ~83 GB/s of shared DDR5, comfortable on a discrete card -- a measurement, not a datasheet verdict |
| Viterbi output | ~300 Mbit/s | CPU with AVX2 is marginal; a GPU segment or a thread pool is needed |

So the GPU segment is the **demodulation front end** (mixer, matched filter, timing, carrier), with
one copy to the CPU after soft symbols -- not "FFT only" and not "the whole chain". That requires:

1. A `Buffer` kind that stays resident in device memory (backend handle + a view).
2. A runner that partitions a chain into GPU and CPU segments and copies only at their boundary,
   with the copy visible in the chain editor.
3. Per-stage shaders: the backend allocates, dispatches and synchronises; it does not know DSP.

## Customisation, narrowed to what it is

**The editor edits three things, in this order of who uses them:**

1. **Instrument tables** -- everyone, because it is how a new instrument appears.
2. **Device and link settings** -- everyone, as named presets.
3. **Chain wiring** -- on a canvas: place stages, connect their pins, watch the bench.

The third one is a **graph, and this line now builds one**. What was written here before -- "an
arbitrary dataflow graph is out of scope, DSP has state and latency, a general graph turns why-will-it-
not-lock into an unanswerable question" -- was right about the failure it feared and wrong about the
cause. The unanswerable version is the one with **uncontrolled scheduling**: nodes running in their
own threads, at their own rates, with no shared notion of which block is which, so a result depends on
timing. What makes a graph answerable is not its shape, it is its **clock**:

> Every node runs once per block index, in topological order. For block *k*, node A has seen blocks
> 0..k-1 and block *k*, always in that order, no matter how many threads exist.

That single rule keeps every node's state a function of the block index, makes the output
reproducible, bounds memory, and -- the reason it is worth adopting -- turns the parallelism we already
needed into a property of the topology instead of a special case: **two branches for the same block
run on two threads with no extra machinery.**

So the graph is in, with four rules that are not negotiable ([`GRAPH.md`](GRAPH.md) is the normative
version):

- **No cycles.** A feedback loop is inside a stage (Gardner, Costas, AGC live there); a cycle between
  stages is a different sample rate pretending to be one, and the editor refuses to close one.
- **Pins are typed** (`Iq`, `Soft`, `Bits`, `Bytes`, later `Records`, `Raster`). Dragging from an
  output lights only the inputs that can take it -- the type check the JSON validator already does,
  shown while wiring instead of after a failed run.
- **A join is only legal through an explicit sync node**, never by two wires meeting. Two branches
  that decimate differently arrive with different lengths; a `blocks.sync` node declares which clock
  the rest of the graph runs on. This is the one place a graph can lie to you, and it is closed.
- **A rate change is declared** (`1/N`, `N/1`) so the runner can size the queues before a sample
  flows, and the editor can show it on the wire.

Everything the linear chains already are, a graph still is: a linear chain is a graph with one path,
old documents load with a conversion rule, and the runner is the same runner. What this buys on the
five links is concrete, not aesthetic: **FY-3E's two demodulators** are two branches over one
channeliser; a 300 MHz capture with three signals is a channeliser fanning out to three chains; and
"run two demodulator settings on the same recording and compare" is a graph with two branches and two
output stages, which is the A/B test we asked for earlier, drawn instead of scripted.

What we do **not** take from Blueprint-style editors: imperative exec pins and side-effect ordering.
DSP stages here are pure functions of (state, block), so the order that matters is the data one. That
is a simplification, not a limitation -- it is what lets the same document be scheduled across threads,
measured per node, and exposed to a script.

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
  `perf/simd = auto | none | sse2 | avx2 | avx512 | neon`, with `NADIR_SIMD` as an environment override
  for bisecting a difference between two machines.
- **Per architecture, not per vendor.** x86-64's floor is SSE2 (guaranteed by the ISA); arm64's floor is
  NEON. Both are entries in the same dispatch table with the same kernels and the same tests, so a
  Raspberry Pi is a target of this code rather than a port of it -- and `auto` on arm64 selects NEON
  and nothing else, which is only expressible because the dispatch is a table rather than `#ifdef`s.
- **`auto` takes the highest level the binary has and the CPU reports -- AVX-512 included.** The
  reason AVX-512 was ever feared is Intel's server parts, where a 512-bit instruction drops the core
  clock for milliseconds afterwards. AMD Zen 4 and Zen 5 implement AVX-512 without that licence, so on
  those machines it is simply the fastest dispatch, and a rule that refuses it would be leaving the
  most common desktop CPU of the next few years on the table. `auto` therefore allows it on both
  vendors, and the choice is **measured rather than assumed**:
  - once per CPU signature, a ~50 ms micro-benchmark of the AVX-512 FIR kernel against AVX2 decides
    whether it is kept; below 1.15x sustained, that signature is remembered as AVX2, so the licence is
    paid once instead of on every start;
  - the outcome and its reason are recorded (`simd=avx512`, `simd=avx2 (measured)`), and `perf/simd`
    still overrides it by hand for a bisect.
- **Extensions are separate switches, because they buy different kernels**: `avx512f` for FFT, FIR
  and the mixer; `avx512bw`/`avx512vl` for masked tails and byte work; `avx512vbmi` (`vpermb`) for the
  deinterleaver; `vnni` (`vpdpbusd`) for LDPC min-sum accumulation; `gfni` for GF(2^8) multiply via a
  basis change, for RS syndromes. Each is required only if the CPU reports it, and each is measured
  before it is used.
- **AVX-512 removes the scalar tail**, which is not a detail: with masks a kernel has one code path
  for every length, so "bit-exact against scalar" becomes arguable by inspection instead of by a tail
  test.
- **Per-file flags only** (`-mavx2`, `-mavx512f -mavx512bw -mavx512vl` on those translation units).
  A binary built with `-mavx2` everywhere refuses to start on a pre-AVX2 machine, which is the exact
  bug "selectable" exists to avoid. Corollary: the scalar path is what the installer ships and what
  the tests run.
- **A build constraint worth writing down**: `target_clones` is not dependable on MinGW or MSVC, so
  each level is a separate translation unit behind an `extern "C"` entry, filled into a dispatch
  table by the loader -- not one function with attributes.
- **Alignment is the buffer's job, not the kernel's.** 64-byte-aligned storage, length a multiple of
  4 samples. A kernel that assumes alignment and faults is worse than no kernel.
- **Bit-exact where the arithmetic is integer, tolerance where it is float**, and the tolerance is a
  number in the report, per kernel family -- not "close enough". Viterbi producing a different frame
  than scalar is a bug, not a rounding difference.
- **The regression test is `NADIR_SIMD=none`**: the same recording must give the same products
  (bit-exact for integer kernels, inside tolerance for float) as the fastest dispatch. If that test
  does not exist, no kernel ships as the default. The matrix is `none`, `sse2`, `avx2`, `avx512` on a
  machine that has all four -- which is now a normal AMD desktop, and is the reason this is testable
  at all.
- **Reported**: `simd=avx2` in the About box and in every manifest line, so a result can be
  reproduced on the same dispatch or explained when it cannot.
- **Threshold to ship**: FIR and mixer >=3x scalar on AVX2 at 2048-sample blocks, >=4.5x scalar where
  AVX-512 has a full-width datapath (Zen 5, current Intel client), and >=1.15x over that CPU's own AVX2
  where it is double-pumped (Zen 4). Viterbi >=1.8x. Below that it stays an alternative, not the
  default.

**The first target machine is a Ryzen 7 8700G**: Zen 4, eight cores, AVX-512 present without the
frequency licence and with a 256-bit datapath (double-pumped), so the gain is real and modest. That is
precisely why the rule is "1.15x over AVX2, measured" rather than "AVX-512 is faster", and why the
four-level test matrix (`none`, `sse2`, `avx2`, `avx512`) can be run on the desk instead of argued
about in a CI document.
- **Threshold to ship**: FIR and mixer >=3x scalar on AVX2 at 2048-sample blocks, Viterbi >=1.8x.
  Below that it stays an alternative, not the default.

### Threads

Three different kinds of parallelism, and conflating them is how this gets slower:

1. **Across branches of the graph** -- two paths that share no node run on two threads for the same
   block index. With the graph this is not a special case, it is the topological order read as a
   schedule ([`GRAPH.md`](GRAPH.md)); the 300 MHz capture with three signals becomes three threads
   without anyone writing a scheduler.
2. **Between stages, over consecutive blocks** -- node 3 on block *k* while node 2 works on *k+1*.
   Legal for every stage, including the serial ones, because each still sees its own blocks in order.
   This is where the rest of the gain is at 300 MS/s, and it needs an edge depth of 2-4 rather than the
   two `Buffer`s the current runner swaps.
3. **Inside a stage, over one block** -- tile a 1M-sample block across cores. Legal only for
   block-independent kernels (FIR, mixer, correlator). A feedback loop (Gardner, Costas, AGC) tiled
   across samples produces a different answer, so it declares itself `Serial` and the runner never
   tiles it. The declaration is the whole mechanism: no heuristics, no guessing from the id.

Requirements:

- `--threads N`; `perf/threads` setting. **Built as opt-in, not as the default**: `N` workers run
  the graph only when asked (`--threads`, or `"threads"` in the document); everything else is the
  single-threaded loop, which is what every build before this did. The default flips when a real
  chain on a real recording says what it buys -- `GRAPH.md` has the bench numbers for two branches
  (2.52x on 4 workers), and a linear chain is the case that has not been measured yet.
- **Results do not change with thread count.** Threading reorders work, never samples; the same
  recording must produce the same bytes as the single-threaded run. Anything else is a bug to fix,
  not a tolerance to widen. *Checked: `tests/graph.cpp` runs the fork document on four workers and
  compares every node's output hash against one worker.*
- **Still missing**: `NADIR_THREADS` override, a settings-page control, cancellation between blocks
  (a stop waits for the pushed blocks to drain), a "consumer cannot keep up" status line (the queue
  backpressures instead of reporting), and (3) tiling inside a stage.
- **No mutable state at module scope.** Two instances of the same stage in one process must not see
  each other -- required by (1) and (2) above, and today each SDR plugin compiles its own `dsp.cpp`,
  so the FFT tables and windows live in module statics. Tables belong to the instance; a test runs two
  instances interleaved on two streams and compares against two sequential runs.
- **Cancellation between blocks and between tiles**, so a stop takes one block (<=100 ms at 6 MS/s)
  rather than the rest of the recording.
- **Backpressure is explicit**: edge depth, blocks dropped, and a "the consumer cannot keep up"
  status line. Silently dropping blocks at 300 MS/s is the failure mode that makes a result wrong
  without looking wrong.
- **Threshold to ship**: an existing 6 MS/s chain >=1.5x on 4 threads, and the DPT front end >=2x
  from the graph and edge depth alone -- before a GPU is bought to solve the same problem.

### Vulkan

The backend is a plugin and the host learns no DSP from it:

```
IDspBackend        upload / download / firComplex / release     owns memory, runs a named kernel
backends/cpu       today's code, one thread or the pool
plugins/backends/vulkan   compute shaders; fir.spv beside the plugin, built from fir.comp
backends/opencl    second backend, same interface, optional
```

**Built so far:** the Vulkan backend, one kernel (a complex FIR), and one stage that uses it when it
is worth using (`fir.rrc`, above 16384 samples, `backend: auto | cpu | vulkan`). Measured on an RTX
3060: 0.20 ms for a 64k-sample block against 5.9 ms scalar, 10x for the whole node including both
copies, and 3.6e-7 worst error against the scalar reference. Not built: the segment split below, which
is what makes a *chain* on the GPU rather than a stage.

Requirements:

- **Data stays in device memory between stages of a segment.** A `Buffer` kind that is a device
  handle plus a view; the runner partitions a chain into GPU and CPU segments at load time and copies
  **only at segment boundaries** -- for DPT, once, after soft symbols. A copy per stage erases the
  reason for the GPU; it is counted in bytes and shown in the metrics so it cannot happen quietly.
- **The GPU segment is the demodulation front end** (mixer, matched filter, timing, carrier) -- not
  "FFT only" and not "the whole chain". At 225 Msym/s x2 the CPU has 6.7 and then 3.3 cycles per
  sample, so the front end is the part that must leave.
- **A named card, a measured number**: FY-3D DPT (150 Msym/s) at >=1x real time on a mid-range
  discrete GPU, with the card and driver in the report.
- **Vulkan 1.1 is the floor, and it is detected by features, not by version number.** A 2015 card
  (GTX 950, RX 460) and an Intel iGPU are inside this line; 1.3 features -- descriptor indexing,
  subgroup operations, timeline semaphores -- are used when present and never required. A backend that
  needs a card bought this year is not a backend for a community, it is a benchmark.
- **Three vendors, tested on three vendors**: NVIDIA, AMD and Intel each get a recorded run before the
  backend is called supported, and CI exercises the path on `lavapipe` so that the shaders are compiled
  and dispatched on every commit by a machine with no GPU at all. Software Vulkan is slow, and that is
  exactly what makes it a good correctness target.
- **Device selection is explicit**: laptops enumerate both the integrated and the discrete adapter, and
  picking the wrong one halves throughput with nothing in the log to say so. The backend lists devices
  by name and memory, defaults to the discrete one when there is one, remembers the choice per machine,
  and refuses to fall back silently.
- **CUDA is an option, not a second stack to maintain.** NVIDIA is the most common discrete card in
  this hobby and CUDA is the fastest path on it, so a CUDA backend is allowed behind the same
  `IDspBackend` and will be measured once the Vulkan segment exists. It ships only if it beats Vulkan
  by >=1.25x on the same chain: a second driver stack, a multi-gigabyte toolkit dependency and a third
  thing to break is not worth ten percent. Meanwhile Vulkan already runs on the card.
- **The integrated GPU on this desk is in scope until measured otherwise.** The 8700G carries a
  Radeon 780M (Vulkan 1.3, no dedicated memory). The front end at 300 MS/s moves about 4.8 GB/s per
  node and about 24 GB/s across five of them, against roughly 83 GB/s of DDR5 -- too close to call
  from a datasheet, but far from hopeless, since the compute itself is a small fraction of what the
  part can do. So the rule is: run it, report the multiple of real time it achieves, and let the
  number decide. What is *not* promised is that it fits alongside a running display and a decoder on
  the same cores; on an iGPU the device budget and the host budget are the same budget, and the
  pre-flight estimate has to say so.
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

## Shipping to a community

The section above is what a single operator needs. This one is what a project needs to survive being
used by people who are not in the room.

- **Building has to take ten minutes, from a clean checkout, on both platforms.** One command, no
  script archaeology, no vendored submodule that fails on a distro. A contributor who cannot build does
  not send a patch, and a patch nobody sends is a project that stops.
- **A CI matrix that covers what the floor promises**: Windows MSVC and MinGW from the same source,
  Linux GCC and Clang, Release and Debug, every dispatch the runner can select
  (`none`, `sse2`, `avx2`, `avx512`) on a runner that has them, `lavapipe` for the Vulkan path, a run
  with no plugins installed at all, and a run on 1 thread. Anything promised in this file that is not
  in that matrix is a promise kept by hand, which means not kept.
- **A plugin index is a file, not a service.** `plugins/index.json`: id, version, ABI, Qt version,
  compiler, sha256, one line of description, project URL. The application can open it, and fetching it
  is optional and off by default. No accounts, no reviews, no server to run out of disk -- the unit of
  sharing is a file, and it stays that way.
- **A plugin template and a generator.** `nadir-new-plugin stage|receiver|instrument` produces a
  skeleton that compiles on the first try for each plugin kind. The distance between "I have an idea"
  and "it loads" is the whole adoption curve of a plugin architecture.
- **Translation is a pull request.** `lang/*.json` is diffable, CI prints a coverage table per
  language, and an untranslated string falls back to English rather than showing a key. No proprietary
  translation service in the loop, because a service is a dependency on a company.
- **Accessibility, not as a setting**: every control reachable by keyboard, the waterfall and the
  constellation given text alternatives for screen readers (they are the two things that are colour
  only today), palettes that are colour-blind safe *by default* rather than by preference, and 200%
  scaling without clipping. This is cheap now and expensive later.
- **Licence and attribution, said once and clearly.** The application is AGPL-3.0; the original
  author's copyright stays in every file that had it; a plugin talks to the application through a
  published interface and is a separate work, and the repository says so plainly so that a plugin
  author knows where they stand without asking a lawyer. Decoded data belongs to whoever decoded it;
  nothing is uploaded, ever.
- **One button that produces a support bundle**: log, config summary, plugin list with versions and
  hashes, the chain document and the manifest -- recordings and keys excluded by default. Asking a
  stranger to hand over a capture is how support stops happening.
- **A release policy**: semantic version for the application, an ABI integer for plugins, and a
  documented deprecation window of one minor release. A plugin that breaks on every release is a
  plugin nobody maintains, and a plugin nobody maintains is the architecture failing.

## What the code does not have yet

Measured against the stage ABI as it stands (`IDspStage`, `Buffer`, `JsonPipeline`), these are
missing. Each one blocks something already promised above, which is why they are requirements and not
a wish list.

| Gap | Why it blocks | Lands in |
|---|---|---|
| **Blocks carry no sample index** | gap accounting, TLE at recording time, resume offsets, A/B alignment, product timestamps -- all four depend on knowing where in the stream a block sits | a block header (index, stream id, estimated wall clock) |
| **No buffer contract**: three `std::vector`s, two buffers, swapped | SIMD alignment, zero-allocation steady state, in-place/passthrough, device-resident data | `Buffer` + a pool owned by the runner |
| **A chain is one linear list** | FY-3E's two demodulators, a 300 MHz capture with several signals, A/B on one recording -- and `JsonPipeline::process` walks a single vector of stages | the graph runner ([`GRAPH.md`](GRAPH.md)) |
| **A stage has exactly one input and one output** | a channeliser fans out to N chains; a sync node joins N branches; `StageInfo::accepts/produces` are single values today | `Types.h`: kind lists, `fromPort`/`toPort` |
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
| **The ABI needs the same compiler and Qt** | the boundary carries `std::vector`, `QString` and virtuals, so a plugin has to be built with the same toolchain. That is a decision, not an accident: MinGW 13 + Qt 6.8 here | a `plugin.json` manifest (abi, Qt, compiler, hash) that is checked and *explained* -- the manifest names the toolchain instead of the interface pretending to be portable across every ABI in existence |
| **No ARM64 build in the matrix** | "a Pi can run it" is untested, and arm64 is where NEON is either right or silently scalar | CI + one NEON kernel family. *FIR done (`dsp/simd/Neon.cpp`), cross-compiled for aarch64; not run on a device yet; Android is source-level only (`docs/ANDROID.md`)* |
| **No support bundle** | every support thread starts with asking for files a stranger should not have to guess | one archive, recordings and keys excluded |
| **No block-size invariance test** | the single test that proves a stage carries its state across a block edge does not exist, so every carving bug is invisible until a satellite | a runner test over 4k/64k/1M on one recording |
| **No sensitivity harness against the monolith** | "we did not lose a tenth of a dB" is currently an opinion | the pre-refactor build kept as a reference target, both run on one recording |
| **No fuzzing, and tables are trusted** | an instrument table is arithmetic over a stranger's offsets; a wrong one reads past the buffer | corpus in CI + layout validation before use |
| **No geometry or units in a product** | a PNG carries pixels and a filename; no line time, no lat/lon, no radiance | outputs + instrument schema |
| **DLL search order is only partly hardened** | the working directory is out of the search order now; `PATH` is still in, because a development build finds Qt there | `SetDefaultDllDirectories` with the packaging work, when the Qt runtime is guaranteed beside the executable |
| **No published index and no first-run list** | every loaded library has a SHA-256 in the log, but there is nothing to compare it against and no dialog the first time a machine loads plugins | `plugins/index.json` + one dialog |
| **The release staging copies no plugins at all** | `installer/stage-release.ps1` collects the executable, the Qt runtime and the resources, and not `plugins/` -- an installer built from this line would ship an application with no inputs, no chains and no stages, and it would look like a broken build rather than a missing copy | staging script: `plugins/*.dll` **and their `.json`** |
| **Settings are unversioned, though they now have one door** | every read and write goes through `nadir::settings()` now, so a migration has somewhere to live -- but there is still no version in the store and no migration chain, and a downgrade still keeps keys it may not understand | a version key, migrations applied in order, unknown keys preserved |
| **No product index** | after a season, finding "3 March, channel 2" means reading directory names | a local catalogue written with each product |
| **Outputs drop bits and carry no quality** | a 10-bit channel through an 8-bit PNG, with no QA mask and no per-pass frame counts | outputs + instrument schema |
| **No soak test, no package test** | the two failures that only appear after hours or after installation | CI: eight hours, and a clean machine |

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
7. A v1 linear document loads, converts to a graph, runs, and saves as v2 without changing a byte of
   output; the runner and the editor both refuse a cycle and a join without a sync node, naming the
   node.
8. A two-branch document produces the same bytes as the two branches run separately, and does so with
   `lockstep` and `pipelined` alike -- differing only in wall clock.
9. On the floor machine -- four cores, no AVX2, no GPU, 8 GB -- a 6 MS/s chain runs in real time,
   every chain in this file loads, and nothing says "unsupported".
10. A plugin built against another Qt or compiler is refused with a message naming the Qt version,
    the compiler and the ABI, and how to rebuild it -- never a crash, never a silent absence. The
    toolchain is one by decision; the message is the feature.
11. The Vulkan path runs on `lavapipe` in CI and has a recorded run on one card from NVIDIA, AMD and
    Intel each; on a hybrid laptop the device picker defaults to the discrete adapter.
12. arm64 is green: the same suite on a Pi-class machine, NEON selected, results matching the scalar
    run.
13. **The chain is no worse than the monolith**: within 0.2 dB Es/N0 at the 99% frame threshold, and
    identical products at 4k, 64k and 1M samples per block. A stage that resets its state at a block
    edge fails this before it ever reaches a satellite.
14. Windows and Linux produce the same golden products, inside the declared tolerances, from the same
    recordings and the same documents.
15. A fuzz corpus of malformed documents, headers and instrument tables produces messages and no
    crashes, and a table with a wrong bit offset is refused with the field named.
16. A Chinese path and a German locale open, run and produce identical output to an ASCII path in an
    English locale.
17. A plugin outside the plugin directory, and one whose hash does not match the published index, are
    both refused with the path and the reason; the first run lists the plugins it is about to load,
    and says in one sentence that a plugin is a program.
18. A chain document, opened on a machine with none of its plugins installed, lists what is missing by
    id and version and runs nothing -- rather than starting and failing halfway.
19. A recording truncated halfway decodes to where the data ends, and the manifest says which sample it
    stopped at; a TLE older than the stated age triggers a warning with the number of days.
20. A ten-bit channel exported as PNG either keeps ten bits or warns that it does not, a QA mask travels
    with the pixels, and the product states frames received against expected.
21. `--safe-mode --no-plugins` starts with no inputs and a default configuration; a settings file from
    the previous version loads, migrates, and keeps a key this build does not know.
22. An installed package on a clean machine -- no Qt, no compiler, a new user -- loads every chain,
    runs one, and the eight-hour soak ends with memory and handles flat within 5%.

**Then the five links:**

23. A 20 GB recording of FY-3D DPT runs to completion, can be interrupted and resumed, and produces
    a manifest that says what it made and what it skipped.
24. That chain is described by `<satellite>.json` + `<instrument>.json`, with no host change.
25. Its front end runs as a GPU segment with one copy to the CPU, at no less than 1x real time on a
    named card -- and falls back to CPU with a line in the log when Vulkan is not there.
26. FY-4 LRIT round-trips through the existing encoder byte for byte.
27. FY-3E's two demodulators run as two branches of one graph over one channeliser, on a card that
    fits.
28. A sixth link, written by someone who is not us, as a JSON pair plus at most one plugin, and merged
    without touching the host. This is the one that decides whether any of the above mattered.
