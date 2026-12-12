#pragma once

#include <cstdint>
#include <expected>
#include <string_view>

#include "hte/core/time.hpp"

namespace hte {

/// Source of "current time" for engine logic (strategies, OMS, risk).
///
/// Engine components must obtain time only through a Clock, never by calling
/// std::chrono clocks directly. This is what makes backtests deterministic:
/// the same component code runs against RealtimeClock in paper/live trading
/// and against SimulatedClock in backtests and replay.
///
/// Both implementations are `final`, so code holding a concrete clock type is
/// devirtualized; the interface exists for wiring, not for the hot path.
class Clock {
public:
    Clock() = default;
    Clock(const Clock&) = delete;
    Clock& operator=(const Clock&) = delete;
    Clock(Clock&&) = delete;
    Clock& operator=(Clock&&) = delete;
    virtual ~Clock() = default;

    [[nodiscard]] virtual Timestamp now() const noexcept = 0;
};

/// Wall-clock time from std::chrono::system_clock. Thread-safe.
///
/// Note: system_clock may step (NTP adjustments) and is not monotonic. Use
/// monotonic_now() for latency measurement.
class RealtimeClock final : public Clock {
public:
    [[nodiscard]] Timestamp now() const noexcept override;
};

enum class ClockError : std::uint8_t {
    NonMonotonic,  ///< Attempted to move simulated time backwards.
};

[[nodiscard]] constexpr std::string_view to_string(ClockError error) noexcept {
    switch (error) {
        case ClockError::NonMonotonic:
            return "simulated time cannot move backwards";
    }
    return "unknown";
}

/// Manually driven clock for backtesting and replay.
///
/// Time only moves forward and only when the driver (backtest event loop)
/// advances it, typically to each event's timestamp before dispatching it.
/// Not thread-safe: owned and advanced by a single event-loop thread.
class SimulatedClock final : public Clock {
public:
    explicit SimulatedClock(Timestamp start = Timestamp{}) noexcept : now_{start} {}

    [[nodiscard]] Timestamp now() const noexcept override { return now_; }

    /// Sets the current time to `time`. Fails if `time` < now().
    [[nodiscard]] std::expected<void, ClockError> advance_to(Timestamp time) noexcept;

    /// Advances the current time by `delta`. Fails if `delta` is negative.
    [[nodiscard]] std::expected<void, ClockError> advance_by(Duration delta) noexcept;

private:
    Timestamp now_;
};

}  // namespace hte
