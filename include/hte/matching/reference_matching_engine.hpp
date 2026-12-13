#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <list>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "hte/market/instrument.hpp"
#include "hte/matching/orders.hpp"
#include "hte/orderbook/book_level.hpp"

namespace hte {

enum class EngineError : std::uint8_t {
    DuplicateInstrument,
};

/// Snapshot of a resting order, for queries and tests.
struct RestingOrderInfo {
    OrderId id;
    InstrumentId instrument;
    Side side{Side::Buy};
    Price price;
    Quantity remaining;
};

/// Reference price-time-priority matching engine for simulated venues.
///
/// Semantics:
/// - Price-time priority: best price first, then earliest arrival.
/// - Trades execute at the resting order's price.
/// - Limit orders: GTC rests its remainder; IOC expires it; FOK executes
///   fully or expires without trading.
/// - Market orders: IOC or FOK only (GTC is rejected); never rest.
/// - Prices must be multiples of the instrument tick size and quantities
///   valid per InstrumentSpec (lot size, minimum).
/// - Order ids must be unique per session. The engine rejects ids of
///   currently resting orders; reuse of ids of completed orders is the
///   caller's responsibility (the OMS assigns unique ids).
/// - No self-trade prevention (orders carry no owner yet).
///
/// Every request appends its reports to `out` (never cleared by the engine),
/// so the caller can reuse one buffer.
///
/// Implementation: std::map of price levels, each a std::list FIFO, plus a
/// hash index from OrderId to list position. Deliberately simple: this is the
/// correctness reference that optimized engines are differentially tested
/// against. Deterministic: unordered containers are used only for lookup.
///
/// Thread-safety: none; single owner thread.
class ReferenceMatchingEngine {
public:
    /// Registers an instrument; its spec defines tick/lot validation.
    std::expected<void, EngineError> add_instrument(const Instrument& instrument);

    void submit(const NewOrder& order, std::vector<MatchEvent>& out);
    void cancel(OrderId id, std::vector<MatchEvent>& out);
    void replace(const ReplaceOrder& request, std::vector<MatchEvent>& out);

    [[nodiscard]] std::optional<BookLevel> best_bid(InstrumentId instrument) const;
    [[nodiscard]] std::optional<BookLevel> best_ask(InstrumentId instrument) const;

    /// Copies up to out.size() aggregated levels, best first. Returns the count.
    std::size_t depth(InstrumentId instrument, Side side, std::span<BookLevel> out) const;

    [[nodiscard]] std::optional<RestingOrderInfo> find_order(OrderId id) const;
    [[nodiscard]] std::size_t resting_order_count() const noexcept { return index_.size(); }

    /// Checks all structural invariants; returns a description of the first
    /// violation, or std::nullopt. O(number of resting orders): intended for
    /// tests and debug checks, not the hot path.
    [[nodiscard]] std::optional<std::string> find_invariant_violation() const;

private:
    struct Order {
        OrderId id;
        Quantity remaining;
    };
    using Level = std::list<Order>;  // FIFO: front = highest time priority
    struct Book {
        InstrumentSpec spec;
        std::map<Price, Level, std::greater<>> bids;  // best (highest) first
        std::map<Price, Level, std::less<>> asks;     // best (lowest) first
    };
    struct Locator {
        InstrumentId instrument;
        Side side;
        Price price;
        Level::iterator position;
    };

    Book* find_book(InstrumentId instrument);
    const Book* find_book(InstrumentId instrument) const;

    /// Executes `remaining` of an incoming order against the opposite side.
    /// `limit` is nullopt for market orders. Returns the unfilled quantity.
    Quantity match(Book& book, InstrumentId instrument, OrderId id, Side side,
                   std::optional<Price> limit, Quantity remaining, std::vector<MatchEvent>& out);

    /// True if the opposite side holds at least `quantity` at acceptable prices.
    static bool can_fill(const Book& book, Side side, std::optional<Price> limit,
                         Quantity quantity);

    void rest(Book& book, InstrumentId instrument, OrderId id, Side side, Price price,
              Quantity quantity);
    void remove_resting(Book& book, const Locator& locator);

    std::unordered_map<InstrumentId, Book> books_;
    std::unordered_map<OrderId, Locator> index_;
    std::uint64_t next_trade_id_{1};
};

}  // namespace hte
