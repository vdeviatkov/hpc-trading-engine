#include "hte/events/event_loop.hpp"

#include <algorithm>

namespace hte {

bool ReplayLoop::fire_timers_until(Timestamp until, ReplayStats& stats) {
    while (true) {
        const auto due = timers_.next_due();
        if (!due || *due > until) {
            return true;
        }
        // Timers scheduled in the past (before now) fire at the current time.
        (void)clock_.advance_to(std::max(*due, clock_.now()));
        const auto timer = timers_.pop_due(clock_.now());
        handler_.on_timer(*timer, context_);
        ++stats.timers_fired;
        if (context_.stop_requested()) {
            return false;
        }
    }
}

ReplayStats ReplayLoop::run(EventSource& source, std::optional<Timestamp> end) {
    ReplayStats stats;
    while (!context_.stop_requested()) {
        auto next = source.next();
        if (!next) {
            if (end) {
                fire_timers_until(*end, stats);
                (void)clock_.advance_to(std::max(*end, clock_.now()));
            }
            break;
        }
        Timestamp time = next->time;
        if (time < clock_.now()) {
            ++stats.clock_regressions;
            time = clock_.now();
        }
        if (end && time > *end) {
            fire_timers_until(*end, stats);
            break;
        }
        if (!fire_timers_until(time, stats)) {
            break;
        }
        (void)clock_.advance_to(time);
        if (stats.events++ == 0) {
            stats.first_event = time;
        }
        stats.last_event = time;
        handler_.on_market_event(next->event, context_);
    }
    return stats;
}

}  // namespace hte
