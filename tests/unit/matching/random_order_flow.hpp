#pragma once

// Shared randomized order-flow generator and report-stream ledger for the
// matching differential tests. Uses the portable hte::uniform_int so a seed
// produces the same request stream on every platform and standard library.

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "hte/core/random.hpp"
#include "hte/matching/orders.hpp"
#include "hte/orderbook/book_level.hpp"

namespace hte::test {

constexpr std::int64_t kTick = 10'000'000;  // 0.01 at 1e-9 scale
constexpr std::int64_t kLot = 1'000'000;    // 0.001
constexpr std::int64_t kMidTicks = 10'000;  // 100.00

struct CancelRequest {
    OrderId id;
};

using Request = std::variant<NewOrder, CancelRequest, ReplaceOrder>;

template <typename Engine>
void apply_request(Engine& engine, const Request& request, std::vector<MatchEvent>& out) {
    if (const auto* order = std::get_if<NewOrder>(&request)) {
        engine.submit(*order, out);
    } else if (const auto* cancel = std::get_if<CancelRequest>(&request)) {
        engine.cancel(cancel->id, out);
    } else {
        engine.replace(std::get<ReplaceOrder>(request), out);
    }
}

/// Tracks each live order's leaves quantity purely from the report stream.
class LeavesLedger {
public:
    /// Records the quantity of the new order about to be submitted.
    void on_request(OrderId id, Quantity quantity) { pending_ = std::pair{id, quantity}; }

    /// Returns an error description, or empty if the event is consistent.
    std::string apply(const MatchEvent& event) {
        return std::visit([this](const auto& e) { return on(e); }, event);
    }

    [[nodiscard]] const std::map<OrderId, Quantity>& leaves() const { return leaves_; }

private:
    std::string on(const OrderAccepted& e) {
        if (!pending_ || pending_->first != e.order) {
            return "accepted an order that was not requested";
        }
        leaves_[e.order] = pending_->second;
        pending_.reset();
        return {};
    }
    std::string on(const OrderRejected&) { return {}; }
    std::string on(const CancelRejected&) { return {}; }
    std::string on(const ReplaceRejected&) { return {}; }
    std::string on(const OrderReplaced& e) {
        leaves_[e.order] = e.quantity;
        return {};
    }
    std::string on(const OrderCanceled& e) {
        const auto it = leaves_.find(e.order);
        if (it == leaves_.end() || it->second != e.canceled_quantity) {
            return "cancel quantity does not match leaves";
        }
        leaves_.erase(it);
        return {};
    }
    std::string on(const TradeExecuted& e) {
        if (!e.quantity.is_positive()) {
            return "non-positive trade quantity";
        }
        for (const auto& [id, reported] : {std::pair{e.aggressor, e.aggressor_remaining},
                                           std::pair{e.resting, e.resting_remaining}}) {
            const auto it = leaves_.find(id);
            if (it == leaves_.end()) {
                return "trade for unknown order";
            }
            it->second -= e.quantity;
            if (it->second != reported || it->second.is_negative()) {
                return "trade remaining does not match leaves";
            }
            if (it->second.is_zero()) {
                leaves_.erase(it);
            }
        }
        return {};
    }

    std::optional<std::pair<OrderId, Quantity>> pending_;
    std::map<OrderId, Quantity> leaves_;
};

/// Generates a random but adversarial request stream on instruments 0 and 1:
/// valid and invalid orders of all types, cancels and replaces of live, dead
/// and unknown ids, and targeted boundary cases (exact-size FOK, same-price
/// replace with equal quantity).
class RequestGenerator {
public:
    explicit RequestGenerator(std::uint64_t seed) : rng_{seed} {}

    int pick(int lo, int hi) { return uniform_int(rng_, lo, hi); }

