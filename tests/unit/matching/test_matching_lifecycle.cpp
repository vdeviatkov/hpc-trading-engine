#include <gtest/gtest.h>

#include <array>
#include <vector>

#include "hte/matching/pooled_matching_engine.hpp"
#include "hte/matching/reference_matching_engine.hpp"

#include "matching_test_utils.hpp"

namespace hte {
namespace {

using test::P;
using test::Q;

constexpr InstrumentId kInst{0};
constexpr InstrumentId kInst2{1};

/// Every lifecycle test runs against every engine implementation.
template <typename Engine>
class MatchingEngineTest : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_TRUE(engine_.add_instrument(test::make_instrument(0)));
        ASSERT_TRUE(engine_.add_instrument(test::make_instrument(1)));
    }

    void TearDown() override {
        const auto violation = engine_.find_invariant_violation();
        EXPECT_FALSE(violation.has_value()) << *violation;
    }

    std::vector<MatchEvent> submit(NewOrder order) {
        std::vector<MatchEvent> out;
        engine_.submit(order, out);
        return out;
    }

    std::vector<MatchEvent> limit(std::uint64_t id, Side side, std::string_view price,
                                  std::string_view qty,
                                  TimeInForce tif = TimeInForce::GoodTillCancel,
                                  InstrumentId instrument = kInst) {
        return submit(NewOrder{.id = OrderId{id},
                               .instrument = instrument,
                               .side = side,
                               .type = OrderType::Limit,
                               .time_in_force = tif,
                               .price = P(price),
                               .quantity = Q(qty)});
    }

    std::vector<MatchEvent> market(std::uint64_t id, Side side, std::string_view qty,
                                   TimeInForce tif = TimeInForce::ImmediateOrCancel) {
        return submit(NewOrder{.id = OrderId{id},
                               .instrument = kInst,
                               .side = side,
                               .type = OrderType::Market,
                               .time_in_force = tif,
                               .price = Price::zero(),
                               .quantity = Q(qty)});
    }

    std::vector<MatchEvent> cancel(std::uint64_t id) {
        std::vector<MatchEvent> out;
        engine_.cancel(OrderId{id}, out);
        return out;
    }

    std::vector<MatchEvent> replace(std::uint64_t id, std::string_view price,
                                    std::string_view qty) {
        std::vector<MatchEvent> out;
        engine_.replace(ReplaceOrder{.id = OrderId{id}, .price = P(price), .quantity = Q(qty)},
                        out);
        return out;
    }

    Engine engine_;
};

using Engines = ::testing::Types<ReferenceMatchingEngine, PooledMatchingEngine>;
TYPED_TEST_SUITE(MatchingEngineTest, Engines);

MatchEvent accepted(std::uint64_t id) {
    return OrderAccepted{.order = OrderId{id}};
}

MatchEvent rejected(std::uint64_t id, RejectReason reason) {
    return OrderRejected{.order = OrderId{id}, .reason = reason};
}

MatchEvent expired(std::uint64_t id, std::string_view qty) {
    return OrderCanceled{
        .order = OrderId{id}, .canceled_quantity = Q(qty), .reason = CancelReason::Expired};
}

MatchEvent trade(std::uint64_t trade_id, std::uint64_t aggressor, std::uint64_t resting, Side side,
                 std::string_view price, std::string_view qty, std::string_view aggressor_left,
                 std::string_view resting_left, InstrumentId instrument = kInst) {
    return TradeExecuted{.trade_id = trade_id,
                         .instrument = instrument,
                         .aggressor = OrderId{aggressor},
                         .resting = OrderId{resting},
                         .aggressor_side = side,
                         .price = P(price),
                         .quantity = Q(qty),
                         .aggressor_remaining = Q(aggressor_left),
                         .resting_remaining = Q(resting_left)};
}

using Events = std::vector<MatchEvent>;

// -- Validation ---------------------------------------------------------------

