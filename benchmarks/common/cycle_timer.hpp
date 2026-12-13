#pragma once

// Low-overhead per-operation timer for latency distributions.
//
// x86-64: serialized RDTSC/RDTSCP (invariant TSC, constant rate independent
// of core frequency), converted to nanoseconds with a calibration against
// steady_clock. Other platforms: steady_clock (Apple Silicon: 41.67 ns ticks).
//
// Measured values include the timer's own overhead; timer_overhead_ns()
// reports it so results can be interpreted (it is NOT subtracted).

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <vector>

#if defined(__x86_64__)
#include <x86intrin.h>
#endif

namespace hte::bench {

#if defined(__x86_64__)
inline std::uint64_t timer_start() noexcept {
    _mm_lfence();
    const std::uint64_t t = __rdtsc();
    _mm_lfence();
    return t;
}
inline std::uint64_t timer_stop() noexcept {
    unsigned aux = 0;
    const std::uint64_t t = __rdtscp(&aux);
    _mm_lfence();
    return t;
}
inline constexpr const char* kTimerName = "rdtsc";
#else
inline std::uint64_t timer_start() noexcept {
    return static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
}
inline std::uint64_t timer_stop() noexcept {
    return timer_start();
}
inline constexpr const char* kTimerName = "steady_clock";
#endif

/// Nanoseconds per timer tick (calibrated once, ~50 ms).
inline double ns_per_tick() {
    static const double value = [] {
#if defined(__x86_64__)
        const auto wall_start = std::chrono::steady_clock::now();
        const std::uint64_t tick_start = timer_start();
        while (std::chrono::steady_clock::now() - wall_start < std::chrono::milliseconds(50)) {
        }
        const std::uint64_t tick_stop = timer_stop();
        const auto wall_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                 std::chrono::steady_clock::now() - wall_start)
                                 .count();
        return static_cast<double>(wall_ns) / static_cast<double>(tick_stop - tick_start);
#else
        using Period = std::chrono::steady_clock::period;
        return 1e9 * static_cast<double>(Period::num) / static_cast<double>(Period::den);
#endif
    }();
    return value;
}

/// Median cost of an empty start/stop pair, in nanoseconds.
inline double timer_overhead_ns() {
    std::vector<std::uint64_t> samples(100'000);
    for (auto& s : samples) {
        const std::uint64_t a = timer_start();
        const std::uint64_t b = timer_stop();
        s = b - a;
    }
    std::ranges::nth_element(samples,
                             samples.begin() + static_cast<std::ptrdiff_t>(samples.size() / 2));
    return static_cast<double>(samples[samples.size() / 2]) * ns_per_tick();
}

}  // namespace hte::bench
