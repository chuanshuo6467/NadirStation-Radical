# The radical line

This branch is not written for the upstream to merge as it stands. It is the version where nothing
in the executable is a device, a chain or a page: all three are plugins, and the arithmetic under
them is choosable at run time.

The fork is `chuanshuo6467/NadirStation-Radical`, still in the upstream's fork network, so the
upstream can be pulled in whenever we want its fixes.

What this line must satisfy is in [`REQUIREMENTS.md`](REQUIREMENTS.md), written from five real
downlinks rather than from taste, and for the four people who use a tool like this -- operator,
experimenter, plugin author, packager -- not for the machine it was developed on. This file says how
the missing parts get built; that one says what "done" means, including the hardware floor and the
acceptance list for acceleration.

## What already exists here

- **Inputs** are plugins (`plugins/sdr`, six entries).
- **Every DSP step** is a plugin stage with declared input and output kinds (`plugins/dsp`, 30).
- **Every downlink** is a pipeline plugin, and a plain chain is a JSON file with no code.
- **Outputs** are stages (`plugins/outputs`, 9).
- **Text** is data (`lang/*.json`), so a plugin can be renamed without recompiling.

## What is missing, and how it should be built

### 0. The chain becomes a graph

A linear list cannot draw FY-3E's two demodulators, a 300 MHz capture with several signals, or the
same recording through two parameter sets. The chain becomes a graph of typed pins with one clock:
every node is called once per block index, in topological order, at any thread count. A cycle is
refused; a join must go through an explicit sync node; a rate change is declared on the wire.

The normative model, the document format and the editor's rules are in [`GRAPH.md`](GRAPH.md). Two
consequences for the rest of this file: branch parallelism stops being a special case (it is the
topological order read as a schedule), and "why is it slow" gets a per-node answer, because every
node already carries its own metrics.

### 1. The interface as a plugin surface

Today a plugin can declare *settings* (`DeviceField`) but not a *page*. That is the gap between
"configurable" and "customisable". Two layers, in this order:

**Declarative first.** `DeviceField` grows into a small UI schema: groups with a title, fields with
`visibleWhen` (show the RX channel only for a live device), `unit`, and a `validate` expression the
host runs before start. The host draws it and translates it; the plugin never touches a widget. This
covers 90% of what a driver or a chain wants to configure, and it keeps the look in one place.

**Escape hatch second.** `IUiPlugin` with `QWidget* createPage(QWidget* parent)` for views that are
genuinely a drawing -- a spectrum, a constellation, a globe. The page is created by the plugin, its
text comes from the language file by `NADIR_TEXT`, and the host only gives it a parent and a
`Revision` object to read. Cost: a page that looks wrong is the plugin's fault, and the host cannot
theme it. That is the trade, and it is worth it for the four views that carry the application.

### 2. Arithmetic you can choose: SIMD

Per-sample kernels (mixer/NCO, FIR, resampler, correlator, DC block) get four implementations of the
same function: `scalar`, `sse2`, `avx2`, `avx512`. One dispatch table picks at start:

```
perf/simd = auto | none | sse2 | avx2 | avx512      (auto: measured per CPU, AVX-512 included)
NADIR_SIMD=scalar                                    (environment override, for bisecting)
```

Build detail that matters: compile the kernels in their own translation units with per-file flags
(`-mavx2`), never globally -- a binary built with `-mavx2` everywhere refuses to start on a machine
without it, which is exactly the bug "selectable" exists to avoid. The About box reports which
kernel set is live.

**Measured, not asserted.** `NADIR_Station --bench` runs the same 161-tap complex FIR at every level
the CPU has, checks each against the scalar definition, and prints the numbers. On the Ryzen 7 8700G
this line was developed on:

```
  level       ns/sample   vs scalar     max error
  scalar         88.128       1.00x      0.00e+00
  sse2           46.426       1.90x      0.00e+00
  avx2           24.583       3.58x      2.32e-05
  avx512         14.077       6.26x      2.32e-05
```

