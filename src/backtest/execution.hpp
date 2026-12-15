#pragma once

#include "hte/backtest/backtest.hpp"

namespace hte::backtest::detail {
// Only these immutable execution terms cross the latency boundary.
struct Outcome {
    OrderId id;
    Price price;
    Quantity quantity;
    Amount gross;
    Amount fee;
};

// No future tape prints are attributed to a resting order. At most the
// visible touch, less prior consumption and competing volume, can execute.
std::expected<Outcome, Error> decide(OrderId id, const oms::OrderIntent& intent,
                                     const QuoteEvent& quote, Quantity used,
                                     const InstrumentSpec& spec, const Config& config);
}  // namespace hte::backtest::detail
