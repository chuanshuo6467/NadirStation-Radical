# The radical line

This branch is not written for the upstream to merge as it stands. It is the version where nothing
in the executable is a device, a chain or a page: all three are plugins, and the arithmetic under
them is choosable at run time.

The fork is `chuanshuo6467/NadirStation-Radical`, still in the upstream's fork network, so the
upstream can be pulled in whenever we want its fixes.

## What already exists here

- **Inputs** are plugins (`plugins/sdr`, six entries).
- **Every DSP step** is a plugin stage with declared input and output kinds (`plugins/dsp`, 30).
- **Every downlink** is a pipeline plugin, and a plain chain is a JSON file with no code.
- **Outputs** are stages (`plugins/outputs`, 9).
- **Text** is data (`lang/*.json`), so a plugin can be renamed without recompiling.

## What is missing, and how it should be built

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
perf/simd = auto | none | sse2 | avx2 | avx512      (auto = CPUID, highest the binary has)
NADIR_SIMD=scalar                                    (environment override, for bisecting)
```

Build detail that matters: compile the kernels in their own translation units with per-file flags
(`-mavx2`), never globally -- a binary built with `-mavx2` everywhere refuses to start on a machine
without it, which is exactly the bug "selectable" exists to avoid. The About box reports which
kernel set is live.

### 3. Threads

Two kinds, and they are different problems:

- **Chain threads**: one reception already has a capture thread and a decoder thread. What is missing
  is a block-sized job pool so a chain of independent stages (filter, resample, decimate) runs across
  cores. `--threads N`, default `min(4, cores-1)`.
- **Per-stage parallelism** only where the stage is block-independent. A feedback loop (Gardner,
  Costas) cannot be split across samples without changing its answer, so it stays serial and says so
  in its declaration.

### 4. GPU

Vulkan compute first, OpenCL second, and neither of them in the exe:

```
IDspBackend          prepare(plan) → run(block) → finish()
backends/cpu         the current code, one thread or the pool
backends/vulkan      compute shaders for FFT, FIR, correlation, mixing
```

A stage declares `DataKinds in, out` and `BackendHint` (Any / CpuOnly / PrefersGpu); the runner picks
the best installed backend for that hint and falls back to CPU when the shader is missing. Chains do
not change: a `.json` chain is backend-agnostic by construction.

Vulkan over OpenCL for three practical reasons: it is on every driver already shipped by the three
GPU vendors (OpenCL is being dropped on some), one code base runs on AMD/NVIDIA/Intel, and a compute
shader and a display pipeline can share a device if the interface ever wants to draw spectra from
VRAM. The cost is verbose setup, which is paid once in `backends/vulkan`.

### 5. Order of work

1. Bring 2.2.1's two commits in: USRP B210 as the seventh input plugin, offline CADU as
   `bits.pack` + `frames.cadu` + `crc.verify` on a chain instead of a 499-line page.
2. `IUiPlugin` + the schema, and move the four drawing views behind it.
3. SIMD dispatch, one kernel family at a time (start with FIR and the mixer; they are the hot ones).
4. Job pool for block-independent stages.
5. Vulkan backend for FFT and FIR, measured against the CPU path on the same chain.

Each step ships behind a setting that defaults to today's behaviour until it is measured, then the
default flips. Nothing merges on "it compiles".

## Rules this line keeps

- A plugin never links the executable; only Qt and the SDK headers cross the boundary.
- Every plugin declares a scalar path. A backend, a SIMD level or a thread count is an optimisation,
  never a requirement.
- ABI is bumped in the header when a virtual changes; the host refuses the wrong number and says so
  in the About box instead of calling through a shifted vtable.
- Text stays in `lang/`. A plugin-provided page translates through the same file, not through its
  own copy.