Two things in that table are the design: SSE2 is bit-identical to scalar because it does the same
non-fused arithmetic, and AVX2/AVX-512 differ by 2.3e-5 because they fuse -- which is why the contract
is "bit-exact for integer kernels, declared tolerance for float" rather than a wish. Zen 4 is
double-pumped and still reaches 6.3x, because the scalar path leaves a whole vector unit unused.

### 2b. It was the loop, not the filter

Once DPT moved to the FPGA the question stopped being "how do we reach 300 MS/s" and became "what
does a narrowband chain cost". Measuring that answered itself: the carrier loop called `sin`, `cos`
and `cos(2*error)` **per sample**, which is 86 ns on a Zen 4 core -- more than every filter in the
chain together. A 4096-entry table with linear interpolation, two index reads and a multiply:

| chain (24 blocks x 262144 samples, 1 worker) | before | after | |
|---|---|---|---|
| `costas.bpsk` -> `slicer.bits` | 30.0 ms/block | 4.86 ms/block | 6.2x |
| `fir.decimate` -> `slicer.bits` | 18.7 ns/sample | 10.1 ns/sample | 1.85x |
| `agc` + two `fir.rrc` + two slicers | 13.01 ms/block | 6.85 ms/block | 1.90x |

The last row is mostly a different change: the FNV hash that `describe()` reports was being computed
for every node on every block, 5.8 ms of a 13 ms block -- 45% of the run spent proving the run was
right. It is now computed where it is read, on the last block, and the number is unchanged.

Two things measured and *not* kept: an SSE reciprocal for the AGC's per-sample divide ran slower
(64.2 against 58.8 ms) because moving between the vector and scalar domains costs more than the
divide, and a block-rate AGC would have changed the loop's dynamics for a 6x gain on that one stage
-- a trade that belongs to a threshold measurement, not to a speed pass.

**Threshold.** The table's interpolated phase error is 3e-7 rad, and the claim that it cannot move
the demodulation threshold was checked rather than argued: the same loop, one flag apart, on the
same noise at 8/6/4/3/2/1 dB Es/N0, gave identical decision error counts at every point (`+0.0000`
percentage points, down to the last symbol). `docs/THRESHOLDS.md` carries the table.

### 3. Threads

Two kinds, and they are different problems:

- **Between branches**: the graph's topological order is the schedule -- two paths with no shared node
  run for the same block index on two threads. This replaces the hand-written pipeline the linear
  runner needed.
- **Between stages**: node 3 on block *k* while node 2 works on *k+1*. Every stage stays serial
  internally and still sees its blocks in order, so this is legal even for Gardner and Costas -- and
  at 300 MS/s it is where most of the remaining gain is. It needs an edge depth of 2-4, which is what
  `"edgeDepth"` is; `--threads N` turns the runner on. Both are off unless asked, so a plain run is
  the loop it always was.

Both kinds are built (`core/src/JsonPipeline.cpp`, the `Runner` class) and measured on two equal
branches, 24 blocks of 262144 samples at depth 2 (Ryzen 7 8700G, `NadirStation_ChainBench`):

```
  threads=1   13.01 ms/block   20.2 MS/s   (baseline)
  threads=2    7.93 ms/block   33.1 MS/s   1.64x
  threads=4    5.16 ms/block   50.8 MS/s   2.52x
```

The 4-worker number is above the 2x two branches alone would give, because the overlap is in both
directions -- the two filters beside each other and the AGC of *k+1* beside the slicers of *k*. Same
hashes node for node against one worker, which is the test that keeps "faster" from meaning "different
answer"; a chain of one expensive node gains nothing, which is why it is a field and not a default.
Not built: the memory budget printed before the run, and a settings-page control for the count.
- **Inside a stage, over one block**: only where the stage is block-independent and says so in its
  declaration. A feedback loop tiled across samples produces a different answer, so it stays serial
  and the runner does not guess.

### 4. GPU

Vulkan compute first, OpenCL second, and neither of them in the exe:

