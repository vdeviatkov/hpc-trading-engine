#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "hte/itch/itch_messages.hpp"
#include "hte/matching/order_index.hpp"
#include "hte/matching/paged_order_index.hpp"

namespace hte::itch {

struct OrderBookConfig {
    /// Maximum simultaneously live orders across all stocks.
    std::uint32_t max_orders = 1U << 24;
};

/// Aggregated price level. Prices are ITCH Price(4) integers.
struct PriceLevel {
    std::uint32_t price;
    std::uint64_t shares;
    std::uint32_t orders;
    friend constexpr bool operator==(const PriceLevel&, const PriceLevel&) noexcept = default;
};

struct OrderBookStats {
    std::uint64_t adds = 0;
    std::uint64_t executions = 0;  ///< 'E' and 'C'
    std::uint64_t cancels = 0;     ///< 'X'
    std::uint64_t deletes = 0;
    std::uint64_t replaces = 0;
    std::uint64_t peak_orders = 0;
    std::uint64_t peak_levels = 0;
    std::uint64_t max_reference = 0;  ///< Largest order reference number added
    // Consistency violations; all must be zero on a complete, valid feed.
    std::uint64_t unknown_order = 0;    ///< E/C/X/D/U for an order not on the book
    std::uint64_t overfill = 0;         ///< Executed/cancelled more than remaining
    std::uint64_t duplicate_order = 0;  ///< Add/replace with a live reference number
    std::uint64_t invalid_side = 0;
    std::uint64_t capacity_exceeded = 0;
    [[nodiscard]] std::uint64_t violations() const noexcept {
        return unknown_order + overfill + duplicate_order + invalid_side + capacity_exceeded;
    }
};

/// Order-level (L3) book for every stock on a TotalView-ITCH feed.
///
/// Applies the book-affecting messages per the specification: Add ('A','F')
/// inserts an order at the back of its price level; Executed ('E','C') and
/// Cancel ('X') reduce its displayed shares cumulatively and remove it at
/// zero; Delete ('D') removes it; Replace ('U') removes the original and adds
/// a new order (new reference number, new price and shares, same side and
/// stock, back of the queue). Trade ('P'), Cross Trade ('Q') and Broken
/// Trade ('B') do not affect the displayed book. Stock Directory ('R')
/// records symbols.
///
/// Data structures: a preallocated pool of order nodes linked into intrusive
/// FIFO lists per level, a pool of levels with running share totals, one
/// sorted level vector per stock and side (best at the back), and a
/// fixed-capacity open-addressing index from reference number to node.
///
/// `Index` maps order reference numbers to pool nodes. Measured options
/// (docs/benchmarks/phase5.md): PagedOrderIndex (default; direct-mapped,
/// exploits the dense increasing reference numbers), and open-addressing
/// BasicOrderIndex<IdentityHash> / BasicOrderIndex<MixHash>.
///
/// Fail-closed bookkeeping: messages that are inconsistent with the book are
/// counted in stats() and ignored rather than guessed at.
///
/// Allocation: orders and levels never allocate; a stock's level vector
/// grows only when that stock exceeds its previous maximum level count.
/// Thread-safety: none.
template <typename Index = PagedOrderIndex>
class BasicOrderBook {
public:
    explicit BasicOrderBook(const OrderBookConfig& config = {});

    void operator()(const AddOrder& m);
    void operator()(const OrderExecuted& m);
    void operator()(const OrderExecutedWithPrice& m);
    void operator()(const OrderCancel& m);
    void operator()(const OrderDelete& m);
    void operator()(const OrderReplace& m);
    void operator()(const StockDirectory& m);
    /// All other message types do not affect the displayed book.
    template <typename Message>
    void operator()(const Message&) noexcept {}

    [[nodiscard]] std::optional<PriceLevel> best_bid(std::uint16_t locate) const noexcept;
    [[nodiscard]] std::optional<PriceLevel> best_ask(std::uint16_t locate) const noexcept;
    /// Copies up to out.size() levels of one side ('B' or 'S'), best first.
    std::size_t depth(std::uint16_t locate, char side, std::span<PriceLevel> out) const noexcept;

    /// Symbol from the Stock Directory, or empty if none was seen.
    [[nodiscard]] std::string_view symbol(std::uint16_t locate) const noexcept;
    /// Locate code of a symbol, if seen in the Stock Directory.
    [[nodiscard]] std::optional<std::uint16_t> find_locate(std::string_view symbol) const noexcept;

    [[nodiscard]] std::size_t live_orders() const noexcept { return index_.size(); }
    [[nodiscard]] const Index& index() const noexcept { return index_; }
    [[nodiscard]] std::size_t live_levels() const noexcept { return live_levels_; }
    [[nodiscard]] const OrderBookStats& stats() const noexcept { return stats_; }
    /// Number of stocks whose best bid >= best ask.
    [[nodiscard]] std::size_t crossed_stocks() const noexcept;

    /// O(live orders + pool) structural check, for tests and end-of-run audits.
    [[nodiscard]] std::optional<std::string> find_invariant_violation() const;

private:
    static constexpr std::uint32_t kNil = UINT32_MAX;

    struct Order {
        std::uint64_t reference;
        std::uint32_t shares;
        std::uint32_t level;
        std::uint32_t prev;
        std::uint32_t next;  // also the free-list link
    };
    struct Level {
        std::uint64_t shares;
        std::uint32_t price;
        std::uint32_t head;  // also the free-list link
        std::uint32_t tail;
        std::uint32_t orders;
        std::uint16_t locate;
        char side;
    };
    struct LevelRef {
        std::int64_t key;  // price for bids, -price for asks: best is the largest
        std::uint32_t level;
    };
    struct Stock {
        std::array<std::vector<LevelRef>, 2> sides;  // [0] bids, [1] asks
        std::array<char, 8> symbol{};
        bool has_symbol = false;
    };

    static constexpr std::size_t side_index(char side) noexcept { return side == 'B' ? 0 : 1; }
    static constexpr std::int64_t key_of(char side, std::uint32_t price) noexcept {
        return side == 'B' ? static_cast<std::int64_t>(price) : -static_cast<std::int64_t>(price);
    }

    Stock& stock(std::uint16_t locate);
    void add(std::uint16_t locate, char side, std::uint64_t reference, std::uint32_t shares,
             std::uint32_t price);
    void reduce(std::uint64_t reference, std::uint32_t shares);
    void remove(std::uint32_t node);
    std::uint32_t find_order(std::uint64_t reference) noexcept;

    std::vector<Order> orders_;
    std::vector<Level> levels_;
    std::uint32_t free_order_{kNil};
    std::uint32_t free_level_{kNil};
    std::size_t live_levels_{0};
    Index index_;
    std::vector<Stock> stocks_;  // indexed by stock locate
    OrderBookStats stats_;
};

using OrderBook = BasicOrderBook<PagedOrderIndex>;

extern template class BasicOrderBook<BasicPagedOrderIndex<12>>;
extern template class BasicOrderBook<BasicPagedOrderIndex<16>>;
extern template class BasicOrderBook<BasicOrderIndex<IdentityHash>>;
extern template class BasicOrderBook<BasicOrderIndex<MixHash>>;

}  // namespace hte::itch
