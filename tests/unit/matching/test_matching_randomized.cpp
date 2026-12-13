// Randomized differential test: the reference engine and the naive oracle
// must emit identical report streams for the same random request stream.
// Also checks structural invariants and per-order quantity conservation.
//
// Total: kSeeds * kOpsPerSeed = 10^6 operations (fixed seeds, reproducible).

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "hte/matching/reference_matching_engine.hpp"

#include "matching_test_utils.hpp"
#include "naive_matcher.hpp"

namespace hte {
namespace {

constexpr int kOpsPerSeed = 200'000;
constexpr std::uint64_t kSeeds[] = {1, 2, 3, 42, 20261212};
constexpr int kFullCheckOps = 20'000;  // check invariants after every op until here
constexpr int kCheckInterval = 64;     // ... then every kCheckInterval ops

constexpr std::int64_t kTick = 10'000'000;  // 0.01 at 1e-9 scale
constexpr std::int64_t kLot = 1'000'000;    // 0.001
constexpr std::int64_t kMidTicks = 10'000;  // 100.00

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

class RandomOrderFlow {
public:
    explicit RandomOrderFlow(std::uint64_t seed) : rng_{seed} {}

    int pick(int lo, int hi) { return std::uniform_int_distribution<int>{lo, hi}(rng_); }

