#include "hte/core/clock.hpp"

#include <chrono>

namespace hte {

Timestamp RealtimeClock::now() const noexcept {
    return std::chrono::time_point_cast<Duration>(std::chrono::system_clock::now());
}

std::expected<void, ClockError> SimulatedClock::advance_to(Timestamp time) noexcept {
    if (time < now_) {
        return std::unexpected(ClockError::NonMonotonic);
    }
    now_ = time;
    return {};
}

std::expected<void, ClockError> SimulatedClock::advance_by(Duration delta) noexcept {
    if (delta < Duration::zero()) {
        return std::unexpected(ClockError::NonMonotonic);
    }
    now_ += delta;
    return {};
}

}  // namespace hte
