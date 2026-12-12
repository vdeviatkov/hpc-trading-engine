#pragma once

#include <chrono>
#include <cstdint>

namespace hte {

/// Signed nanosecond duration (+/- ~292 years).
using Duration = std::chrono::nanoseconds;

/// UTC wall-clock time as nanoseconds since the Unix epoch. Used for all event
/// timestamps (exchange, receive, simulated). A default-constructed Timestamp
/// is the epoch and means "not provided" for optional venue timestamps.
using Timestamp = std::chrono::sys_time<std::chrono::nanoseconds>;

/// Monotonic, steady time for measuring in-process latency. Not comparable
/// with Timestamp and not meaningful across processes or machines.
using MonotonicTimestamp =
    std::chrono::time_point<std::chrono::steady_clock, std::chrono::nanoseconds>;

[[nodiscard]] constexpr Timestamp timestamp_from_unix_nanos(std::int64_t nanos) noexcept {
    return Timestamp{Duration{nanos}};
}

[[nodiscard]] constexpr std::int64_t to_unix_nanos(Timestamp timestamp) noexcept {
    return timestamp.time_since_epoch().count();
}

[[nodiscard]] inline MonotonicTimestamp monotonic_now() noexcept {
    return std::chrono::time_point_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now());
}

}  // namespace hte
