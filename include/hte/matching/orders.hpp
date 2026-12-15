#pragma once

#include <cstdint>
#include <string_view>
#include <type_traits>
#include <variant>

#include "hte/core/fixed_point.hpp"
#include "hte/core/side.hpp"
#include "hte/core/strong_id.hpp"

namespace hte {

/// Requests and reports of the exchange matching engine (simulated venue).
/// These model what an *exchange* sees; the engine-side OMS (Phase 7) has
/// its own order model.

enum class OrderType : std::uint8_t {
    Limit,
    Market,  ///< Executes against the opposite side at any price; never rests.
};

enum class TimeInForce : std::uint8_t {
    GoodTillCancel,     ///< Rests until filled or canceled (limit only).
    ImmediateOrCancel,  ///< Fills what it can immediately; remainder expires.
    FillOrKill,         ///< Fills completely and immediately, or not at all.
};

struct NewOrder {
    OrderId id;
    InstrumentId instrument;
    Side side{Side::Buy};
    OrderType type{OrderType::Limit};
    TimeInForce time_in_force{TimeInForce::GoodTillCancel};
    Price price;  ///< Limit price; ignored for market orders.
    Quantity quantity;
};

/// Changes a resting order's price and/or remaining (leaves) quantity.
///
/// Priority: the order keeps its time priority only if the price is unchanged
/// and the quantity does not increase. Otherwise it is re-sequenced to the
/// back of the queue and, if the new price crosses the book, executes
/// immediately as an aggressor.
struct ReplaceOrder {
    OrderId id;
    Price price;
    Quantity quantity;  ///< New remaining quantity (not including past fills).
};

enum class RejectReason : std::uint8_t {
    InvalidOrderId,
    DuplicateOrderId,  ///< Id belongs to an order currently resting.
    UnknownInstrument,
    InvalidPrice,        ///< Non-positive or not a multiple of the tick size.
    InvalidQuantity,     ///< Non-positive, below minimum or not a multiple of the lot size.
    InvalidTimeInForce,  ///< E.g. a good-till-cancel market order.
    UnknownOrder,        ///< Cancel/replace for an order that is not resting.
    CapacityExceeded,    ///< Preallocated engine capacity (orders/levels) exhausted.
    VenueRejected,       ///< Venue reported rejection without a matching-engine reason.
};

enum class CancelReason : std::uint8_t {
    Requested,      ///< Explicit cancel request.
    Expired,        ///< IOC/FOK/market remainder that could not execute.
    VenueCanceled,  ///< Venue confirmed cancellation without attributing its cause.
};

[[nodiscard]] std::string_view to_string(OrderType type) noexcept;
[[nodiscard]] std::string_view to_string(TimeInForce tif) noexcept;
[[nodiscard]] std::string_view to_string(RejectReason reason) noexcept;
[[nodiscard]] std::string_view to_string(CancelReason reason) noexcept;

// -- Reports ------------------------------------------------------------------
//
// For every valid NewOrder the engine emits OrderAccepted first, then zero or
// more TradeExecuted, then at most one OrderCanceled{Expired} for any
// remainder that cannot rest. A rejected request produces a single
// OrderRejected / CancelRejected / ReplaceRejected and changes no state.

struct OrderAccepted {
    OrderId order;
    friend constexpr bool operator==(const OrderAccepted&, const OrderAccepted&) noexcept = default;
};

struct OrderRejected {
    OrderId order;
    RejectReason reason{};
    friend constexpr bool operator==(const OrderRejected&, const OrderRejected&) noexcept = default;
};

/// One execution between an incoming (aggressor) and a resting order, at the
/// resting order's price.
struct TradeExecuted {
    std::uint64_t trade_id{0};  ///< Engine-wide sequence, starting at 1.
    InstrumentId instrument;
    OrderId aggressor;
    OrderId resting;
    Side aggressor_side{Side::Buy};
    Price price;
    Quantity quantity;
    Quantity aggressor_remaining;  ///< Aggressor leaves after this trade.
    Quantity resting_remaining;    ///< Resting leaves after this trade (0 = filled).
    friend constexpr bool operator==(const TradeExecuted&, const TradeExecuted&) noexcept = default;
};

struct OrderCanceled {
    OrderId order;
    Quantity canceled_quantity;
    CancelReason reason{};
    friend constexpr bool operator==(const OrderCanceled&, const OrderCanceled&) noexcept = default;
};

struct CancelRejected {
    OrderId order;
    RejectReason reason{};
    friend constexpr bool operator==(const CancelRejected&,
                                     const CancelRejected&) noexcept = default;
};

struct OrderReplaced {
    OrderId order;
    Price price;
    Quantity quantity;
    bool priority_retained{false};
    friend constexpr bool operator==(const OrderReplaced&, const OrderReplaced&) noexcept = default;
};

struct ReplaceRejected {
    OrderId order;
    RejectReason reason{};
    friend constexpr bool operator==(const ReplaceRejected&,
                                     const ReplaceRejected&) noexcept = default;
};

using MatchEvent = std::variant<OrderAccepted, OrderRejected, TradeExecuted, OrderCanceled,
                                CancelRejected, OrderReplaced, ReplaceRejected>;

static_assert(std::is_trivially_copyable_v<MatchEvent>);

}  // namespace hte
