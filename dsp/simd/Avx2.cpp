// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#include "KernelImpl.h"

#include <immintrin.h>

namespace nadir::simd::detail {

// Four complex per vector, fused multiply-add, one tap per iteration. Taps are real, so a tap is a
// broadcast: no complex multiply per tap, just a scale and an accumulate.
void firComplex_avx2(const Complex* pad, std::size_t count, const float* taps, std::size_t tapCount,
                     Complex* out) {
    std::size_t j = 0;
    for (; j + 4 <= count; j += 4) {
        __m256 acc = _mm256_setzero_ps();
        for (std::size_t k = 0; k < tapCount; ++k) {
            const __m256 data =
                _mm256_loadu_ps(reinterpret_cast<const float*>(pad + j + tapCount - 1 - k));
            acc = _mm256_fmadd_ps(data, _mm256_set1_ps(taps[k]), acc);
        }
        _mm256_storeu_ps(reinterpret_cast<float*>(out + j), acc);
    }
    for (; j < count; ++j) {
        const Complex* window = pad + j + tapCount - 1;
        Complex acc{0.0f, 0.0f};
        for (std::size_t k = 0; k < tapCount; ++k) acc += window[-static_cast<std::ptrdiff_t>(k)] * taps[k];
        out[j] = acc;
    }
}

}  // namespace nadir::simd::detail
