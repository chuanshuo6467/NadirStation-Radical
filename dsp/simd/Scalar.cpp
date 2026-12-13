// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#include "KernelImpl.h"

#include <cmath>

namespace nadir::simd::detail {

// The definition of the kernel. Every other version has to agree with this one, and the test compares
// against it rather than against a stored vector of numbers.
void firComplex_scalar(const Complex* pad, std::size_t count, const float* taps, std::size_t tapCount,
                       Complex* out) {
    for (std::size_t j = 0; j < count; ++j) {
        const Complex* window = pad + j + tapCount - 1;
        Complex acc{0.0f, 0.0f};
        for (std::size_t k = 0; k < tapCount; ++k) acc += window[-static_cast<std::ptrdiff_t>(k)] * taps[k];
        out[j] = acc;
    }
}

}  // namespace nadir::simd::detail