    Price price() {
        std::int64_t ticks = kMidTicks + pick(-15, 15);
        std::int64_t raw = ticks * kTick;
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

    Side side() { return pick(0, 1) == 0 ? Side::Buy : Side::Sell; }

    TimeInForce limit_tif() {
        const int r = pick(0, 9);
        return r < 7 ? TimeInForce::GoodTillCancel
                     : (r < 9 ? TimeInForce::ImmediateOrCancel : TimeInForce::FillOrKill);
    }

private:
    std::mt19937_64 rng_;
};

void expect_same_state(const ReferenceMatchingEngine& engine, const test::NaiveMatcher& naive,
                       const LeavesLedger& ledger) {
    const auto violation = engine.find_invariant_violation();
    ASSERT_FALSE(violation.has_value()) << *violation;
    ASSERT_EQ(engine.resting_order_count(), naive.resting_order_count());
    ASSERT_EQ(engine.resting_order_count(), ledger.leaves().size());
    for (const auto& [id, leaves] : ledger.leaves()) {
        const auto info = engine.find_order(id);
        ASSERT_TRUE(info.has_value()) << "order " << id.value() << " missing";
        ASSERT_EQ(info->remaining, leaves) << "order " << id.value();
    }
    for (const InstrumentId inst : {InstrumentId{0}, InstrumentId{1}}) {
        ASSERT_EQ(engine.best_bid(inst), naive.best(inst, Side::Buy));
        ASSERT_EQ(engine.best_ask(inst), naive.best(inst, Side::Sell));
    }
}

/// Quantity on the opposite side that `order` could execute against.
Quantity executable_quantity(const ReferenceMatchingEngine& engine, const NewOrder& order) {
    std::array<BookLevel, 64> levels{};
    const Side opposite = order.side == Side::Buy ? Side::Sell : Side::Buy;
    const std::size_t count = engine.depth(order.instrument, opposite, levels);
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

class MatchingRandomized : public ::testing::TestWithParam<std::uint64_t> {};

TEST_P(MatchingRandomized, MatchesNaiveOracle) {
    const std::uint64_t seed = GetParam();
    RandomOrderFlow flow{seed};
    ReferenceMatchingEngine engine;
    test::NaiveMatcher naive;
    for (std::uint32_t i = 0; i < 2; ++i) {
        ASSERT_TRUE(engine.add_instrument(test::make_instrument(i)));
        naive.add_instrument(test::make_instrument(i));
    }

    LeavesLedger ledger;
    std::vector<OrderId> issued;  // every id ever submitted (live or not)
    std::uint64_t next_id = 1;
    std::vector<MatchEvent> engine_out;
    std::vector<MatchEvent> naive_out;
    std::uint64_t trades = 0;

    for (int op = 0; op < kOpsPerSeed; ++op) {
        engine_out.clear();
        naive_out.clear();

        // Bias toward cancels when the book is large, to keep it bounded.
        const int cancel_weight = engine.resting_order_count() > 400 ? 45 : 20;
        const int roll = flow.pick(0, 99);

        if (roll < 100 - cancel_weight - 15 || issued.empty()) {
            NewOrder order{.id = OrderId{next_id},
                           .instrument = flow.instrument(),
                           .side = flow.side(),
                           .type = flow.pick(0, 9) == 0 ? OrderType::Market : OrderType::Limit,
                           .time_in_force = TimeInForce::GoodTillCancel,
                           .price = flow.price(),
                           .quantity = flow.quantity()};
            if (order.type == OrderType::Market) {
                const int r = flow.pick(0, 19);
                order.time_in_force = r == 0   ? TimeInForce::GoodTillCancel  // invalid
                                      : r < 15 ? TimeInForce::ImmediateOrCancel
                                               : TimeInForce::FillOrKill;
            } else {
                order.time_in_force = flow.limit_tif();
            }
            const int id_roll = flow.pick(0, 999);
            if (id_roll == 0) {
                order.id = OrderId::invalid();
            } else if (id_roll == 1 && !issued.empty()) {
                order.id = issued[static_cast<std::size_t>(
                    flow.pick(0, static_cast<int>(issued.size()) - 1))];  // maybe a duplicate
            } else {
                ++next_id;
                issued.push_back(order.id);
            }
            if (order.time_in_force == TimeInForce::FillOrKill && flow.pick(0, 1) == 0) {
                // Boundary case: size the FOK to exactly the executable
                // liquidity (or one lot more), which random sizes rarely hit.
                const Quantity available = executable_quantity(engine, order);
                if (available.is_positive()) {
                    order.quantity = available + Quantity::from_raw(flow.pick(0, 1) * kLot);
                }
            }
            if (!engine.find_order(order.id)) {
                ledger.on_request(order.id, order.quantity);
            }
            engine.submit(order, engine_out);
            naive.submit(order, naive_out);
        } else if (roll < 100 - 15) {
            const OrderId id = flow.pick(0, 19) == 0
                                   ? OrderId{next_id + 1000}  // never issued
                                   : issued[static_cast<std::size_t>(
                                         flow.pick(0, static_cast<int>(issued.size()) - 1))];
            engine.cancel(id, engine_out);
            naive.cancel(id, naive_out);
        } else {
            const OrderId id =
                issued[static_cast<std::size_t>(flow.pick(0, static_cast<int>(issued.size()) - 1))];
            ReplaceOrder request{.id = id, .price = flow.price(), .quantity = flow.quantity()};
            if (const auto info = engine.find_order(id); info && flow.pick(0, 1) == 0) {
                // Same price with a reduced, equal or increased quantity:
                // exercises both sides of the keep-priority boundary.
                request.price = info->price;
                const std::int64_t lots = info->remaining.raw() / kLot;
                const std::int64_t new_lots = std::array<std::int64_t, 3>{
                    std::max<std::int64_t>(1, lots / 2), lots,
                    lots + 1}[static_cast<std::size_t>(flow.pick(0, 2))];
                request.quantity = Quantity::from_raw(new_lots * kLot);
            }
            engine.replace(request, engine_out);
            naive.replace(request, naive_out);
        }

        ASSERT_EQ(engine_out, naive_out) << "seed=" << seed << " op=" << op;
        for (const MatchEvent& event : engine_out) {
            const std::string error = ledger.apply(event);
            ASSERT_TRUE(error.empty()) << error << " seed=" << seed << " op=" << op;
            trades += std::holds_alternative<TradeExecuted>(event) ? 1U : 0U;
        }
        if (op < kFullCheckOps || op % kCheckInterval == 0) {
            ASSERT_NO_FATAL_FAILURE(expect_same_state(engine, naive, ledger))
                << "seed=" << seed << " op=" << op;
        }
    }
    ASSERT_NO_FATAL_FAILURE(expect_same_state(engine, naive, ledger));
    // Guard against a generator that silently stops exercising matching.
    EXPECT_GT(trades, static_cast<std::uint64_t>(kOpsPerSeed / 10));
}

INSTANTIATE_TEST_SUITE_P(Seeds, MatchingRandomized, ::testing::ValuesIn(kSeeds));

}  // namespace
}  // namespace hte
