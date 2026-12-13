// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#include "KernelImpl.h"

#include <emmintrin.h>

namespace nadir::simd::detail {

// Two complex per vector: four floats hold I/Q of two consecutive samples. Compiled with -msse2 only,
// which every x86-64 CPU has, so this version is the floor on this architecture and never needs a
// runtime check beyond the architecture itself.
void firComplex_sse2(const Complex* pad, std::size_t count, const float* taps, std::size_t tapCount,
                     Complex* out) {
    std::size_t j = 0;
    for (; j + 2 <= count; j += 2) {
        __m128 acc = _mm_setzero_ps();
        for (std::size_t k = 0; k < tapCount; ++k) {
            const __m128 data =
                _mm_loadu_ps(reinterpret_cast<const float*>(pad + j + tapCount - 1 - k));
            acc = _mm_add_ps(acc, _mm_mul_ps(data, _mm_set1_ps(taps[k])));
        }
        _mm_storeu_ps(reinterpret_cast<float*>(out + j), acc);
    }
    for (; j < count; ++j) {
        const Complex* window = pad + j + tapCount - 1;
        Complex acc{0.0f, 0.0f};
        for (std::size_t k = 0; k < tapCount; ++k) acc += window[-static_cast<std::ptrdiff_t>(k)] * taps[k];
        out[j] = acc;
    }
}

}  // namespace nadir::simd::detail
