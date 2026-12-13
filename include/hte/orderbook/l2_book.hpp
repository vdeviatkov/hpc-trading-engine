#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string_view>

#include "hte/core/fixed_point.hpp"
#include "hte/core/side.hpp"
#include "hte/core/strong_id.hpp"
#include "hte/core/time.hpp"
#include "hte/events/market_events.hpp"
#include "hte/orderbook/book_level.hpp"

namespace hte {

/// Lifecycle of a market-data book:
///
///   AwaitingSnapshot ──Reset──► Snapshotting ──SnapshotEnd──► Valid
///                                    ▲                          │
///                                  Reset                        │ error or invalidate()
///                                    │                          ▼
///                                 Invalid ◄─────────────────────┘
///
/// Reset is accepted in every state. Any malformed input or protocol
/// violation in any state moves the book to Invalid (fail closed); only a new
/// snapshot (Reset, snapshot levels, SnapshotEnd) recovers it. Only a Valid
/// book may be used for trading decisions.
enum class BookState : std::uint8_t {
    AwaitingSnapshot,  ///< No data yet.
    Snapshotting,      ///< Between BookResetEvent and BookSnapshotEndEvent.
    Valid,             ///< Snapshot complete; deltas applied.
    Invalid,           ///< Error or explicit invalidation; needs a new snapshot.
};

enum class L2BookError : std::uint8_t {
    WrongInstrument,     ///< Event is for a different instrument.
    NonPositivePrice,    ///< Price <= 0.
    NegativeQuantity,    ///< Quantity < 0.
    UnexpectedSnapshot,  ///< Snapshot update / end outside Snapshotting.
    UnexpectedDelta,     ///< Delta while not Valid (e.g. during a snapshot).
};

[[nodiscard]] std::string_view to_string(BookState state) noexcept;
[[nodiscard]] std::string_view to_string(L2BookError error) noexcept;

/// Reference aggregated price-level (L2) book reconstructed from normalized
/// market data events. One instance per instrument.
///
/// Venue-specific concerns (sequence numbers, checksums, resubscription) live
/// in adapters; an adapter that detects a gap calls invalidate() or emits a
/// BookResetEvent. This book validates only what it can see.
///
/// A crossed or locked book (best bid >= best ask) is representable and
/// reported by is_crossed(); it does not invalidate the book because some
/// venues publish it transiently. Consumers should require is_tradable().
///
/// Implementation: std::map per side. Simple and obviously correct; the
/// optimized variants in Phase 3 are tested against it.
///
/// Thread-safety: none; owned by a single event-loop thread.
class L2Book {
public:
    explicit L2Book(InstrumentId instrument) noexcept : instrument_{instrument} {}

    [[nodiscard]] InstrumentId instrument() const noexcept { return instrument_; }
    [[nodiscard]] BookState state() const noexcept { return state_; }
    [[nodiscard]] bool is_valid() const noexcept { return state_ == BookState::Valid; }

    /// True if both sides are non-empty and best bid >= best ask.
    [[nodiscard]] bool is_crossed() const noexcept;

    /// Valid and not crossed: safe input for trading decisions.
    [[nodiscard]] bool is_tradable() const noexcept { return is_valid() && !is_crossed(); }

    [[nodiscard]] std::optional<BookLevel> best_bid() const noexcept;
    [[nodiscard]] std::optional<BookLevel> best_ask() const noexcept;

    /// Quantity resting at exactly `price` on `side` (zero if none).
    [[nodiscard]] Quantity quantity_at(Side side, Price price) const noexcept;

    [[nodiscard]] std::size_t level_count(Side side) const noexcept;

    /// Copies up to out.size() levels of `side`, best first. Returns the count.
    std::size_t depth(Side side, std::span<BookLevel> out) const noexcept;

    /// Receive time of the last applied event (for staleness checks).
    [[nodiscard]] Timestamp last_receive_time() const noexcept { return last_receive_time_; }

    /// Clears the book and starts a snapshot.
    std::expected<void, L2BookError> apply(const BookResetEvent& event);
    /// Applies a snapshot level or a delta, depending on event.kind.
    std::expected<void, L2BookError> apply(const BookLevelUpdate& event);
    /// Completes a snapshot; the book becomes Valid.
    std::expected<void, L2BookError> apply(const BookSnapshotEndEvent& event);

    /// Marks the book unusable until the next snapshot (e.g. sequence gap).
    void invalidate() noexcept { state_ = BookState::Invalid; }

private:
    using Bids = std::map<Price, Quantity, std::greater<>>;
    using Asks = std::map<Price, Quantity, std::less<>>;

    std::expected<void, L2BookError> fail(L2BookError error) noexcept;
    void set_level(Side side, Price price, Quantity quantity);
    void clear() noexcept;

    InstrumentId instrument_;
    BookState state_{BookState::AwaitingSnapshot};
    Timestamp last_receive_time_{};
    Bids bids_;
    Asks asks_;
};

}  // namespace hte
