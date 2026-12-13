#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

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

enum class TimeParseError : std::uint8_t {
    InvalidFormat,  ///< Not YYYY-MM-DDTHH:MM:SS[.fraction](Z|+HH:MM|-HH:MM).
    InvalidDate,    ///< Out-of-range field or nonexistent calendar date.
    TooPrecise,     ///< More than 9 fractional digits with non-zero excess.
};

/// Parses an RFC 3339 timestamp (as used by venue APIs), e.g.
/// "2023-02-09T20:32:50.714964855Z" or "2023-02-09T21:32:50+01:00", into UTC
/// nanoseconds. Lower-case 't'/'z' are accepted (RFC 3339 allows them).
/// Fractions beyond nanoseconds are accepted only if the excess digits are 0.
/// Leap seconds (:60) are rejected. Does not allocate.
[[nodiscard]] std::expected<Timestamp, TimeParseError> parse_rfc3339(
    std::string_view text) noexcept;

/// Formats as RFC 3339 UTC with nanoseconds, e.g. "2023-02-09T20:32:50.714964855Z".
[[nodiscard]] std::string format_rfc3339(Timestamp timestamp);

}  // namespace hte