TYPED_TEST(MatchingEngineTest, RejectsInvalidRequests) {
    EXPECT_EQ(
        this->submit(NewOrder{
            .id = OrderId::invalid(), .instrument = kInst, .price = P("1"), .quantity = Q("1")}),
        (Events{rejected(OrderId::kInvalidValue, RejectReason::InvalidOrderId)}));
    EXPECT_EQ(
        this->limit(1, Side::Buy, "100.00", "1", TimeInForce::GoodTillCancel, InstrumentId{9}),
        (Events{rejected(1, RejectReason::UnknownInstrument)}));
    EXPECT_EQ(this->limit(2, Side::Buy, "100.005", "1"),
              (Events{rejected(2, RejectReason::InvalidPrice)}));
    EXPECT_EQ(this->limit(3, Side::Buy, "0", "1"),
              (Events{rejected(3, RejectReason::InvalidPrice)}));
    EXPECT_EQ(this->limit(4, Side::Buy, "-1.00", "1"),
              (Events{rejected(4, RejectReason::InvalidPrice)}));
    EXPECT_EQ(this->limit(5, Side::Buy, "100.00", "0"),
              (Events{rejected(5, RejectReason::InvalidQuantity)}));
    EXPECT_EQ(this->limit(6, Side::Buy, "100.00", "0.0005"),
              (Events{rejected(6, RejectReason::InvalidQuantity)}));
    EXPECT_EQ(this->limit(7, Side::Buy, "100.00", "-1"),
              (Events{rejected(7, RejectReason::InvalidQuantity)}));
    EXPECT_EQ(this->market(8, Side::Buy, "1", TimeInForce::GoodTillCancel),
              (Events{rejected(8, RejectReason::InvalidTimeInForce)}));
    EXPECT_EQ(this->engine_.resting_order_count(), 0U);
}

TYPED_TEST(MatchingEngineTest, RejectsDuplicateRestingOrderId) {
    this->limit(1, Side::Buy, "100.00", "1");
    EXPECT_EQ(this->limit(1, Side::Sell, "101.00", "1"),
              (Events{rejected(1, RejectReason::DuplicateOrderId)}));
    EXPECT_EQ(this->engine_.resting_order_count(), 1U);
}

TYPED_TEST(MatchingEngineTest, RejectsDuplicateInstrument) {
    EXPECT_EQ(this->engine_.add_instrument(test::make_instrument(0)).error(),
              EngineError::DuplicateInstrument);
}

// -- Resting and basic matching -----------------------------------------------

TYPED_TEST(MatchingEngineTest, GtcLimitRestsWhenNotMarketable) {
    EXPECT_EQ(this->limit(1, Side::Buy, "100.00", "2"), (Events{accepted(1)}));
    EXPECT_EQ(this->limit(2, Side::Sell, "100.01", "3"), (Events{accepted(2)}));
    EXPECT_EQ(this->engine_.best_bid(kInst), (BookLevel{P("100.00"), Q("2")}));
    EXPECT_EQ(this->engine_.best_ask(kInst), (BookLevel{P("100.01"), Q("3")}));
    const auto info = this->engine_.find_order(OrderId{1});
    ASSERT_TRUE(info.has_value());
    EXPECT_EQ(info->side, Side::Buy);
    EXPECT_EQ(info->price, P("100.00"));
    EXPECT_EQ(info->remaining, Q("2"));
}

TYPED_TEST(MatchingEngineTest, FullFillAtRestingPrice) {
    this->limit(1, Side::Sell, "100.00", "1");
    // Aggressive buy at a better (higher) limit trades at the resting price.
    EXPECT_EQ(this->limit(2, Side::Buy, "100.05", "1"),
              (Events{accepted(2), trade(1, 2, 1, Side::Buy, "100.00", "1", "0", "0")}));
    EXPECT_EQ(this->engine_.resting_order_count(), 0U);
    EXPECT_FALSE(this->engine_.best_ask(kInst).has_value());
    EXPECT_FALSE(this->engine_.find_order(OrderId{1}).has_value());
}

