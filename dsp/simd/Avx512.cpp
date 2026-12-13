// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#include "KernelImpl.h"

#include <immintrin.h>

namespace nadir::simd::detail {

// Eight complex per vector, and a masked tail: with masks there is no scalar remainder, so the one
// thing that could differ between this and the definition is the arithmetic itself.
void firComplex_avx512(const Complex* pad, std::size_t count, const float* taps, std::size_t tapCount,
                       Complex* out) {
    std::size_t j = 0;
    for (; j + 8 <= count; j += 8) {
        __m512 acc = _mm512_setzero_ps();
        for (std::size_t k = 0; k < tapCount; ++k) {
            const __m512 data =
                _mm512_loadu_ps(reinterpret_cast<const float*>(pad + j + tapCount - 1 - k));
            acc = _mm512_fmadd_ps(data, _mm512_set1_ps(taps[k]), acc);
        }
        _mm512_storeu_ps(reinterpret_cast<float*>(out + j), acc);
    }
    if (j < count) {
        const auto remaining = count - j;
        const __mmask16 mask = static_cast<__mmask16>((1u << (2 * remaining)) - 1u);
        __m512 acc = _mm512_setzero_ps();
        for (std::size_t k = 0; k < tapCount; ++k) {
            const __m512 data = _mm512_maskz_loadu_ps(
                mask, reinterpret_cast<const float*>(pad + j + tapCount - 1 - k));
            acc = _mm512_fmadd_ps(data, _mm512_set1_ps(taps[k]), acc);
        }
        _mm512_mask_storeu_ps(reinterpret_cast<float*>(out + j), mask, acc);
    }
}

}  // namespace nadir::simd::detail
