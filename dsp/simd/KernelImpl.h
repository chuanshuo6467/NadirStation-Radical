// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// Internal contract between the dispatcher and the four implementations. Not part of the SDK: a plugin
// calls nadir::simd::firComplex and never sees a level.
//
// The pad layout is decided once, here, so the four versions cannot disagree about it:
//   pad[0 .. taps-2]   the previous block's last samples, oldest first
//   pad[taps-1 ..]     this block
//   out[j] = sum(k = 0 .. taps-1) pad[j + taps - 1 - k] * taps[k]
// i.e. taps are newest-first and the output is aligned with the input, which is what a matched filter
// wants and what makes the result independent of where the block boundaries fall.

#include <complex>
#include <cstddef>

namespace nadir::simd::detail {

using Complex = std::complex<float>;

void firComplex_scalar(const Complex* pad, std::size_t count, const float* taps, std::size_t tapCount,
                       Complex* out);
void firComplex_sse2(const Complex* pad, std::size_t count, const float* taps, std::size_t tapCount,
                     Complex* out);
void firComplex_avx2(const Complex* pad, std::size_t count, const float* taps, std::size_t tapCount,
                     Complex* out);
void firComplex_avx512(const Complex* pad, std::size_t count, const float* taps, std::size_t tapCount,
                       Complex* out);

}  // namespace nadir::simd::detail
