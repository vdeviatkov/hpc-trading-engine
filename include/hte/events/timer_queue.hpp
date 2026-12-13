#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_set>
#include <vector>

#include "hte/core/time.hpp"
#include "hte/events/market_events.hpp"

namespace hte {

/// Deterministic timer queue.
///
/// Timers fire in (due time, timer id) order; ids are assigned sequentially,
/// so timers due at the same instant fire in scheduling order. Cancellation
/// is lazy (cancelled entries are skipped when they reach the front).
///
/// The heap and the cancelled set grow with the number of pending timers;
/// steady-state scheduling allocates only when exceeding the previous
/// high-water mark. Not thread-safe: owned by the event loop thread.
class TimerQueue {
public:
    /// Schedules a timer at `due`; returns its id (never 0).
    std::uint64_t schedule(Timestamp due);

    /// Cancels a pending timer. Returns false if it already fired, was
    /// cancelled, or never existed.
    bool cancel(std::uint64_t timer_id);

    /// Due time of the earliest pending timer.
    [[nodiscard]] std::optional<Timestamp> next_due();

    /// Removes and returns the earliest timer if it is due at or before `now`.
    std::optional<TimerEvent> pop_due(Timestamp now);

    [[nodiscard]] std::size_t pending() const noexcept { return heap_.size() - cancelled_.size(); }

private:
    struct Entry {
        Timestamp due;
        std::uint64_t id;
    };
    void discard_cancelled_front();
    void push_heap(Entry entry);
    Entry pop_heap();

    std::vector<Entry> heap_;  // min-heap on (due, id)
    std::unordered_set<std::uint64_t> cancelled_;
    std::uint64_t next_id_{1};
};

}  // namespace hte
