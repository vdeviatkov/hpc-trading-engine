#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "hte/market/instrument.hpp"
#include "hte/matching/order_index.hpp"
#include "hte/matching/orders.hpp"
#include "hte/matching/reference_matching_engine.hpp"  // EngineError, RestingOrderInfo
#include "hte/orderbook/book_level.hpp"

namespace hte {

struct PooledMatchingEngineConfig {
    /// Maximum simultaneously resting orders across all instruments.
    std::uint32_t max_orders = 1U << 16;
    /// Maximum price levels per side of each instrument's book.
    std::uint32_t max_levels_per_side = 1U << 12;
};

/// Optimized price-time-priority matching engine. Same semantics and report
/// stream as ReferenceMatchingEngine (verified by differential tests), plus
/// one extra reject reason: CapacityExceeded.
///
/// Design (see docs/benchmarks/phase3.md for measurements):
/// - All memory is allocated in the constructor / add_instrument(). submit,
///   cancel and replace never allocate (verified by a test), provided the
///   caller's output vector has capacity.
/// - Orders live in a preallocated pool of 32-byte nodes linked into
///   intrusive doubly-linked FIFO lists per price level (O(1) cancel).
/// - Each price level keeps a running total, so best-level quantity, depth
///   and FOK checks are O(levels) instead of O(orders).
/// - Each book side is a flat vector of {key, level} sorted ascending with
///   the best price at the back (key = price for bids, -price for asks).
///   Activity concentrates near the touch, so inserts/erases move few
///   elements and the best level is always at the end.
/// - OrderId lookup uses a fixed-capacity open-addressing OrderIndex.
///
/// Capacity rule (deterministic, checked before any state change): a GTC
/// order is rejected with CapacityExceeded if the order pool is full, or if
/// its price needs a new level on a full side, even if it would have fully
/// executed. A replace is rejected likewise if it needs a new level on a full
/// side that removing the order would not free.
///
/// Thread-safety: none; single owner thread.
class PooledMatchingEngine {
public:
    explicit PooledMatchingEngine(const PooledMatchingEngineConfig& config = {});

    std::expected<void, EngineError> add_instrument(const Instrument& instrument);

    void submit(const NewOrder& order, std::vector<MatchEvent>& out);
    void cancel(OrderId id, std::vector<MatchEvent>& out);
    void replace(const ReplaceOrder& request, std::vector<MatchEvent>& out);

    [[nodiscard]] std::optional<BookLevel> best_bid(InstrumentId instrument) const;
    [[nodiscard]] std::optional<BookLevel> best_ask(InstrumentId instrument) const;
    std::size_t depth(InstrumentId instrument, Side side, std::span<BookLevel> out) const;

    [[nodiscard]] std::optional<RestingOrderInfo> find_order(OrderId id) const;
    [[nodiscard]] std::size_t resting_order_count() const noexcept { return index_.size(); }

    /// O(resting orders + capacity) structural check for tests.
    [[nodiscard]] std::optional<std::string> find_invariant_violation() const;

private:
    static constexpr std::uint32_t kNil = UINT32_MAX;

    struct OrderNode {
        OrderId id;
        Quantity remaining;
        std::uint32_t prev{kNil};
        std::uint32_t next{kNil};  // also the free-list link
        std::uint32_t level{kNil};
    };

    struct Level {
        Price price;
        Quantity total;            // sum of remaining over the FIFO
        std::uint32_t head{kNil};  // also the free-list link
        std::uint32_t tail{kNil};
        std::uint32_t book{kNil};
        Side side{Side::Buy};
    };

    /// Sorted ascending by key; best level at the back.
    struct LevelRef {
        std::int64_t key;
        std::uint32_t level;
    };

    struct Book {
        InstrumentId id;
        InstrumentSpec spec;
        std::array<std::vector<LevelRef>, 2> sides;  // [Buy], [Sell]
    };

    static constexpr std::size_t side_index(Side side) noexcept {
        return side == Side::Buy ? 0 : 1;
    }
    static constexpr std::int64_t level_key(Side side, Price price) noexcept {
        return side == Side::Buy ? price.raw() : -price.raw();
    }

    [[nodiscard]] std::uint32_t book_index(InstrumentId instrument) const noexcept;

    /// Index into `side` of the level with `key`, or of the insertion point.
    static std::size_t lower_bound(const std::vector<LevelRef>& side, std::int64_t key) noexcept;
    [[nodiscard]] bool has_level(const Book& book, Side side, Price price) const noexcept;

    Quantity match(std::uint32_t book, OrderId id, Side side, std::optional<Price> limit,
                   Quantity remaining, std::vector<MatchEvent>& out);
    [[nodiscard]] bool can_fill(const Book& book, Side side, std::optional<Price> limit,
                                Quantity quantity) const noexcept;

    void rest(std::uint32_t book, OrderId id, Side side, Price price, Quantity quantity);
    /// Unlinks and frees a resting order; erases its level if it empties.
    void remove_order(std::uint32_t node);

    std::uint32_t allocate_order() noexcept;
    void free_order(std::uint32_t node) noexcept;
    std::uint32_t allocate_level() noexcept;
    void free_level(std::uint32_t level) noexcept;

    PooledMatchingEngineConfig config_;
    std::vector<OrderNode> orders_;
    std::vector<Level> levels_;
    std::uint32_t free_order_head_{kNil};
    std::uint32_t free_level_head_{kNil};
    OrderIndex index_;
    std::vector<Book> books_;
    std::vector<std::uint32_t> book_by_instrument_;  // InstrumentId value -> books_ index
    std::uint64_t next_trade_id_{1};
};

}  // namespace hte
