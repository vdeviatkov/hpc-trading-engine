#pragma once

#include <cstdint>
#include <string_view>
#include <type_traits>
#include <variant>

#include "hte/core/fixed_point.hpp"
#include "hte/core/side.hpp"
#include "hte/core/strong_id.hpp"
#include "hte/core/time.hpp"

namespace hte {

/// Normalized, venue-independent market events.
///
/// Adapters translate venue messages into these types; everything downstream
/// (books, strategies, recorder, backtester) consumes only these. All event
/// types are trivially copyable fixed-size PODs so they can be passed through
/// queues and written to binary event logs without serialization logic.

/// Metadata common to every market event.
struct EventHeader {
    InstrumentId instrument;
    /// Venue-provided event time. Epoch (default) if the venue provides none.
    Timestamp exchange_time;
    /// Local time the message was received (RealtimeClock or replayed value).
    Timestamp receive_time;
    /// Venue/channel sequence number where the protocol provides one, else 0.
    /// Semantics are adapter-specific (e.g. per-channel vs per-instrument).
    std::uint64_t venue_sequence{0};
};

enum class AggressorSide : std::uint8_t {
    Unknown,
    Buy,   ///< Buyer lifted the offer.
    Sell,  ///< Seller hit the bid.
};

struct TradeEvent {
    EventHeader header;
    Price price;
    Quantity quantity;
    AggressorSide aggressor{AggressorSide::Unknown};
};

/// Top-of-book (L1) quote. A side with zero quantity is empty.
struct QuoteEvent {
    EventHeader header;
    Price bid_price;
    Quantity bid_quantity;
    Price ask_price;
    Quantity ask_quantity;

    [[nodiscard]] constexpr bool has_bid() const noexcept { return bid_quantity.is_positive(); }
    [[nodiscard]] constexpr bool has_ask() const noexcept { return ask_quantity.is_positive(); }

    /// True if both sides are present and bid >= ask. Crossed or locked
    /// quotes occur legitimately on some feeds but must not be traded on blindly.
    [[nodiscard]] constexpr bool is_crossed_or_locked() const noexcept {
        return has_bid() && has_ask() && bid_price >= ask_price;
    }
};

enum class BookUpdateKind : std::uint8_t {
    Snapshot,  ///< Part of a full book snapshot; replaces all prior state.
    Delta,     ///< Incremental change to a single level.
};

/// Aggregated price-level (L2) update: the total quantity resting at `price`
/// on `side` is now `quantity`. Zero quantity removes the level.
/// A snapshot is delivered as BookResetEvent, then zero or more Snapshot
/// updates, then BookSnapshotEndEvent. L2 data contains no individual orders.
struct BookLevelUpdate {
    EventHeader header;
    Price price;
    Quantity quantity;
    Side side{Side::Buy};
    BookUpdateKind kind{BookUpdateKind::Delta};
};

/// Clears the local book for an instrument and starts a snapshot, e.g. on
/// (re)subscription or after a detected sequence gap. The book is not valid
/// until the matching BookSnapshotEndEvent.
struct BookResetEvent {
    EventHeader header;
};

/// Marks the end of a snapshot started by BookResetEvent. An explicit marker
/// is required: an empty snapshot is otherwise indistinguishable from one
/// still in progress.
struct BookSnapshotEndEvent {
    EventHeader header;
};

/// OHLCV bar. `header.exchange_time` is the bar's *start* time.
struct BarEvent {
    EventHeader header;
    Duration interval;
    Price open;
    Price high;
    Price low;
    Price close;
    Quantity volume;
};

enum class TradingStatus : std::uint8_t {
    Unknown,
    PreOpen,
    Trading,
    Halted,
    Closed,
};

[[nodiscard]] constexpr std::string_view to_string(TradingStatus status) noexcept {
    switch (status) {
        case TradingStatus::Unknown:
            return "unknown";
        case TradingStatus::PreOpen:
            return "pre_open";
        case TradingStatus::Trading:
            return "trading";
        case TradingStatus::Halted:
            return "halted";
        case TradingStatus::Closed:
            return "closed";
    }
    return "unknown";
}

struct InstrumentStatusEvent {
    EventHeader header;
    TradingStatus status{TradingStatus::Unknown};
};

using MarketEvent = std::variant<TradeEvent, QuoteEvent, BookLevelUpdate, BookResetEvent,
                                 BookSnapshotEndEvent, BarEvent, InstrumentStatusEvent>;

[[nodiscard]] constexpr const EventHeader& header_of(const MarketEvent& event) noexcept {
    return std::visit([](const auto& e) -> const EventHeader& { return e.header; }, event);
}

/// Timer callback scheduled by a strategy or component, driven by the Clock.
struct TimerEvent {
    std::uint64_t timer_id{0};
    Timestamp scheduled_time;
};

static_assert(std::is_trivially_copyable_v<EventHeader>);
static_assert(std::is_trivially_copyable_v<TradeEvent>);
static_assert(std::is_trivially_copyable_v<QuoteEvent>);
static_assert(std::is_trivially_copyable_v<BookLevelUpdate>);
static_assert(std::is_trivially_copyable_v<BookResetEvent>);
static_assert(std::is_trivially_copyable_v<BookSnapshotEndEvent>);
static_assert(std::is_trivially_copyable_v<BarEvent>);
static_assert(std::is_trivially_copyable_v<InstrumentStatusEvent>);
static_assert(std::is_trivially_copyable_v<TimerEvent>);
static_assert(std::is_trivially_copyable_v<MarketEvent>);

}  // namespace hte