TYPED_TEST(MatchingEngineTest, PartialFillAggressorRestsRemainder) {
    this->limit(1, Side::Sell, "100.00", "1");
    EXPECT_EQ(this->limit(2, Side::Buy, "100.00", "3"),
              (Events{accepted(2), trade(1, 2, 1, Side::Buy, "100.00", "1", "2", "0")}));
    EXPECT_EQ(this->engine_.best_bid(kInst), (BookLevel{P("100.00"), Q("2")}));
    EXPECT_FALSE(this->engine_.best_ask(kInst).has_value());
}

TYPED_TEST(MatchingEngineTest, PartialFillRestingKeepsRemainderAndPriority) {
    this->limit(1, Side::Sell, "100.00", "5");
    this->limit(2, Side::Sell, "100.00", "5");
    EXPECT_EQ(this->limit(3, Side::Buy, "100.00", "2"),
              (Events{accepted(3), trade(1, 3, 1, Side::Buy, "100.00", "2", "0", "3")}));
    // Order 1 is still first in the queue.
    EXPECT_EQ(this->limit(4, Side::Buy, "100.00", "4"),
              (Events{accepted(4), trade(2, 4, 1, Side::Buy, "100.00", "3", "1", "0"),
                      trade(3, 4, 2, Side::Buy, "100.00", "1", "0", "4")}));
}

TYPED_TEST(MatchingEngineTest, PricePriorityBeatsTimePriority) {
    this->limit(1, Side::Buy, "99.00", "1");
    this->limit(2, Side::Buy, "99.50", "1");  // later but better
    EXPECT_EQ(this->limit(3, Side::Sell, "99.00", "1"),
              (Events{accepted(3), trade(1, 3, 2, Side::Sell, "99.50", "1", "0", "0")}));
}

TYPED_TEST(MatchingEngineTest, TimePriorityWithinLevel) {
    this->limit(1, Side::Buy, "99.00", "1");
    this->limit(2, Side::Buy, "99.00", "1");
    this->limit(3, Side::Buy, "99.00", "1");
    EXPECT_EQ(this->limit(4, Side::Sell, "99.00", "2"),
              (Events{accepted(4), trade(1, 4, 1, Side::Sell, "99.00", "1", "1", "0"),
                      trade(2, 4, 2, Side::Sell, "99.00", "1", "0", "0")}));
    EXPECT_EQ(this->engine_.find_order(OrderId{3})->remaining, Q("1"));
}

TYPED_TEST(MatchingEngineTest, SweepsLevelsUpToLimit) {
    this->limit(1, Side::Sell, "100.00", "1");
    this->limit(2, Side::Sell, "100.01", "1");
    this->limit(3, Side::Sell, "100.03", "1");
    EXPECT_EQ(this->limit(4, Side::Buy, "100.02", "5"),
              (Events{accepted(4), trade(1, 4, 1, Side::Buy, "100.00", "1", "4", "0"),
                      trade(2, 4, 2, Side::Buy, "100.01", "1", "3", "0")}));
    EXPECT_EQ(this->engine_.best_bid(kInst), (BookLevel{P("100.02"), Q("3")}));
    EXPECT_EQ(this->engine_.best_ask(kInst), (BookLevel{P("100.03"), Q("1")}));
}

// -- IOC / FOK / market -------------------------------------------------------

TYPED_TEST(MatchingEngineTest, IocPartialFillExpiresRemainder) {
    this->limit(1, Side::Sell, "100.00", "1");
    EXPECT_EQ(
        this->limit(2, Side::Buy, "100.00", "3", TimeInForce::ImmediateOrCancel),
        (Events{accepted(2), trade(1, 2, 1, Side::Buy, "100.00", "1", "2", "0"), expired(2, "2")}));
    EXPECT_EQ(this->engine_.resting_order_count(), 0U);
}

