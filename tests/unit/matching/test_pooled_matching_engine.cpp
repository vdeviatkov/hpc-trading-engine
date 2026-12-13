// Tests specific to PooledMatchingEngine: the open-addressing order index
// and fixed-capacity behaviour. Shared semantics are covered by the typed
// lifecycle tests and the differential test.

#include <gtest/gtest.h>

#include <cstdint>
#include <map>
#include <vector>

#include "hte/core/random.hpp"
#include "hte/matching/order_index.hpp"
#include "hte/matching/pooled_matching_engine.hpp"

#include "matching_test_utils.hpp"

namespace hte {
namespace {

using test::P;
using test::Q;

// -- OrderIndex ---------------------------------------------------------------

TEST(OrderIndex, InsertFindErase) {
    OrderIndex index{8};
    EXPECT_EQ(index.table_size(), 16U);
    EXPECT_EQ(index.find(OrderId{1}), OrderIndex::kNotFound);
    index.insert(OrderId{1}, 10);
    index.insert(OrderId{2}, 20);
    EXPECT_EQ(index.find(OrderId{1}), 10U);
    EXPECT_EQ(index.find(OrderId{2}), 20U);
    EXPECT_EQ(index.size(), 2U);
    EXPECT_TRUE(index.erase(OrderId{1}));
    EXPECT_FALSE(index.erase(OrderId{1}));
    EXPECT_EQ(index.find(OrderId{1}), OrderIndex::kNotFound);
    EXPECT_EQ(index.find(OrderId{2}), 20U);
    EXPECT_EQ(index.size(), 1U);
}

TEST(OrderIndex, RandomizedAgainstStdMapAtFullLoad) {
    // Small table at maximum load maximizes probe-run collisions and
    // exercises backward-shift deletion across wrap-around.
    constexpr std::uint32_t kCapacity = 64;
    OrderIndex index{kCapacity};
    std::map<std::uint64_t, std::uint32_t> model;
    Rng rng{2024};
    for (int i = 0; i < 200'000; ++i) {
        const auto key = static_cast<std::uint64_t>(uniform_int(rng, 1, 200));
        const bool present = model.contains(key);
        if (!present && model.size() < kCapacity && uniform_int(rng, 0, 1) == 0) {
            const auto value = static_cast<std::uint32_t>(i);
            index.insert(OrderId{key}, value);
            model[key] = value;
        } else if (present) {
            ASSERT_TRUE(index.erase(OrderId{key}));
            model.erase(key);
        } else {
            ASSERT_FALSE(index.erase(OrderId{key}));
        }
        ASSERT_EQ(index.size(), model.size());
        if (i % 97 == 0) {
            for (std::uint64_t k = 1; k <= 200; ++k) {
                const auto it = model.find(k);
                ASSERT_EQ(index.find(OrderId{k}),
                          it == model.end() ? OrderIndex::kNotFound : it->second)
                    << "key " << k << " at step " << i;
            }
        }
    }
}

// -- Capacity -----------------------------------------------------------------

class PooledCapacityTest : public ::testing::Test {
protected:
    void SetUp() override { ASSERT_TRUE(engine_.add_instrument(test::make_instrument(0))); }

    void TearDown() override {
        const auto violation = engine_.find_invariant_violation();
        EXPECT_FALSE(violation.has_value()) << *violation;
    }

    std::vector<MatchEvent> limit(std::uint64_t id, Side side, std::string_view price,
                                  std::string_view qty,
                                  TimeInForce tif = TimeInForce::GoodTillCancel) {
        std::vector<MatchEvent> out;
        engine_.submit(NewOrder{.id = OrderId{id},
                                .instrument = InstrumentId{0},
                                .side = side,
                                .type = OrderType::Limit,
                                .time_in_force = tif,
                                .price = P(price),
                                .quantity = Q(qty)},
                       out);
        return out;
    }

    PooledMatchingEngine engine_{{.max_orders = 3, .max_levels_per_side = 2}};
};

using Events = std::vector<MatchEvent>;

MatchEvent capacity_reject(std::uint64_t id) {
    return OrderRejected{.order = OrderId{id}, .reason = RejectReason::CapacityExceeded};
}

TEST_F(PooledCapacityTest, RejectsWhenOrderPoolFull) {
    limit(1, Side::Buy, "99.00", "1");
    limit(2, Side::Buy, "99.00", "1");
    limit(3, Side::Buy, "98.00", "1");
    EXPECT_EQ(limit(4, Side::Buy, "99.00", "1"), (Events{capacity_reject(4)}));
    EXPECT_EQ(engine_.resting_order_count(), 3U);
}

TEST_F(PooledCapacityTest, IocDoesNotNeedCapacity) {
    limit(1, Side::Buy, "99.00", "1");
    limit(2, Side::Buy, "99.00", "1");
    limit(3, Side::Buy, "98.00", "1");
    const Events out = limit(4, Side::Sell, "99.00", "1", TimeInForce::ImmediateOrCancel);
    ASSERT_EQ(out.size(), 2U);
    EXPECT_TRUE(std::holds_alternative<TradeExecuted>(out[1]));
}

TEST_F(PooledCapacityTest, RejectsNewLevelWhenSideFull) {
    limit(1, Side::Buy, "99.00", "1");
    limit(2, Side::Buy, "98.00", "1");
    EXPECT_EQ(limit(3, Side::Buy, "97.00", "1"), (Events{capacity_reject(3)}));
    // Joining an existing level is fine.
    EXPECT_EQ(limit(4, Side::Buy, "98.00", "1"), (Events{OrderAccepted{.order = OrderId{4}}}));
    // Three orders now rest, so the order pool is full for either side.
    EXPECT_EQ(limit(5, Side::Sell, "101.00", "1"), (Events{capacity_reject(5)}));
}

TEST_F(PooledCapacityTest, CapacityFreedByCancelIsReusable) {
    limit(1, Side::Buy, "99.00", "1");
    limit(2, Side::Buy, "98.00", "1");
    std::vector<MatchEvent> out;
    engine_.cancel(OrderId{2}, out);
    EXPECT_EQ(limit(3, Side::Buy, "97.00", "1"), (Events{OrderAccepted{.order = OrderId{3}}}));
}

TEST_F(PooledCapacityTest, ReplaceIntoNewLevelOnFullSide) {
    limit(1, Side::Buy, "99.00", "1");
    limit(2, Side::Buy, "99.00", "1");
    limit(3, Side::Buy, "98.00", "1");
    std::vector<MatchEvent> out;
    // Order 1's level keeps order 2, so moving it to 97.00 needs a third level.
    engine_.replace(ReplaceOrder{.id = OrderId{1}, .price = P("97.00"), .quantity = Q("1")}, out);
    EXPECT_EQ(
        out,
        (Events{ReplaceRejected{.order = OrderId{1}, .reason = RejectReason::CapacityExceeded}}));
    out.clear();
    // Order 3 is alone at 98.00, so moving it frees its level: allowed.
    engine_.replace(ReplaceOrder{.id = OrderId{3}, .price = P("97.00"), .quantity = Q("1")}, out);
    EXPECT_EQ(out, (Events{OrderReplaced{.order = OrderId{3},
                                         .price = P("97.00"),
                                         .quantity = Q("1"),
                                         .priority_retained = false}}));
}

}  // namespace
}  // namespace hte