```
IDspBackend          prepare(plan) → run(block) → finish()
backends/cpu         the current code, one thread or the pool
backends/vulkan      per-stage compute shaders, resident buffers, one copy per segment
```

A stage declares `DataKinds in, out`, `BackendHint` (Any / CpuOnly / PrefersGpu) and carries its own
SPIR-V when it can run on the GPU; the backend allocates, dispatches and synchronises, and knows no
DSP. The runner partitions a chain into GPU and CPU segments **at load time** and copies only at the
boundary -- for FY-3E's DPT that is one copy, after soft symbols. A `Buffer` that is a device handle
plus a view is what makes "stage chain on the GPU" possible at all; copying per stage erases the
reason for the card.

That partitioning is **not built yet**. What is built is one stage taking the GPU for itself, which
measures 10x on a 64k block and is the right shape for a single filter -- but a chain of five nodes
on the GPU would pay five round trips, and the numbers above say exactly what that costs. The
segment split is the next piece of work and the one that makes 300 MS/s possible; the interface it
needs (a resident handle the runner can pass between stages) is already here.

A per-stage copy also has to be visible: the runner reports bytes moved and the segment split in the
metrics, so a chain that is quietly running slow says so.

**What is built, as opposed to planned.** `sdk/include/nadir/sdk/IBackend.h` is the interface;
`plugins/backends/vulkan` implements it with `vulkan-1.dll` resolved at run time, so a machine with no
loader builds, starts and runs the CPU path; `fir.comp` is the first kernel and `fir.rrc` is the first
stage that uses it, behind `backend: auto | cpu | vulkan`. Resident blocks are the `DeviceBlock`
handle, and `upload()` fills a block that is already the right size instead of reallocating, which is
what makes the second block cheaper than the first.

Three things measured on an RTX 3060 while building it, because each one is a way this gets written
wrong and then quietly switched off:

| What | Number | Why it matters |
|---|---|---|
| FIR kernel, 161 taps, 64k block | 0.20-0.24 ms (**3.1-3.7 ns/sample**) against 5.9-6.2 ms on one core | 20-25x on the kernel alone at a block size a chain actually uses |
| Host-visible staging, **not cached** | 4.3 ms to copy 512 KB back | 120 MB/s: the GPU writes across PCIe and the CPU reads uncached memory. This is the number that makes people say the GPU is slower |
| The same staging with `HOST_CACHED` | 0.12-0.21 ms | 2.5-4 GB/s. Same code, one memory property. Whole node: 0.58 ms against 5.9 ms, **10x** |
| Per-copy `vkMapMemory`/`vkUnmapMemory` | +4 ms per copy | Mapping once and keeping the pointer is worth thirty times the copy |
| Allocation per upload | ~0.8 ms per block | Reusing a resident block is the difference between 0.6 ms and 1.4 ms per block |

And the failure the test exists for: a shader that writes its output over its own input gives the
right answer on the first block and a wrong one on the second, because the filter is reading values
other invocations have already overwritten. Two buffers and a swap cost 512 KB and make the kernel
correct without a barrier per tap; `tests/backend_gpu.cpp` runs three blocks and compares the last,
and `NadirStation_VulkanProbe` runs a chained pair and prints the chained error.

The threshold is a number, not an opinion: below 16384 samples the two copies cost more than the
90 ns-to-4 ns difference is worth, so `fir.rrc` stays on the CPU there and reports how many blocks
went each way in `metrics()`.

Vulkan over OpenCL for three practical reasons: it is on every driver already shipped by the three
GPU vendors (OpenCL is being dropped on some), one code base runs on AMD/NVIDIA/Intel, and a compute
shader and a display pipeline can share a device if the interface ever wants to draw spectra from
VRAM. The cost is verbose setup, which is paid once in `backends/vulkan`.