TYPED_TEST(MatchingEngineTest, IocWithoutLiquidityExpires) {
    this->limit(1, Side::Sell, "101.00", "1");
    EXPECT_EQ(this->limit(2, Side::Buy, "100.00", "1", TimeInForce::ImmediateOrCancel),
              (Events{accepted(2), expired(2, "1")}));
    EXPECT_EQ(this->engine_.resting_order_count(), 1U);
}

TYPED_TEST(MatchingEngineTest, FokInsufficientLiquidityLeavesBookUntouched) {
    this->limit(1, Side::Sell, "100.00", "1");
    this->limit(2, Side::Sell, "100.01", "1");
    EXPECT_EQ(this->limit(3, Side::Buy, "100.01", "3", TimeInForce::FillOrKill),
              (Events{accepted(3), expired(3, "3")}));
    EXPECT_EQ(this->engine_.resting_order_count(), 2U);
    EXPECT_EQ(this->engine_.best_ask(kInst), (BookLevel{P("100.00"), Q("1")}));
}

TYPED_TEST(MatchingEngineTest, FokIgnoresLiquidityBeyondLimit) {
    this->limit(1, Side::Sell, "100.00", "1");
    this->limit(2, Side::Sell, "100.05", "10");
    EXPECT_EQ(this->limit(3, Side::Buy, "100.01", "2", TimeInForce::FillOrKill),
              (Events{accepted(3), expired(3, "2")}));
}

TYPED_TEST(MatchingEngineTest, FokFillsExactlyAcrossLevels) {
    this->limit(1, Side::Sell, "100.00", "1");
    this->limit(2, Side::Sell, "100.01", "2");
    EXPECT_EQ(this->limit(3, Side::Buy, "100.01", "3", TimeInForce::FillOrKill),
              (Events{accepted(3), trade(1, 3, 1, Side::Buy, "100.00", "1", "2", "0"),
                      trade(2, 3, 2, Side::Buy, "100.01", "2", "0", "0")}));
    EXPECT_EQ(this->engine_.resting_order_count(), 0U);
}

TYPED_TEST(MatchingEngineTest, MarketOrderSweepsAndExpiresRemainder) {
    this->limit(1, Side::Buy, "99.00", "1");
    this->limit(2, Side::Buy, "98.00", "1");
    EXPECT_EQ(this->market(3, Side::Sell, "3"),
              (Events{accepted(3), trade(1, 3, 1, Side::Sell, "99.00", "1", "2", "0"),
                      trade(2, 3, 2, Side::Sell, "98.00", "1", "1", "0"), expired(3, "1")}));
}

TYPED_TEST(MatchingEngineTest, MarketOrderOnEmptyBookExpires) {
    EXPECT_EQ(this->market(1, Side::Buy, "1"), (Events{accepted(1), expired(1, "1")}));
}

TYPED_TEST(MatchingEngineTest, MarketFok) {
    this->limit(1, Side::Sell, "100.00", "1");
    EXPECT_EQ(this->market(2, Side::Buy, "2", TimeInForce::FillOrKill),
              (Events{accepted(2), expired(2, "2")}));
    EXPECT_EQ(this->market(3, Side::Buy, "1", TimeInForce::FillOrKill),
              (Events{accepted(3), trade(1, 3, 1, Side::Buy, "100.00", "1", "0", "0")}));
}

// -- Cancel -------------------------------------------------------------------

TYPED_TEST(MatchingEngineTest, CancelRestingOrder) {
    this->limit(1, Side::Buy, "100.00", "2");
    EXPECT_EQ(this->cancel(1), (Events{OrderCanceled{.order = OrderId{1},
                                                     .canceled_quantity = Q("2"),
                                                     .reason = CancelReason::Requested}}));
    EXPECT_EQ(this->engine_.resting_order_count(), 0U);
    EXPECT_FALSE(this->engine_.best_bid(kInst).has_value());
}

