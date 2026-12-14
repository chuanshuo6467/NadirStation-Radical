# Android and ARM64

This is the state of the two things added for phones and ARM boards. It is written down as it is,
including what has only been compiled and what has actually been run.

## NEON

`nadir::simd` has a fifth level next to the four x86 ones: `Level::Neon` (`"neon"` in
`NADIR_SIMD`, `perf/simd`, and the `--bench` table). It is selected by `auto` on every AArch64
build, because NEON and fused multiply-add are part of that baseline -- there is no runtime probe
to get wrong, and no separate compile flag: `dsp/simd/Neon.cpp` is compiled only on AArch64 and
builds with the architecture's default flags.

The kernel is `firComplex` (`dsp/simd/Neon.cpp`), the one every filter stage calls. It uses two
128-bit accumulators -- four complex samples in flight per iteration -- with `vfmaq_f32` against a
broadcast real tap, which is the same arithmetic as the AVX2 version two lanes narrower. The
dispatcher's `supported()` is no longer an integer comparison: `Avx2 <= highest()` was true on
ARM, so each level is now answered by the architecture it belongs to.

What was checked:

- x86: builds and `ctest` passes, `--bench` reports the same numbers as before (AVX-512 6.86x).
  `neon` shows as "not on this CPU", which is the intended answer there.
- AArch64: `dsp/simd/Neon.cpp`, `Dispatch.cpp`, `Scalar.cpp` and `dsp/Dsp.cpp` compile with the
  NDK r27c `aarch64-linux-android26-clang++` and link into a shared library; the generated code
  contains `fmla v0.4s, v2.4s, v3.4s`, i.e. the vector FMA, not scalar code.
- Not checked: **running** it. There is no ARM device or emulator on the machine this was built
  on, so the NEON kernel's output against scalar is a contract by construction, not a measurement.
  The first thing to run on a Pi or a phone is `NADIR_Station --bench`: it prints each level's
  maximum error against the scalar definition, and `neon` should show the same ~1e-5 as `avx2`.

The other x86 intrinsics in the tree (`app/decoder/bcjr.h`, `app/payload/gk2adecoder.cpp`,
`app/products/gk2ahrit.cpp`, `app/ui/softpixel.h`, `dsp/Dsp.cpp`) are already behind
`#if defined(__SSE2__)` with scalar fallbacks, so they compile and run correctly on ARM64, just
without vectorization. Only the FIR family has a NEON version so far.

## Android

No Qt for Android kit is installed on the build machine (`C:/Qt` has 6.8.3 mingw only), and the
NDK at `C:/Android/ndk/android-ndk-r27c` can build the Qt-free libraries but not the application.
So the Android port is at the "source and build system are ready, the packaged app has not been
built here" stage. Concretely:

What is in place:

- **CMake**: `ANDROID` is kept out of the Linux install/CPack branches, which would otherwise try
  to install desktop launchers and a `.deb`. The AArch64 SIMD split is driven by
  `CMAKE_SYSTEM_PROCESSOR`, so an Android configure adds `Neon.cpp` and drops the x86 files.
- **Plugin discovery** (`core/src/PluginRegistry.cpp`): on Android the plugin directory search
  also covers `applicationDirPath()` itself, because an APK has no writable `plugins/` beside the
  executable -- libraries bundled with the package are unpacked into the native library directory,
  and the same `*.so` filter picks up `libsdr_rtlsdr.so`, `libpipe_gk2a_hrit.so`, etc.
- **Data path** (`app/decoder/datapaths.h`) already uses `QStandardPaths::GenericDataLocation` on
  non-Windows, which on Android is the app's private files directory. No change was needed.
- **Receiver reading** (`plugins/sdr/SamplePool.h` and the drivers): see below.

Still open, in the order they block:

1. **Packaging.** `lang/*.json`, `pipelines/*.json`, `resources/...` and the plugin `.json`
   sidecars are read loose from `applicationDirPath()`. An APK has no such directory; they need
   to go through Qt resources (`:/lang/...`) or be unpacked from APK assets on first start.
   `QFile("assets:/...")` can read a known file, but `QDir` cannot list one, so the pipeline scan
   needs an explicit list or a resource-backed directory.
2. **Qt Android kit wiring.** The application target is a plain `add_executable`; Qt 6.8 expects
   `qt_add_executable` (or `qt_finalize_executable`) on Android to produce the APK. This is a
   CMake-level change that could not be exercised without the kit.
3. **SDR libraries for Android.** The drivers load vendor libraries with `QLibrary` (see below);
   those libraries must exist as Android `.so` files in the APK's native lib directory. On Android
   the permission dialog is part of the USB host API: a driver library has to request it through
   the platform USB manager before it can open a device.
4. **Storage permission** and the `android.hardware.usb.host` feature in the manifest.

## How the SDR drivers read, after SatDump

SatDump's device path does two things ours did not: it sizes the USB transfer from the sample
rate, and it never allocates in the callback (preallocated buffers come from a free list, are
filled and published, and go back when the consumer is done). Both are now in this tree:

- **Transfer sizing (RTL-SDR).** `rtlsdr_read_async` was called with buffer length 0, which leaves
  librtlsdr on its own default -- many times larger. At 2.4 MS/s that is close to a second of
  signal sitting in the driver before the first callback, felt as waterfall latency and as a
  backlog to drain on Stop. The driver now computes the length the way SatDump's
  `calculate_buffer_size_from_samplerate` does: about 60 transfers a second in 512-byte steps,
  capped at 256 KiB. It also re-enters the read loop if the stream returns while still running
  (a USB reset or a failed transfer), instead of treating that as the end of the pass.
- **Buffer pool** (`plugins/sdr/SamplePool.h`). `nadir::sdr::acquireSamples(n)` returns the same
  `shared_ptr<vector<complex<float>>>` the host already takes, but the storage is recycled when
  the last reference drops: the USB callback does not allocate once the pool is warm, and the
  pool bounds how many blocks can be in flight. Used by the RTL-SDR, HackRF, SatDump, Pluto and
  UHD drivers. `wavreceiver` still builds its block with `push_back` and was left alone.

Not done: the drivers still publish a block per callback through the Qt signal; SatDump's model
has a FIFO the consumer pulls from. Converting to that is an interface change on `IReceiver` and
is not needed for correctness.

## Building

Until the packaging items above are closed, the tree builds for Android only at the library level:

```
# DSP core (Qt-free), an AArch64 shared library:
/Android/ndk/<ndk>/toolchains/llvm/prebuilt/windows-x86_64/bin/aarch64-linux-android26-clang++ \
  -std=c++20 -O2 -fPIC -shared -I sdk/include \
  dsp/Dsp.cpp dsp/simd/Dispatch.cpp dsp/simd/Scalar.cpp dsp/simd/Neon.cpp \
  -o libnadir_dsp.so
```

A full application build needs Qt 6.8 for Android (`android_arm64_v8a`) pointed at the NDK
toolchain: configure with `-DCMAKE_TOOLCHAIN_FILE=<ndk>/build/cmake/android.toolchain.cmake
-DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-26 -DQT_HOST_PATH=<desktop Qt>` and a Qt
Android kit's `QT_ANDROID_*` toolchain. That path has not been run.
