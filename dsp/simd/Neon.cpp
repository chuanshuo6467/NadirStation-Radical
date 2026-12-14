// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#include "KernelImpl.h"

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#endif

namespace nadir::simd::detail {

#if defined(__aarch64__) || defined(_M_ARM64)

// Two complex per vector, like the SSE2 version: four floats are the I/Q of two consecutive samples.
// Two accumulators so the loop can issue a load and an FMA per cycle instead of waiting on one
// dependency chain, and the tap is broadcast with vdupq_n_f32 -- taps are real, so there is no
// complex multiply. AArch64 has fused multiply-add as part of the base ISA; vfmaq_f32 is that
// instruction, not a library call.
//
// Unaligned loads (vld1q_f32) are the default on AArch64 and cost nothing extra, which is why the
// pad is addressed at the tap offset rather than copied to an aligned scratch.
void firComplex_neon(const Complex* pad, std::size_t count, const float* taps, std::size_t tapCount,
                     Complex* out) {
    std::size_t j = 0;
    for (; j + 4 <= count; j += 4) {
        float32x4_t acc0 = vdupq_n_f32(0.0f);
        float32x4_t acc1 = vdupq_n_f32(0.0f);
        for (std::size_t k = 0; k < tapCount; ++k) {
            const float tap = taps[k];
            const float* base = reinterpret_cast<const float*>(pad + j + tapCount - 1 - k);
            const float32x4_t t = vdupq_n_f32(tap);
            acc0 = vfmaq_f32(acc0, vld1q_f32(base), t);
            acc1 = vfmaq_f32(acc1, vld1q_f32(base + 4), t);
        }
        vst1q_f32(reinterpret_cast<float*>(out + j), acc0);
        vst1q_f32(reinterpret_cast<float*>(out + j + 2), acc1);
    }
    for (; j + 2 <= count; j += 2) {
        float32x4_t acc = vdupq_n_f32(0.0f);
        for (std::size_t k = 0; k < tapCount; ++k) {
            const float* base = reinterpret_cast<const float*>(pad + j + tapCount - 1 - k);
            acc = vfmaq_f32(acc, vld1q_f32(base), vdupq_n_f32(taps[k]));
        }
        vst1q_f32(reinterpret_cast<float*>(out + j), acc);
    }
    for (; j < count; ++j) {
        const Complex* window = pad + j + tapCount - 1;
        Complex acc{0.0f, 0.0f};
        for (std::size_t k = 0; k < tapCount; ++k) acc += window[-static_cast<std::ptrdiff_t>(k)] * taps[k];
        out[j] = acc;
    }
}

#endif

}  // namespace nadir::simd::detail