TYPED_TEST(MatchingEngineTest, CancelReportsRemainingAfterPartialFill) {
    this->limit(1, Side::Buy, "100.00", "5");
    this->limit(2, Side::Sell, "100.00", "2");
    EXPECT_EQ(this->cancel(1), (Events{OrderCanceled{.order = OrderId{1},
                                                     .canceled_quantity = Q("3"),
                                                     .reason = CancelReason::Requested}}));
}

TYPED_TEST(MatchingEngineTest, CancelUnknownFilledOrAlreadyCanceled) {
    const Events unknown_1{
        CancelRejected{.order = OrderId{1}, .reason = RejectReason::UnknownOrder}};
    EXPECT_EQ(this->cancel(1), unknown_1);  // never existed
    this->limit(1, Side::Buy, "100.00", "1");
    this->cancel(1);
    EXPECT_EQ(this->cancel(1), unknown_1);  // already canceled
    this->limit(2, Side::Buy, "100.00", "1");
    this->limit(3, Side::Sell, "100.00", "1");
    EXPECT_EQ(this->cancel(2),
              (Events{CancelRejected{.order = OrderId{2},
                                     .reason = RejectReason::UnknownOrder}}));  // filled
}

TYPED_TEST(MatchingEngineTest, CancelMiddleOfQueuePreservesOthersOrder) {
    this->limit(1, Side::Buy, "100.00", "1");
    this->limit(2, Side::Buy, "100.00", "1");
    this->limit(3, Side::Buy, "100.00", "1");
    this->cancel(2);
    EXPECT_EQ(this->limit(4, Side::Sell, "100.00", "2"),
              (Events{accepted(4), trade(1, 4, 1, Side::Sell, "100.00", "1", "1", "0"),
                      trade(2, 4, 3, Side::Sell, "100.00", "1", "0", "0")}));
}

// -- Replace ------------------------------------------------------------------

TYPED_TEST(MatchingEngineTest, ReplaceReduceQuantityKeepsPriority) {
    this->limit(1, Side::Buy, "100.00", "5");
    this->limit(2, Side::Buy, "100.00", "5");
    EXPECT_EQ(this->replace(1, "100.00", "3"), (Events{OrderReplaced{.order = OrderId{1},
                                                                     .price = P("100.00"),
                                                                     .quantity = Q("3"),
                                                                     .priority_retained = true}}));
    EXPECT_EQ(this->limit(3, Side::Sell, "100.00", "1"),
              (Events{accepted(3), trade(1, 3, 1, Side::Sell, "100.00", "1", "0", "2")}));
}

TYPED_TEST(MatchingEngineTest, ReplaceIncreaseQuantityLosesPriority) {
    this->limit(1, Side::Buy, "100.00", "1");
    this->limit(2, Side::Buy, "100.00", "1");
    EXPECT_EQ(this->replace(1, "100.00", "2"), (Events{OrderReplaced{.order = OrderId{1},
                                                                     .price = P("100.00"),
                                                                     .quantity = Q("2"),
                                                                     .priority_retained = false}}));
    EXPECT_EQ(this->limit(3, Side::Sell, "100.00", "1"),
              (Events{accepted(3), trade(1, 3, 2, Side::Sell, "100.00", "1", "0", "0")}));
}

TYPED_TEST(MatchingEngineTest, ReplacePriceChangeLosesPriority) {
    this->limit(1, Side::Buy, "100.00", "1");
    this->limit(2, Side::Buy, "99.00", "1");
    this->replace(1, "99.00", "1");
    EXPECT_EQ(this->limit(3, Side::Sell, "99.00", "1"),
              (Events{accepted(3), trade(1, 3, 2, Side::Sell, "99.00", "1", "0", "0")}));
    EXPECT_EQ(this->engine_.find_order(OrderId{1})->price, P("99.00"));
}

TYPED_TEST(MatchingEngineTest, ReplaceToCrossingPriceExecutesAsAggressor) {
    this->limit(1, Side::Sell, "101.00", "1");
    this->limit(2, Side::Buy, "100.00", "3");
    EXPECT_EQ(this->replace(2, "101.00", "3"),
              (Events{OrderReplaced{.order = OrderId{2},
                                    .price = P("101.00"),
                                    .quantity = Q("3"),
                                    .priority_retained = false},
                      trade(1, 2, 1, Side::Buy, "101.00", "1", "2", "0")}));
    EXPECT_EQ(this->engine_.best_bid(kInst), (BookLevel{P("101.00"), Q("2")}));
}

