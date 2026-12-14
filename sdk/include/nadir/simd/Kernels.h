// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// The kernels that every chain spends its time in, and the level they are compiled at.
//
// One function, one implementation per vector unit, one dispatch decided once. The scalar version is the definition:
// the vector versions compute the same thing with different rounding, so the contract is "same answer
// within tolerance" for these, and bit-exact only for the integer kernels that come later.
//
// The level is chosen from, in order: NADIR_SIMD (environment, for bisecting), perf/simd (a setting),
// otherwise the best this CPU and this binary can do.

#include <complex>
#include <cstddef>

namespace nadir::simd {

enum class Level { Scalar = 0, Sse2 = 1, Avx2 = 2, Avx512 = 3, Neon = 4 };

const char* levelName(Level level);

// What this build and this CPU can actually run -- never what the compiler was told.
Level highest();
bool supported(Level level);

// What is in use now, and how to change it. selectByName understands "auto", "none"/"scalar", "sse2",
// "avx2", "avx512", "neon"; an unsupported request falls back to the highest available and says so
// by return. The levels are per architecture: a level from the other family is never supported.
Level active();
Level selectByName(const char* name);

// Complex FIR with real taps, carrying state across blocks so the result does not depend on where the
// block boundaries fall: out[i] = sum(k) pad[i + k] * taps[taps - 1 - k], with
// pad = [state (taps - 1 samples) | x]. On return `state` holds the last taps-1 samples of x.
void firComplex(const std::complex<float>* x, std::size_t count,
                const float* taps, std::size_t tapCount,
                std::complex<float>* out, std::complex<float>* state);

// Frequency shift: out[i] = x[i] * exp(j * (phase + i * cyclesPerSample)), then phase advances by
// count * cyclesPerSample (kept in [-0.5, 0.5)). Cycles per sample, not radians, because that is the
// number a chain document states. The phase is a recurrence, so this one stays scalar for now: the
// rotation table that would make it vector is worth doing after the FIR has been measured in a chain.
void mixer(const std::complex<float>* x, std::size_t count, std::complex<float>* out,
           float cyclesPerSample, float& phase);

}  // namespace nadir::simd
