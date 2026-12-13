#pragma once

#include <ostream>
#include <string>
#include <string_view>
#include <variant>

#include "hte/core/decimal.hpp"
#include "hte/market/instrument.hpp"
#include "hte/matching/orders.hpp"

namespace hte {

// Human-readable printing so gtest failures show event contents.

inline void PrintTo(const OrderAccepted& e, std::ostream* os) {
    *os << "Accepted{" << e.order.value() << "}";
}
inline void PrintTo(const OrderRejected& e, std::ostream* os) {
    *os << "Rejected{" << e.order.value() << ", " << to_string(e.reason) << "}";
}
inline void PrintTo(const TradeExecuted& e, std::ostream* os) {
    *os << "Trade{#" << e.trade_id << " inst=" << e.instrument.value()
        << " aggr=" << e.aggressor.value() << " rest=" << e.resting.value() << " "
        << to_string(e.aggressor_side) << " " << to_string(e.quantity) << "@" << to_string(e.price)
        << " aggr_left=" << to_string(e.aggressor_remaining)
        << " rest_left=" << to_string(e.resting_remaining) << "}";
}
inline void PrintTo(const OrderCanceled& e, std::ostream* os) {
    *os << "Canceled{" << e.order.value() << ", " << to_string(e.canceled_quantity) << ", "
        << to_string(e.reason) << "}";
}
inline void PrintTo(const CancelRejected& e, std::ostream* os) {
    *os << "CancelRejected{" << e.order.value() << ", " << to_string(e.reason) << "}";
}
inline void PrintTo(const OrderReplaced& e, std::ostream* os) {
    *os << "Replaced{" << e.order.value() << ", " << to_string(e.quantity) << "@"
        << to_string(e.price) << (e.priority_retained ? ", kept priority" : ", lost priority")
        << "}";
}
inline void PrintTo(const ReplaceRejected& e, std::ostream* os) {
    *os << "ReplaceRejected{" << e.order.value() << ", " << to_string(e.reason) << "}";
}

namespace test {

inline Price P(std::string_view text) {
    return parse_fixed<Price>(text).value();
}
inline Quantity Q(std::string_view text) {
    return parse_fixed<Quantity>(text).value();
}

/// Test instrument: tick 0.01, lot 0.001, min 0.001.
inline Instrument make_instrument(std::uint32_t id) {
    return Instrument{.id = InstrumentId{id},
                      .spec = InstrumentSpec{.symbol = "TEST" + std::to_string(id),
                                             .venue = Venue::Simulated,
                                             .asset_class = AssetClass::CryptoSpot,
                                             .base_asset = "BASE",
                                             .quote_asset = "USD",
                                             .tick_size = P("0.01"),
                                             .lot_size = Q("0.001"),
                                             .min_quantity = Q("0.001"),
                                             .min_notional = Amount::zero(),
                                             .session = SessionType::Continuous}};
}

}  // namespace test
}  // namespace hte
