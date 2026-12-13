#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "hte/core/hash.hpp"
#include "hte/events/event_loop.hpp"
#include "hte/orderbook/l2_book.hpp"

namespace hte {

/// Event handler that fingerprints everything it observes, for determinism
/// checks: replaying identical input must produce an identical fingerprint.
///
/// - Every market event is hashed in canonical encoding together with the
///   simulated time at delivery, then applied to an L2 book per instrument.
/// - A recurring timer (first due one interval after the first event) hashes
///   the timer id, its time and every book's state and best levels, which
///   also exercises timer scheduling and event/timer interleaving.
class DeterminismProbe final : public EventHandler {
public:
    /// `instrument_count`: books for InstrumentId 0..count-1.
    DeterminismProbe(std::size_t instrument_count, Duration snapshot_interval);

    void on_market_event(const MarketEvent& event, EventContext& context) override;
    void on_timer(const TimerEvent& timer, EventContext& context) override;

    [[nodiscard]] std::uint64_t fingerprint() const noexcept { return hash_.value(); }
    [[nodiscard]] std::uint64_t events() const noexcept { return events_; }
    [[nodiscard]] std::uint64_t snapshots() const noexcept { return snapshots_; }
    [[nodiscard]] const std::vector<L2Book>& books() const noexcept { return books_; }

private:
    Duration interval_;
    std::vector<L2Book> books_;
    Fnv1a64 hash_;
    std::vector<std::byte> scratch_;
    std::uint64_t events_ = 0;
    std::uint64_t snapshots_ = 0;
    bool timer_started_ = false;
};

}  // namespace hte
