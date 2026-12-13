#include "fixtures.hpp"

namespace hte::oms::test {
namespace {
TEST_F(Oms, DefaultsAndUntrustedAccountsFailClosed) {
    manager.emplace(registry, clock, AdmissionLimits{}, funds, path);
    denied(buy(), Error::InvalidLimits);
    manager.emplace(registry, clock, limits, std::map<std::string, Amount>{{"USD", a(-1)}}, path);
    denied(buy(), Error::UntrustedAccount);
    manager.emplace(registry, clock, limits, funds, path);
    market();
    denied(buy(), Error::UntrustedAccount);
    manager->set_account_trusted(true);
    const auto id = open();
    manager->set_account_trusted(false);
    EXPECT_EQ(manager->replace(id, p(99), q(1)), std::unexpected(Error::UntrustedAccount));
    EXPECT_TRUE(manager->cancel(id));
}

TEST_F(Oms, OnlySupportedOrdersAndVenueIncrementsReachGateway) {
    start();
    denied(buy(1, InstrumentId{}), Error::UnknownInstrument);
    auto intent = buy();
    intent.type = OrderType::Market;
    denied(intent, Error::UnsupportedOrder);
    intent = buy();
    intent.time_in_force = TimeInForce::ImmediateOrCancel;
    denied(intent, Error::UnsupportedOrder);
    intent = buy();
    intent.side = static_cast<Side>(42);
    denied(intent, Error::UnsupportedOrder);
    denied(buy(0), Error::InvalidQuantity);
    intent = buy();
    intent.quantity = Quantity::from_raw(500000000);
    denied(intent, Error::InvalidQuantity);
    intent.quantity = Quantity::from_raw(1000000001);
    denied(intent, Error::InvalidQuantity);
    intent = buy(1);
    intent.price = Price::from_raw(100000000001);
    denied(intent, Error::InvalidPrice);
    intent.price = p(0);
    denied(intent, Error::InvalidPrice);
    intent.price = p(94);
    denied(intent, Error::BelowMinimum);
    intent.price = p(95);
    EXPECT_TRUE(manager->submit(intent));
}

TEST_F(Oms, OrderLimitsAndBothExactPriceBandBoundaries) {
    start();
    denied(buy(11), Error::QuantityLimit);
    auto intent = buy(10);
    intent.price = p(101);
    denied(intent, Error::NotionalLimit);
    intent.price = Price::from_raw(INT64_MAX - INT64_MAX % 500000000);
    denied(intent, Error::Overflow);
    intent = buy();
    intent.price = p(89);
    denied(intent, Error::PriceBand);
    intent.price = p(111);
    denied(intent, Error::PriceBand);
    intent.price = p(90);
    auto id = open(intent);
    intent.price = p(110);
    EXPECT_TRUE(manager->submit(intent));
    EXPECT_EQ(manager->replace(id, p(111), q(1)), std::unexpected(Error::PriceBand));
    EXPECT_EQ(manager->replace(id, p(101), q(10)), std::unexpected(Error::NotionalLimit));
    EXPECT_TRUE(manager->replace(id, p(100), q(10)));
}

TEST_F(Oms, MissingCrossedEmptyFutureHaltedAndStaleMarkets) {
    start();
    manager->invalidate(x);
    denied(buy(), Error::MarketUnavailable);
    market(x, 100, TradingStatus::Halted);
    denied(buy(), Error::MarketUnavailable);
    auto quote = QuoteEvent{{x, clock.now(), clock.now(), 1}, p(100), q(1), p(100), q(1)};
    manager->update_market(quote, TradingStatus::Trading);
    denied(buy(), Error::MarketUnavailable);
    quote.ask_price = p(101);
    quote.bid_quantity = {};
    manager->update_market(quote, TradingStatus::Trading);
    denied(buy(), Error::MarketUnavailable);
    quote.bid_quantity = q(1);
    quote.header.receive_time += 1s;
    manager->update_market(quote, TradingStatus::Trading);
    denied(buy(), Error::MarketUnavailable);
    market();
    ASSERT_TRUE(clock.advance_by(5s));
    const auto id = open();
    ASSERT_TRUE(clock.advance_by(1ns));
    denied(buy(), Error::StaleQuote);
    EXPECT_EQ(manager->replace(id, p(100), q(1)), std::unexpected(Error::StaleQuote));
    EXPECT_TRUE(manager->cancel(id));
}

TEST_F(Oms, PendingAndCancelingOrdersConsumePositionUntilConfirmed) {
    limits.max_position = q(3);
    start();
    auto id = manager->submit(buy(3)).value();
    denied(buy(1), Error::PositionLimit);
    ASSERT_TRUE(venue().process_next());
    ASSERT_TRUE(venue().fill(id, p(100), q(1)));
    denied(buy(1), Error::PositionLimit);
    ASSERT_TRUE(manager->cancel(id));
    denied(buy(1), Error::PositionLimit);
    ASSERT_TRUE(venue().process_next());
    EXPECT_TRUE(manager->submit(buy()));
}

TEST_F(Oms, ReplaceReservesLargerOutcomeUntilResolved) {
    limits.max_position = q(5);
    start();
    auto id = open(buy(4));
    ASSERT_TRUE(manager->replace(id, p(100), q(1)));
    denied(buy(), Error::PositionLimit);
    ASSERT_TRUE(venue().process_next());
    ASSERT_TRUE(manager->replace(id, p(100), q(5)));
    denied(buy(1), Error::PositionLimit);
    ASSERT_TRUE(venue().process_next(RequestOutcome::Reject));
    EXPECT_TRUE(manager->submit(buy(4)));
}

TEST_F(Oms, GrossExposureIncludesHeldAndWorkingAcrossSymbolsByCurrency) {
    limits.max_gross_exposure = a(303);
    start();
    const auto id = open();
    ASSERT_TRUE(venue().fill(id, p(100), q(1)));
    denied(buy(2, y), Error::ExposureLimit);
    EXPECT_TRUE(manager->submit(buy(1, y)));
    EXPECT_TRUE(manager->submit(buy(3, z)));
}

TEST_F(Oms, CashReservesFeesAndNeverSpendsAnotherCurrency) {
    funds["USD"] = a(305);
    start();
    const auto id = open();
    denied(buy(1, y), Error::InsufficientCash);
    ASSERT_TRUE(venue().fill(id, p(99), q(1), a(2)));
    EXPECT_TRUE(manager->submit(buy(1, y)));
    EXPECT_TRUE(manager->submit(buy(1, z)));
}

TEST_F(Oms, NoShortingOrDoubleSellingInventory) {
    start();
    auto sell = buy();
    sell.side = Side::Sell;
    denied(sell, Error::InsufficientPosition);
    const auto id = open(buy(3));
    ASSERT_TRUE(venue().fill(id, p(100), q(3)));
    const auto sale = open(sell);
    denied(sell, Error::InsufficientPosition);
    ASSERT_TRUE(venue().fill(sale, p(100), q(2)));
    EXPECT_EQ(manager->portfolio().position(x).quantity, q(1));
    denied(sell, Error::InsufficientPosition);
}

TEST_F(Oms, LossUsesLiquidationMarkFeesAndRealizedTrades) {
    limits.max_daily_loss = a(10);
    start();
    const auto id = open();
    ASSERT_TRUE(venue().fill(id, p(100), q(2), a(2)));
    manager->invalidate(x);
    denied(buy(1, y), Error::MarketUnavailable);
    market(x, 97);
    denied(buy(1, z), Error::DailyLoss);
    market();
    auto sell = buy();
    sell.side = Side::Sell;
    sell.price = p(96);
    const auto sale = open(sell);
    ASSERT_TRUE(venue().fill(sale, p(96), q(2)));
    denied(buy(), Error::DailyLoss);
}

TEST_F(Oms, RollingRateIncludesReplacementsButAllowsCancel) {
    limits.max_orders_per_second = 2;
    start();
    const auto id = open();
    EXPECT_FALSE(manager->replace(id, p(0), q(1)));
    ASSERT_TRUE(manager->replace(id, p(100), q(1)));
    ASSERT_TRUE(venue().process_next());
    EXPECT_EQ(manager->replace(id, p(100), q(2)), std::unexpected(Error::RateLimit));
    ASSERT_TRUE(manager->cancel(id));
    ASSERT_TRUE(venue().process_next());
    ASSERT_TRUE(clock.advance_by(1s - 1ns));
    denied(buy(), Error::RateLimit);
    ASSERT_TRUE(clock.advance_by(1ns));
    EXPECT_TRUE(manager->submit(buy()));
}

TEST_F(Oms, KillLatchesAndAllowsOnlyRiskReductionAndReconciliation) {
    start();
    const auto id = open();
    manager->kill();
    denied(buy(), Error::Killed);
    EXPECT_EQ(order(id).state(), State::PendingCancel);
    EXPECT_EQ(venue().pending(), 1U);
    ASSERT_TRUE(venue().process_next(RequestOutcome::Lost));
    ASSERT_TRUE(manager->reconcile(id));
    ASSERT_TRUE(venue().process_next());
    EXPECT_EQ(manager->replace(id, p(99), q(1)), std::unexpected(Error::Killed));
    ASSERT_TRUE(manager->cancel(id));
    ASSERT_TRUE(venue().process_next());
    EXPECT_EQ(order(id).state(), State::Canceled);
    denied(buy(), Error::Killed);
}

TEST_F(Oms, NewDayRequiresNewSession) {
    start();
    ASSERT_TRUE(clock.advance_by(24h));
    market();
    denied(buy(), Error::SessionEnded);
}
}  // namespace
}  // namespace hte::oms::test
