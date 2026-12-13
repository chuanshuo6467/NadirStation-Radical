# Requirements, taken from the links we actually need

This file is the contract this line is built against. It was written after looking at five real
downlinks and at what SatDump already does with two of them, so that "modular" means something
specific instead of an adjective.

**The core is decoding.** A satellite is decoded well or badly: lock, sensitivity, and the rate at
which samples can be pushed. Everything below is judged by that, or by one of two secondary tests: it
removes a step the operator has to take, or it removes a way to be silently wrong.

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

## Open questions

1. GK-2A UHRIT: modulation order, code rate, AOS frame size -- from the ICD.
2. FY-3E DPT: are the two demodulators two frequencies, two polarisations, or two sub-channels? It
   decides whether the model needs multi-input chains.
3. FY-3G: is the 300 MHz path its radar, and what is the product -- range-gate bins, or a
   reflectivity image?
4. Which instrument is the first `records.unpack` implementation: MERSI (image, well understood) or
   the radar (non-image, forces the model to be honest)?

## Acceptance, in order

1. A 20 GB recording of FY-3D DPT runs to completion, can be interrupted and resumed, and produces
   a manifest that says what it made and what it skipped.
2. That chain is described by `<satellite>.json` + `<instrument>.json`, with no host change.
3. Its front end runs as a GPU segment with one copy to the CPU, at no less than 1x real time.
4. FY-4 LRIT round-trips through the existing encoder byte for byte.
5. FY-3E's two demodulators run as two chains sharing one channeliser, on a card that fits.