    /// Next request. `state` is any engine used to query live orders and
    /// depth (queries only; it is not modified).
    template <typename Engine>
    Request next(const Engine& state) {
        // Bias toward cancels when the book is large, to keep it bounded.
        const int cancel_weight = state.resting_order_count() > 400 ? 45 : 20;
        const int roll = pick(0, 99);
        if (roll < 100 - cancel_weight - 15 || issued_.empty()) {
            return new_order(state);
        }
        if (roll < 100 - 15) {
            const OrderId id = pick(0, 19) == 0 ? OrderId{next_id_ + 1000}  // never issued
                                                : random_issued();
            return CancelRequest{id};
        }
        const OrderId id = random_issued();
        ReplaceOrder request{.id = id, .price = price(), .quantity = quantity()};
        if (const auto info = state.find_order(id); info && pick(0, 1) == 0) {
            // Same price with a reduced, equal or increased quantity:
            // exercises both sides of the keep-priority boundary.
            request.price = info->price;
            const std::int64_t lots = info->remaining.raw() / kLot;
            const std::array<std::int64_t, 3> choices{std::max<std::int64_t>(1, lots / 2), lots,
                                                      lots + 1};
            request.quantity =
                Quantity::from_raw(choices[static_cast<std::size_t>(pick(0, 2))] * kLot);
        }
        return request;
    }

private:
    template <typename Engine>
    NewOrder new_order(const Engine& state) {
        NewOrder order{.id = OrderId{next_id_},
                       .instrument = instrument(),
                       .side = pick(0, 1) == 0 ? Side::Buy : Side::Sell,
                       .type = pick(0, 9) == 0 ? OrderType::Market : OrderType::Limit,
                       .time_in_force = TimeInForce::GoodTillCancel,
                       .price = price(),
                       .quantity = quantity()};
        if (order.type == OrderType::Market) {
            const int r = pick(0, 19);
            order.time_in_force = r == 0   ? TimeInForce::GoodTillCancel  // invalid
                                  : r < 15 ? TimeInForce::ImmediateOrCancel
                                           : TimeInForce::FillOrKill;
        } else {
            const int r = pick(0, 9);
            order.time_in_force = r < 7   ? TimeInForce::GoodTillCancel
                                  : r < 9 ? TimeInForce::ImmediateOrCancel
                                          : TimeInForce::FillOrKill;
        }
        const int id_roll = pick(0, 999);
        if (id_roll == 0) {
            order.id = OrderId::invalid();
        } else if (id_roll == 1 && !issued_.empty()) {
            order.id = random_issued();  // maybe a duplicate of a resting order
        } else {
            ++next_id_;
            issued_.push_back(order.id);
        }
        if (order.time_in_force == TimeInForce::FillOrKill && pick(0, 1) == 0) {
            // Boundary case: size the FOK to exactly the executable liquidity
            // (or one lot more), which random sizes rarely hit.
            const Quantity available = executable_quantity(state, order);
            if (available.is_positive()) {
                order.quantity = available + Quantity::from_raw(pick(0, 1) * kLot);
            }
        }
        return order;
    }

    template <typename Engine>
    static Quantity executable_quantity(const Engine& state, const NewOrder& order) {
        std::array<BookLevel, 64> levels{};
        const std::size_t count = state.depth(order.instrument, opposite(order.side), levels);
        Quantity total = Quantity::zero();
        for (std::size_t i = 0; i < count; ++i) {
            const bool crosses = order.type == OrderType::Market ||
                                 (order.side == Side::Buy ? levels[i].price <= order.price
                                                          : levels[i].price >= order.price);
            if (!crosses) {
                break;
            }
            total += levels[i].quantity;
        }
        return total;
    }

    OrderId random_issued() {
        return issued_[static_cast<std::size_t>(pick(0, static_cast<int>(issued_.size()) - 1))];
    }

    Price price() {
        std::int64_t raw = (kMidTicks + pick(-15, 15)) * kTick;
        if (pick(0, 199) == 0) {
            raw += kTick / 2;  // off-tick: must be rejected
        }
        if (pick(0, 499) == 0) {
            raw = 0;
        }
        return Price::from_raw(raw);
    }

    Quantity quantity() {
        if (pick(0, 299) == 0) {
            return Quantity::zero();  // invalid
        }
        // Mostly small orders, occasionally large ones that sweep levels.
        const int lots = pick(0, 9) == 0 ? pick(1, 20'000) : pick(1, 3'000);
        return Quantity::from_raw(lots * kLot);
    }

    InstrumentId instrument() {
        if (pick(0, 999) == 0) {
            return InstrumentId{7};  // unknown
        }
        return InstrumentId{static_cast<std::uint32_t>(pick(0, 1))};
    }

    Rng rng_;
    std::vector<OrderId> issued_;  // every id ever submitted (live or not)
    std::uint64_t next_id_{1};
};

}  // namespace hte::test
