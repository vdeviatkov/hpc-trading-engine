#pragma once

#include <bit>
#include <concepts>
#include <cstdint>
#include <random>

namespace hte {

/// Seeded random number engine for simulations, tests and benchmarks.
///
/// The output sequence of std::mt19937_64 is fully specified by the C++
/// standard, but std::uniform_int_distribution and friends are
/// implementation-defined: libc++ and libstdc++ produce *different* values
/// from the same seed. Use the helpers below instead so a seed reproduces the
/// same workload on every platform.
using Rng = std::mt19937_64;

/// Uniform integer in [lo, hi]. Portable across standard libraries.
/// Uses modulo reduction: bias is below span / 2^64, negligible for the
/// spans used here (documented, not cryptographic).
///
/// Both bounds must have the same type: mixing `int` and `int64_t` fails
/// template deduction (a compile error) instead of silently truncating.
template <std::integral T>
[[nodiscard]] T uniform_int(Rng& rng, T lo, T hi) {
    const auto span = static_cast<std::uint64_t>(hi) - static_cast<std::uint64_t>(lo) + 1U;
    if (span == 0) {  // full 64-bit range
        return static_cast<T>(rng());
    }
    return static_cast<T>(static_cast<std::uint64_t>(lo) + (rng() % span));
}

/// Geometric(p = 0.5) on {0, 1, 2, ...}: number of trailing zero bits.
[[nodiscard]] inline int geometric_half(Rng& rng) {
    return std::countr_zero(rng() | (1ULL << 63));
}

}  // namespace hte
