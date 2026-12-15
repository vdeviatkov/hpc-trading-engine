#pragma once

#include <cstdint>
#include <string_view>
#include <type_traits>
#include <variant>

#include "hte/core/fixed_point.hpp"
#include "hte/core/side.hpp"
#include "hte/core/strong_id.hpp"
#include "hte/core/time.hpp"
#include "hte/matching/orders.hpp"

namespace hte::oms {

/// Engine-assigned client order id, unique per session. Sent to the venue
/// with every request and echoed in every execution report.
using ClientOrderId = OrderId;

/// What a strategy wants: separate from what was sent and from what the
/// venue reports. Quantities are totals; prices are limit prices (ignored
/// for market orders).
struct OrderIntent {
    InstrumentId instrument;
    Side side{Side::Buy};
    OrderType type{OrderType::Limit};
    TimeInForce time_in_force{TimeInForce::GoodTillCancel};
    Price price;
    Quantity quantity;
};

enum class OrderState : std::uint8_t {
    PendingNew,       ///< Sent; no acknowledgement yet.
    Open,             ///< Acknowledged, nothing filled.
    PartiallyFilled,  ///< Acknowledged, partly filled, still working.
    PendingCancel,    ///< Cancel sent; fills may still arrive.
    PendingReplace,   ///< Replace sent; fills may still arrive.
    Unknown,          ///< Status uncertain (no ack before timeout); reconciling.
    Filled,           ///< Terminal.
    Canceled,         ///< Terminal (requested cancel, IOC/FOK expiry).
    Rejected,         ///< Terminal (venue rejected, or never reached the venue).
};

[[nodiscard]] std::string_view to_string(OrderState state) noexcept;

[[nodiscard]] constexpr bool is_terminal(OrderState s) noexcept {
    return s == OrderState::Filled || s == OrderState::Canceled || s == OrderState::Rejected;
}

enum class Liquidity : std::uint8_t {
    Maker,
    Taker,
    Unknown,  ///< Not attributed by the paper order snapshot.
};

// -- Execution reports (venue -> OMS) ------------------------------------------------
//
// `exec_id` is unique per report from a venue; the OMS ignores repeated
// exec_ids, which makes report processing idempotent.

struct ReportAck {
    ClientOrderId order;
    std::uint64_t exec_id{0};
    std::uint64_t venue_order_id{0};
};

struct ReportReject {
    ClientOrderId order;
    std::uint64_t exec_id{0};
    RejectReason reason{};
};

struct ReportFill {
    ClientOrderId order;
    std::uint64_t exec_id{0};
    Price price;
    Quantity quantity;
    Amount fee;  ///< In the instrument's quote currency.
    Liquidity liquidity{Liquidity::Taker};
};

struct ReportCanceled {
    ClientOrderId order;
    std::uint64_t exec_id{0};
    Quantity canceled_quantity;
    CancelReason reason{};
};

struct ReportCancelReject {
    ClientOrderId order;
    std::uint64_t exec_id{0};
    RejectReason reason{};
};

struct ReportReplaced {
    ClientOrderId order;
    std::uint64_t exec_id{0};
    Price price;
    Quantity leaves;  ///< New remaining quantity.
};

struct ReportReplaceReject {
    ClientOrderId order;
    std::uint64_t exec_id{0};
    RejectReason reason{};
};

enum class VenueOrderStatus : std::uint8_t {
    NotFound,  ///< The venue never received the order.
    Working,   ///< Live on the venue.
    Done,      ///< Filled, canceled or expired.
};

/// Response to a status request (reconciliation): the venue's view.
struct ReportStatus {
    ClientOrderId order;
    std::uint64_t exec_id{0};
    VenueOrderStatus status{VenueOrderStatus::NotFound};
    Quantity cum_filled;
    Quantity leaves;
    Price price;
    std::uint64_t query_id{};
};

using ReportBody =
    std::variant<ReportAck, ReportReject, ReportFill, ReportCanceled, ReportCancelReject,
                 ReportReplaced, ReportReplaceReject, ReportStatus>;

/// The simulator assigns contiguous session-wide execution IDs from 1.
/// Replay preserves exchange time and assigns a fresh receive time.
struct ExecutionReport {
    ReportBody body;
    Timestamp exchange_time;
    Timestamp receive_time;
};

static_assert(std::is_trivially_copyable_v<ExecutionReport>);

[[nodiscard]] constexpr ClientOrderId order_of(const ExecutionReport& report) noexcept {
    return std::visit([](const auto& r) { return r.order; }, report.body);
}
[[nodiscard]] constexpr std::uint64_t exec_id_of(const ExecutionReport& report) noexcept {
    return std::visit([](const auto& r) { return r.exec_id; }, report.body);
}

}  // namespace hte::oms
