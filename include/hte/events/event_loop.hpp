#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "hte/core/clock.hpp"
#include "hte/core/spsc_queue.hpp"
#include "hte/core/thread.hpp"
#include "hte/events/market_events.hpp"
#include "hte/events/timer_queue.hpp"

namespace hte {

/// What event handlers may do: read the loop's clock, schedule and cancel
/// timers, and stop the loop. Handlers never read wall-clock time directly,
/// so the same handler code is deterministic under SimulatedClock.
class EventContext {
public:
    EventContext(const Clock& clock, TimerQueue& timers) noexcept
        : clock_{clock}, timers_{timers} {}

    [[nodiscard]] Timestamp now() const noexcept { return clock_.now(); }
    std::uint64_t schedule_at(Timestamp due) { return timers_.schedule(due); }
    std::uint64_t schedule_after(Duration delay) { return timers_.schedule(now() + delay); }
    bool cancel_timer(std::uint64_t timer_id) { return timers_.cancel(timer_id); }
    void stop() noexcept { stop_requested_ = true; }
    [[nodiscard]] bool stop_requested() const noexcept { return stop_requested_; }

private:
    const Clock& clock_;
    TimerQueue& timers_;
    bool stop_requested_ = false;
};

/// Consumer of the event stream (books, strategies, recorders, probes).
class EventHandler {
public:
    EventHandler() = default;
    EventHandler(const EventHandler&) = delete;
    EventHandler& operator=(const EventHandler&) = delete;
    EventHandler(EventHandler&&) = delete;
    EventHandler& operator=(EventHandler&&) = delete;
    virtual ~EventHandler() = default;

    virtual void on_market_event(const MarketEvent& event, EventContext& context) = 0;
    virtual void on_timer(const TimerEvent& /*timer*/, EventContext& /*context*/) {}
};

/// A market event and the time at which the engine observed it.
struct TimedEvent {
    Timestamp time;
    MarketEvent event;
};

/// Time-ordered source of events for replay (recorded logs, generators).
class EventSource {
public:
    EventSource() = default;
    EventSource(const EventSource&) = delete;
    EventSource& operator=(const EventSource&) = delete;
    EventSource(EventSource&&) = delete;
    EventSource& operator=(EventSource&&) = delete;
    virtual ~EventSource() = default;

    /// Next event, or std::nullopt when exhausted.
    virtual std::optional<TimedEvent> next() = 0;
    /// True if a read failed or an incomplete file was encountered. Replay
    /// diagnostics can inspect the prefix, but backtests require complete input.
    [[nodiscard]] virtual bool incomplete() const noexcept { return false; }
};

struct ReplayStats {
    std::uint64_t events = 0;
    std::uint64_t timers_fired = 0;
    /// Events whose time was earlier than the current simulated time (e.g. a
    /// wall-clock step in the recording); delivered at the current time.
    std::uint64_t clock_regressions = 0;
    Timestamp first_event{};
    Timestamp last_event{};
};

/// Deterministic, single-threaded replay loop driven by a SimulatedClock.
///
/// Ordering rules (identical input => identical callback sequence):
/// 1. Before delivering an event at time t, every timer due at or before t
///    fires, in (due, id) order, with the clock advanced to the timer's due
///    time. A timer due exactly at t therefore fires before the event.
/// 2. The clock is then advanced to t and the event delivered. Simulated
///    time never moves backwards: an event older than the current time is
///    delivered at the current time and counted as a clock regression.
/// 3. Timers scheduled from callbacks fire in the same pass if already due.
/// 4. After the source is exhausted, timers due at or before `end` fire.
///
/// Thread-safety: none; run() executes entirely on the calling thread.
class ReplayLoop {
public:
    ReplayLoop(SimulatedClock& clock, EventHandler& handler) noexcept
        : clock_{clock}, handler_{handler}, context_{clock, timers_} {}

    /// Lets callers schedule timers before run().
    [[nodiscard]] EventContext& context() noexcept { return context_; }

    ReplayStats run(EventSource& source, std::optional<Timestamp> end = std::nullopt);

private:
    /// Fires every timer due at or before `until`; returns false if stopped.
    bool fire_timers_until(Timestamp until, ReplayStats& stats);

    SimulatedClock& clock_;
    EventHandler& handler_;
    TimerQueue timers_;
    EventContext context_;
};

struct LiveLoopStats {
    std::uint64_t events = 0;
    std::uint64_t timers_fired = 0;
    std::uint64_t idle_polls = 0;
};

/// Real-time event loop fed by a single producer thread (e.g. a venue
/// adapter) through an SpscQueue. The loop thread is the queue's consumer
/// and the only thread touching the handler and timers.
///
/// Each iteration drains up to `kBatch` queued events, then fires due timers
/// (in (due, id) order, against `clock`). When there is no work it spins
/// with cpu_relax() (busy-polling, the low-latency choice; it burns a core).
///
/// Thread-safety: run() on one thread; request_stop() from any thread.
template <std::size_t QueueCapacity>
class LiveLoop {
public:
    using Queue = SpscQueue<MarketEvent, QueueCapacity>;
    static constexpr std::size_t kBatch = 64;

    LiveLoop(const Clock& clock, Queue& queue, EventHandler& handler) noexcept
        : clock_{clock}, queue_{queue}, handler_{handler}, context_{clock, timers_} {}

    [[nodiscard]] EventContext& context() noexcept { return context_; }

    /// Thread-safe. The loop exits after finishing the current iteration.
    void request_stop() noexcept { stop_.store(true, std::memory_order_release); }

    LiveLoopStats run() {
        LiveLoopStats stats;
        std::array<MarketEvent, kBatch> batch{};
        while (!stop_.load(std::memory_order_acquire) && !context_.stop_requested()) {
            const std::size_t count = queue_.pop_batch(batch);
            for (std::size_t i = 0; i < count; ++i) {
                handler_.on_market_event(batch[i], context_);
            }
            stats.events += count;
            const Timestamp now = clock_.now();
            std::size_t fired = 0;
            while (const auto timer = timers_.pop_due(now)) {
                handler_.on_timer(*timer, context_);
                ++fired;
            }
            stats.timers_fired += fired;
            if (count == 0 && fired == 0) {
                ++stats.idle_polls;
                cpu_relax();
            }
        }
        return stats;
    }

private:
    const Clock& clock_;
    Queue& queue_;
    EventHandler& handler_;
    TimerQueue timers_;
    EventContext context_;
    std::atomic<bool> stop_{false};
};

}  // namespace hte