TYPED_TEST(MatchingEngineTest, ReplaceRejections) {
    EXPECT_EQ(this->replace(1, "100.00", "1"),
              (Events{ReplaceRejected{.order = OrderId{1}, .reason = RejectReason::UnknownOrder}}));
    this->limit(1, Side::Buy, "100.00", "1");
    EXPECT_EQ(this->replace(1, "100.001", "1"),
              (Events{ReplaceRejected{.order = OrderId{1}, .reason = RejectReason::InvalidPrice}}));
    EXPECT_EQ(
        this->replace(1, "100.00", "0"),
        (Events{ReplaceRejected{.order = OrderId{1}, .reason = RejectReason::InvalidQuantity}}));
    EXPECT_EQ(this->engine_.find_order(OrderId{1})->remaining, Q("1"));  // unchanged
}

// -- Multi-instrument, ids, depth ---------------------------------------------

TYPED_TEST(MatchingEngineTest, InstrumentsAreIsolated) {
    this->limit(1, Side::Sell, "100.00", "1", TimeInForce::GoodTillCancel, kInst);
    EXPECT_EQ(this->limit(2, Side::Buy, "100.00", "1", TimeInForce::GoodTillCancel, kInst2),
              (Events{accepted(2)}));
    EXPECT_EQ(this->engine_.best_ask(kInst)->price, P("100.00"));
    EXPECT_EQ(this->engine_.best_bid(kInst2)->price, P("100.00"));
    EXPECT_FALSE(this->engine_.best_bid(kInst).has_value());
}

TYPED_TEST(MatchingEngineTest, TradeIdsAreSequentialAcrossInstruments) {
    this->limit(1, Side::Sell, "100.00", "1", TimeInForce::GoodTillCancel, kInst);
    this->limit(2, Side::Sell, "100.00", "1", TimeInForce::GoodTillCancel, kInst2);
    const auto a = this->limit(3, Side::Buy, "100.00", "1", TimeInForce::GoodTillCancel, kInst);
    const auto b = this->limit(4, Side::Buy, "100.00", "1", TimeInForce::GoodTillCancel, kInst2);
    EXPECT_EQ(std::get<TradeExecuted>(a[1]).trade_id, 1U);
    EXPECT_EQ(std::get<TradeExecuted>(b[1]).trade_id, 2U);
    EXPECT_EQ(std::get<TradeExecuted>(b[1]).instrument, kInst2);
}

TYPED_TEST(MatchingEngineTest, DepthAggregatesOrdersPerLevel) {
    this->limit(1, Side::Buy, "100.00", "1");
    this->limit(2, Side::Buy, "100.00", "2");
    this->limit(3, Side::Buy, "99.00", "4");
    std::array<BookLevel, 5> out{};
    ASSERT_EQ(this->engine_.depth(kInst, Side::Buy, out), 2U);
    EXPECT_EQ(out[0], (BookLevel{P("100.00"), Q("3")}));
    EXPECT_EQ(out[1], (BookLevel{P("99.00"), Q("4")}));
    EXPECT_EQ(this->engine_.depth(kInst, Side::Sell, out), 0U);
    EXPECT_EQ(this->engine_.depth(InstrumentId{42}, Side::Buy, out), 0U);
}

TYPED_TEST(MatchingEngineTest, CompletedOrderIdMayBeReused) {
    // Documented: only resting duplicates are rejected.
    this->limit(1, Side::Buy, "100.00", "1");
    this->cancel(1);
    EXPECT_EQ(this->limit(1, Side::Buy, "100.00", "1"), (Events{accepted(1)}));
}

}  // namespace
}  // namespace hte
