#include "hte/events/timer_queue.hpp"

#include <algorithm>

namespace hte {

namespace {

/// std::push_heap builds a max-heap; "greater" yields a min-heap on (due, id).
struct Later {
    template <typename E>
    bool operator()(const E& a, const E& b) const noexcept {
        return a.due != b.due ? a.due > b.due : a.id > b.id;
    }
};

}  // namespace

std::uint64_t TimerQueue::schedule(Timestamp due) {
    const std::uint64_t id = next_id_++;
    push_heap(Entry{.due = due, .id = id});
    return id;
}

bool TimerQueue::cancel(std::uint64_t timer_id) {
    if (timer_id == 0 || timer_id >= next_id_ || cancelled_.contains(timer_id)) {
        return false;
    }
    // Only pending timers can be cancelled; a linear check keeps the
    // structure simple (cancellation is rare compared with scheduling).
    const bool pending =
        std::ranges::any_of(heap_, [timer_id](const Entry& e) { return e.id == timer_id; });
    if (!pending) {
        return false;
    }
    cancelled_.insert(timer_id);
    return true;
}

std::optional<Timestamp> TimerQueue::next_due() {
    discard_cancelled_front();
    if (heap_.empty()) {
        return std::nullopt;
    }
    return heap_.front().due;
}

std::optional<TimerEvent> TimerQueue::pop_due(Timestamp now) {
    discard_cancelled_front();
    if (heap_.empty() || heap_.front().due > now) {
        return std::nullopt;
    }
    const Entry entry = pop_heap();
    return TimerEvent{.timer_id = entry.id, .scheduled_time = entry.due};
}

void TimerQueue::discard_cancelled_front() {
    while (!heap_.empty() && cancelled_.contains(heap_.front().id)) {
        cancelled_.erase(pop_heap().id);
    }
}

void TimerQueue::push_heap(Entry entry) {
    heap_.push_back(entry);
    std::ranges::push_heap(heap_, Later{});
}

TimerQueue::Entry TimerQueue::pop_heap() {
    std::ranges::pop_heap(heap_, Later{});
    const Entry entry = heap_.back();
    heap_.pop_back();
    return entry;
}

}  // namespace hte
