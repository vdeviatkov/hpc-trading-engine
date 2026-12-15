#include <gtest/gtest.h>

#include "hte/strategy/policy.hpp"

namespace hte::strategy {
namespace {
using namespace std::chrono_literals;
constexpr auto tick = *Price::from_units(1);
constexpr auto clip = *Quantity::from_units(2);
constexpr auto lot = *Quantity::from_units(1);

backtest::View view(int second, int bid = 100, Quantity held = {}) {
    const Timestamp now{std::chrono::seconds{second}};
    const QuoteEvent quote{{InstrumentId{0}, now, now, 0},
                           *Price::from_units(bid),
                           clip,
                           *Price::from_units(bid + 1),
                           clip};
    backtest::View result{now, quote, {}, {}};
    result.position.quantity = held;
    return result;
}

void warm(Policy& policy, bool pair = false) {
    for (int i = 0; i < 8; ++i) {
        auto v = view(i);
        v.warming_up = true;
        if (pair) {
            v.reference = view(i, 50).quote;
        }
        EXPECT_FALSE(policy(v));
    }
}

TEST(Strategy, DirectionalEntriesAndExitsUseExactTouches) {
    for (auto family :
         {Family::Crossover, Family::Momentum, Family::Breakout, Family::MeanReversion}) {
        Policy policy{family, Setting::First, tick, clip};
        warm(policy);
        EXPECT_FALSE(policy(view(8)));
        const bool revert = family == Family::MeanReversion;
        auto entry = policy(view(9, revert ? 90 : 110));
        ASSERT_TRUE(entry);
        EXPECT_EQ(entry->side, Side::Buy);
        EXPECT_EQ(entry->quantity, clip);
        EXPECT_EQ(entry->price, *Price::from_units(revert ? 92 : 112));
        auto exit = policy(view(10, revert ? 110 : 80, lot));
        ASSERT_TRUE(exit);
        EXPECT_EQ(exit->side, Side::Sell);
        EXPECT_EQ(exit->quantity, lot);
        EXPECT_EQ(exit->price, *Price::from_units(revert ? 109 : 79));
    }
}

TEST(Strategy, CrossoverUsesFastAverageAndBandsUseOnlyPriorPrices) {
    Policy cross{Family::Crossover, Setting::First, tick, clip};
    Policy momentum{Family::Momentum, Setting::First, tick, clip};
    Policy breakout{Family::Breakout, Setting::First, tick, clip};
    for (int i = 0; i < 8; ++i) {
        const auto v = view(i, i == 7 ? 120 : 100);
        EXPECT_FALSE(cross(v));
        EXPECT_FALSE(momentum(v));
        EXPECT_FALSE(breakout(v));
    }
    EXPECT_TRUE(cross(view(8, 99)));
    EXPECT_FALSE(momentum(view(8, 99)));
    EXPECT_FALSE(breakout(view(8, 110)));
    EXPECT_TRUE(breakout(view(9, 130)));
}

TEST(Strategy, ResetAndStaleWindowsRequireNewHistory) {
    for (bool reset : {false, true}) {
        Policy policy{Family::Momentum, Setting::First, tick, clip};
        warm(policy);
        auto v = view(reset ? 8 : 11, 120);
        v.discontinuity = reset;
        EXPECT_FALSE(policy(v));
        EXPECT_EQ(policy.activity().ready, 0U);
    }
}

TEST(Strategy, RelativeValueRespondsToPeerAndForgetsMissingReference) {
    Policy poor{Family::Pairs, Setting::First, tick, clip};
    warm(poor, true);
    auto v = view(8);
    v.reference = view(8, 60).quote;
    ASSERT_TRUE(poor(v));
    auto next = view(9, 100, clip);
    next.reference = view(9, 45).quote;
    auto sell = poor(next);
    ASSERT_TRUE(sell);
    EXPECT_EQ(sell->side, Side::Sell);
    EXPECT_FALSE(poor(view(10)));
    v.now = Timestamp{11s};
    EXPECT_FALSE(poor(v));
    EXPECT_EQ(poor.activity().ready, 2U);
}

TEST(Strategy, ImbalanceThresholdsAndCooldown) {
    Policy sensitive{Family::Imbalance, Setting::First, tick, clip};
    Policy strict{Family::Imbalance, Setting::Second, tick, clip};
    auto v = view(1);
    v.quote.bid_quantity = *Quantity::from_units(3);
    EXPECT_TRUE(sensitive(v));
    EXPECT_FALSE(strict(v));
    v.position.quantity = lot;
    std::swap(v.quote.bid_quantity, v.quote.ask_quantity);
    v.now += 499ms;
    EXPECT_FALSE(sensitive(v));
    v.now += 1ms;
    auto sell = sensitive(v);
    ASSERT_TRUE(sell);
    EXPECT_EQ(sell->side, Side::Sell);
    EXPECT_EQ(sell->quantity, lot);
}

TEST(Strategy, QuotesReflectOnlySettledInventoryAndStayPassive) {
    Policy maker{Family::MarketMaking, Setting::First, tick, clip};
    warm(maker);
    const auto seed = maker(view(8));
    ASSERT_TRUE(seed);
    EXPECT_EQ(seed->price, *Price::from_units(102));
    // No fill means no inventory to offer.
    const auto bid = maker(view(9));
    ASSERT_TRUE(bid);
    EXPECT_EQ(bid->side, Side::Buy);
    EXPECT_EQ(bid->price, *Price::from_units(99));
    const auto offer = maker(view(10, 100, clip));
    ASSERT_TRUE(offer);
    EXPECT_EQ(offer->side, Side::Sell);
    EXPECT_EQ(offer->price, *Price::from_units(101));
    const auto skewed = maker(view(11, 100, clip));
    ASSERT_TRUE(skewed);
    EXPECT_EQ(skewed->price, *Price::from_units(98));
    const auto small = maker(view(12, 100, lot));
    ASSERT_TRUE(small);
    EXPECT_EQ(small->quantity, lot);
    EXPECT_EQ(small->price, *Price::from_units(102));
    EXPECT_EQ(maker.activity().passive_bids, 2U);
    EXPECT_EQ(maker.activity().passive_asks, 2U);
}

TEST(Strategy, PriceOverflowInvalidatesPolicy) {
    Policy policy{Family::Imbalance, Setting::First, tick, clip};
    auto v = view(0);
    v.quote.ask_price = Price::from_raw(INT64_MAX);
    v.quote.ask_quantity = lot;
    EXPECT_FALSE(policy(v));
    EXPECT_TRUE(policy.overflow());
}
}  // namespace
}  // namespace hte::strategy