**Nothing here is sized against one person's desk.** Vulkan 1.1 is the floor so that 2015 cards and
integrated GPUs are inside the line; CUDA is allowed behind the same interface but ships only if it
beats Vulkan by 1.25x on the same chain, because a second driver stack is a second thing to install
and a second thing to break; and on a hybrid laptop the device picker must default to the discrete
adapter, since silently using the integrated one halves throughput with nothing in the log to say it.
The same reasoning sets the rest of the floor: four cores without AVX2 and no GPU at all must run a
6 MS/s chain, and arm64 gets NEON kernels because a Pi with an RTL-SDR is a normal receiver.

### 5. Order of work

0. **The ground floor, first, because nothing above can be judged without it**: a sample index on the
   block, a `Buffer` with an alignment and a capacity (pool, no allocation in steady state), a timer
   in `metrics()`, cancellation between blocks, and a headless command that runs a recording through a
   chain and writes a manifest. Plus golden recordings, so "it still works" is a test rather than a
   memory.
1. Bring 2.2.1's two commits in: USRP B210 as the seventh input plugin, offline CADU as
   `bits.pack` + `frames.cadu` + `crc.verify` on a chain instead of a 499-line page.
   *B210 done (`plugins/sdr/sdr_uhd.cpp`, UHD's C API resolved at run time so the build needs no
   headers); CADU still a page upstream, not yet stages here.*
   *2.2.2 synced: METEOR HRPT's receiver rewritten upstream (new carrier loop, fractional-delay
   Manchester filter, early/late clock recovery, soft marker correlation, carrier re-acquisition
   after a sustained lock loss), MSU-MR keeps all six channels and gains despeckled IR108 /
   RGB 221 display products and `MSUMR_LineQuality.csv`, sample-rate presets follow the selected
   receiver with per-input manual rates remembered for the session, and file replay reads the UTC
   start from a `yyyy-MM-dd_HH-mm-ss` name to date METEOR lines and pick the nearest TLE.
   `polarhrpt.{h,cpp}` replaced wholesale; the rest merged by hunk.*
2. The graph runner: ports on stages, typed pins, lockstep scheduling, the sync node, a v1→v2
   conversion. Headless first -- a graph is a JSON file, so it runs before any canvas exists.
3. SIMD dispatch, one kernel family at a time (FIR and the mixer first, they are the hot ones;
   Viterbi after, because at 300 Mbit/s it stops being a rounding question). *FIR done: 6.26x.*
4. Threads: branches in parallel and edge depth for cross-block pipelining, both read off the graph.
   *Done behind `threads`/`edgeDepth`: 2.52x on two branches, same hashes.*
5. Vulkan backend for the front-end segment, measured against the CPU path on the same recording and
   on the same card. *One kernel and one stage done (10x on a 64k block); the segment split is not.*
6. The canvas and `IUiPlugin`: palette, typed pins, wire inspector, breakpoints, live badges, and the
   four drawing views behind `IUiPlugin`.

Each step ships behind a setting that defaults to today's behaviour until it is measured, then the
default flips. Nothing merges on "it compiles", and nothing is called faster until a recording says
so.

## Rules this line keeps

- A plugin never links the executable; only Qt and the SDK headers cross the boundary.
- **A chain that loses more than 0.2 dB against the monolith is a regression, however clean the
  architecture.** The same recording, the same threshold, both implementations, and the number goes in
  the pull request.
- Every plugin declares a scalar path. A backend, a SIMD level or a thread count is an optimisation,
  never a requirement.
- ABI is bumped in the header when a virtual changes; the host refuses the wrong number and says so
  in the About box instead of calling through a shifted vtable.
- Text stays in `lang/`. A plugin-provided page translates through the same file, not through its
  own copy.

- **ARM64 / Android**: `firComplex` has a NEON level (`dsp/simd/Neon.cpp`, selected by `auto` on
  AArch64); the x86 SIMD files are compiled only on x86 and the NEON one only on AArch64. The
  SDR drivers size the RTL-SDR transfer from the sample rate and take buffers from a pool rather
  than allocating per callback (`plugins/sdr/SamplePool.h`), following SatDump. State and what is
  still open (APK packaging, Qt Android target wiring, USB driver libraries): `docs/ANDROID.md`.
