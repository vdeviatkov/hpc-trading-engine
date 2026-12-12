#include <gtest/gtest.h>

#include <string>

#include "hte/core/decimal.hpp"
#include "hte/market/instrument_registry.hpp"

namespace hte {
namespace {

InstrumentSpec make_spec(std::string symbol, Venue venue) {
    return InstrumentSpec{
        .symbol = symbol,
        .venue = venue,
        .asset_class = venue == Venue::Coinbase ? AssetClass::CryptoSpot : AssetClass::Equity,
        .base_asset = symbol,
        .quote_asset = "USD",
        .tick_size = parse_fixed<Price>("0.01").value(),
        .lot_size = parse_fixed<Quantity>("0.00000001").value(),
        .min_quantity = Quantity::zero(),
        .min_notional = Amount::zero(),
        .session =
            venue == Venue::Coinbase ? SessionType::Continuous : SessionType::ExchangeSessions,
    };
}

TEST(InstrumentRegistry, AssignsDenseIdsInInsertionOrder) {
    InstrumentRegistry registry;
    EXPECT_TRUE(registry.empty());
    const auto spy = registry.add(make_spec("SPY", Venue::Alpaca));
    const auto btc = registry.add(make_spec("BTC-USD", Venue::Coinbase));
    ASSERT_TRUE(spy.has_value());
    ASSERT_TRUE(btc.has_value());
    EXPECT_EQ(spy->value(), 0U);
    EXPECT_EQ(btc->value(), 1U);
    EXPECT_EQ(registry.size(), 2U);
    EXPECT_EQ(registry.instruments()[1].spec.symbol, "BTC-USD");
}

TEST(InstrumentRegistry, FindById) {
    InstrumentRegistry registry;
    const auto id = registry.add(make_spec("AAPL", Venue::Alpaca)).value();
    const Instrument* instrument = registry.find(id);
    ASSERT_NE(instrument, nullptr);
    EXPECT_EQ(instrument->id, id);
    EXPECT_EQ(instrument->spec.symbol, "AAPL");
    EXPECT_EQ(registry.find(InstrumentId{1}), nullptr);
    EXPECT_EQ(registry.find(InstrumentId::invalid()), nullptr);
}

TEST(InstrumentRegistry, FindBySymbolIsPerVenue) {
    InstrumentRegistry registry;
    const auto alpaca_btc = registry.add(make_spec("BTC-USD", Venue::Alpaca)).value();
    const auto coinbase_btc = registry.add(make_spec("BTC-USD", Venue::Coinbase)).value();
    EXPECT_NE(alpaca_btc, coinbase_btc);
    EXPECT_EQ(registry.find(Venue::Alpaca, "BTC-USD"), alpaca_btc);
    EXPECT_EQ(registry.find(Venue::Coinbase, "BTC-USD"), coinbase_btc);
    EXPECT_EQ(registry.find(Venue::Simulated, "BTC-USD"), std::nullopt);
    EXPECT_EQ(registry.find(Venue::Coinbase, "ETH-USD"), std::nullopt);
}

TEST(InstrumentRegistry, RejectsDuplicateSymbolOnSameVenue) {
    InstrumentRegistry registry;
    ASSERT_TRUE(registry.add(make_spec("SPY", Venue::Alpaca)));
    const auto duplicate = registry.add(make_spec("SPY", Venue::Alpaca));
    ASSERT_FALSE(duplicate.has_value());
    EXPECT_EQ(duplicate.error(), RegistryError::DuplicateSymbol);
    EXPECT_EQ(registry.size(), 1U);
}

TEST(InstrumentRegistry, RejectsInvalidSpec) {
    InstrumentRegistry registry;
    auto spec = make_spec("SPY", Venue::Alpaca);
    spec.tick_size = Price::zero();
    const auto result = registry.add(spec);
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error(), RegistryError::InvalidSpec);
    EXPECT_TRUE(registry.empty());
    EXPECT_EQ(registry.find(Venue::Alpaca, "SPY"), std::nullopt);
}

}  // namespace
}  // namespace hte
