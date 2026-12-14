// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#include <nadir/simd/Kernels.h>

#include "KernelImpl.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace nadir::simd {
namespace {

Level chosen_ = Level::Scalar;
bool decided_ = false;

// The pad is per-thread, not per call: at 300 MS/s a malloc per block is a real cost, and the buffer is
// the same size for every block of a chain.
thread_local std::vector<detail::Complex> pad;

constexpr float kTwoPi = 6.28318530717958647692f;

Level parse(const char* name) {
    if (!name || !*name) return Level::Scalar;
    if (std::strcmp(name, "none") == 0 || std::strcmp(name, "scalar") == 0) return Level::Scalar;
    if (std::strcmp(name, "sse2") == 0) return Level::Sse2;
    if (std::strcmp(name, "avx2") == 0) return Level::Avx2;
    if (std::strcmp(name, "avx512") == 0) return Level::Avx512;
    if (std::strcmp(name, "neon") == 0) return Level::Neon;
    return highest();
}

void decide() {
    if (decided_) return;
    decided_ = true;
    // The environment wins over everything, because it exists to bisect a difference between two
    // machines and nothing else.
    if (const char* fromEnvironment = std::getenv("NADIR_SIMD")) {
        chosen_ = parse(fromEnvironment);
    } else {
        chosen_ = highest();
    }
    if (!supported(chosen_)) chosen_ = highest();
}

}  // namespace

const char* levelName(Level level) {
    switch (level) {
        case Level::Scalar: return "scalar";
        case Level::Sse2: return "sse2";
        case Level::Avx2: return "avx2";
        case Level::Avx512: return "avx512";
        case Level::Neon: return "neon";
    }
    return "scalar";
}

Level highest() {
#if defined(NADIR_SIMD_X86)
    // MSVC has no __builtin_cpu_supports; the build there is x64 only, whose baseline is SSE2.
#if defined(__GNUC__) || defined(__clang__)
    if (__builtin_cpu_supports("avx512f") && __builtin_cpu_supports("avx512bw")) return Level::Avx512;
    if (__builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma")) return Level::Avx2;
#endif
    return Level::Sse2;   // part of the x86-64 baseline
#elif defined(NADIR_SIMD_ARM64)
    return Level::Neon;   // part of the AArch64 baseline; the kernel is always compiled in
#else
    return Level::Scalar;
#endif
}

bool supported(Level level) {
#if defined(NADIR_SIMD_X86)
    return level == Level::Scalar || level == Level::Sse2 || level == Level::Avx2 || level == Level::Avx512;
#elif defined(NADIR_SIMD_ARM64)
    return level == Level::Scalar || level == Level::Neon;
#else
    return level == Level::Scalar;
#endif
}

Level active() {
    decide();
    return chosen_;
}

Level selectByName(const char* name) {
    // An explicit request goes through the same gate as the automatic one: asking for AVX-512 on a CPU
    // without it selects the best available and returns that, rather than pretending.
    const Level wanted = parse(name);
    chosen_ = supported(wanted) ? wanted : highest();
    decided_ = true;
    return chosen_;
}

void firComplex(const std::complex<float>* x, std::size_t count, const float* taps, std::size_t tapCount,
                std::complex<float>* out, std::complex<float>* state) {
    if (count == 0) return;
    if (tapCount == 0) {
        std::fill(out, out + count, std::complex<float>{0.0f, 0.0f});
        return;
    }

    const std::size_t history = tapCount - 1;
    pad.resize(count + history);
    if (history > 0) std::copy(state, state + history, pad.begin());
    std::copy(x, x + count, pad.begin() + history);

    switch (active()) {
#if defined(NADIR_SIMD_X86)
        case Level::Avx512: detail::firComplex_avx512(pad.data(), count, taps, tapCount, out); break;
        case Level::Avx2: detail::firComplex_avx2(pad.data(), count, taps, tapCount, out); break;
        case Level::Sse2: detail::firComplex_sse2(pad.data(), count, taps, tapCount, out); break;
#endif
#if defined(NADIR_SIMD_ARM64)
        case Level::Neon: detail::firComplex_neon(pad.data(), count, taps, tapCount, out); break;
#endif
        case Level::Scalar: detail::firComplex_scalar(pad.data(), count, taps, tapCount, out); break;
        default: detail::firComplex_scalar(pad.data(), count, taps, tapCount, out); break;
    }

    if (history > 0) {
        if (count >= history) {
            std::copy(x + count - history, x + count, state);
        } else {
            std::memmove(state, state + count, (history - count) * sizeof(std::complex<float>));
            std::copy(x, x + count, state + history - count);
        }
    }
}

void mixer(const std::complex<float>* x, std::size_t count, std::complex<float>* out,
           float cyclesPerSample, float& phase) {
    const float step = kTwoPi * cyclesPerSample;
    const std::complex<float> rotate = std::polar(1.0f, step);
    std::complex<float> unit = std::polar(1.0f, kTwoPi * phase);
    for (std::size_t i = 0; i < count; ++i) {
        // Renormalised every 1024 samples: a recurrence multiplied by itself drifts, and at 300 MS/s the
        // drift matters before the block ends.
        if ((i & 1023u) == 0u) unit = std::polar(1.0f, kTwoPi * (phase + static_cast<float>(i) * cyclesPerSample));
        out[i] = x[i] * unit;
        unit *= rotate;
    }
    phase += static_cast<float>(count) * cyclesPerSample;
    phase -= std::floor(phase + 0.5f);   // keep it in [-0.5, 0.5)
}

}  // namespace nadir::simd
