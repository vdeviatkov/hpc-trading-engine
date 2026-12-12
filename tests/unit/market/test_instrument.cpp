#include <gtest/gtest.h>

#include "hte/core/decimal.hpp"
#include "hte/market/instrument.hpp"

namespace hte {
namespace {

Price P(std::string_view text) {
    return parse_fixed<Price>(text).value();
}
Quantity Q(std::string_view text) {
    return parse_fixed<Quantity>(text).value();
}

// Illustrative reference data only. Real values must come from the venue's
// instrument/product endpoints at runtime, never from hardcoded tables.
InstrumentSpec equity_spec() {
    return InstrumentSpec{
        .symbol = "AAPL",
        .venue = Venue::Alpaca,
        .asset_class = AssetClass::Equity,
        .base_asset = "AAPL",
        .quote_asset = "USD",
        .tick_size = P("0.01"),
        .lot_size = Q("0.000000001"),
        .min_quantity = Q("0.000000001"),
        .min_notional = Amount::zero(),
        .session = SessionType::ExchangeSessions,
    };
}

InstrumentSpec crypto_spec() {
    return InstrumentSpec{
        .symbol = "BTC-USD",
        .venue = Venue::Coinbase,
        .asset_class = AssetClass::CryptoSpot,
        .base_asset = "BTC",
        .quote_asset = "USD",
        .tick_size = P("0.01"),
        .lot_size = Q("0.00000001"),
        .min_quantity = Q("0.00000001"),
        .min_notional = Amount::zero(),
        .session = SessionType::Continuous,
    };
}

TEST(Instrument, ValidSpecsPass) {
    EXPECT_TRUE(validate(equity_spec()).has_value());
    EXPECT_TRUE(validate(crypto_spec()).has_value());
}

TEST(Instrument, ValidationErrors) {
    const auto expect_error = [](auto mutate, InstrumentError expected) {
        InstrumentSpec spec = crypto_spec();
        mutate(spec);
        const auto result = validate(spec);
        ASSERT_FALSE(result.has_value());
        EXPECT_EQ(result.error(), expected) << to_string(result.error());
    };
    expect_error([](InstrumentSpec& s) { s.symbol.clear(); }, InstrumentError::EmptySymbol);
    expect_error([](InstrumentSpec& s) { s.base_asset.clear(); }, InstrumentError::EmptyBaseAsset);
    expect_error([](InstrumentSpec& s) { s.quote_asset.clear(); },
                 InstrumentError::EmptyQuoteAsset);
    expect_error([](InstrumentSpec& s) { s.tick_size = Price::zero(); },
                 InstrumentError::NonPositiveTickSize);
    expect_error([](InstrumentSpec& s) { s.lot_size = Q("-1"); },
                 InstrumentError::NonPositiveLotSize);
    expect_error([](InstrumentSpec& s) { s.min_quantity = Q("-1"); },
                 InstrumentError::NegativeMinQuantity);
    expect_error([](InstrumentSpec& s) { s.min_notional = Amount::from_raw(-1); },
                 InstrumentError::NegativeMinNotional);
    expect_error([](InstrumentSpec& s) { s.min_quantity = Q("0.000000015"); },
                 InstrumentError::MinQuantityNotLotMultiple);
}

TEST(Instrument, DecimalPlaces) {
    EXPECT_EQ(decimal_places(P("0.01").raw()), 2);
    EXPECT_EQ(decimal_places(P("0.0001").raw()), 4);
    EXPECT_EQ(decimal_places(Q("0.00000001").raw()), 8);
    EXPECT_EQ(decimal_places(Q("0.000000001").raw()), 9);
    EXPECT_EQ(decimal_places(Q("1").raw()), 0);
    EXPECT_EQ(decimal_places(Q("0.05").raw()), 2);
    EXPECT_EQ(decimal_places(0), 0);
}

TEST(Instrument, PriceValidation) {
    const auto spec = equity_spec();
    EXPECT_TRUE(is_valid_price(spec, P("187.43")));
    EXPECT_FALSE(is_valid_price(spec, P("187.435")));
    EXPECT_FALSE(is_valid_price(spec, P("0")));
    EXPECT_FALSE(is_valid_price(spec, P("-1")));
}

TEST(Instrument, QuantityValidation) {
    const auto spec = crypto_spec();
    EXPECT_TRUE(is_valid_order_quantity(spec, Q("0.00012345")));
    EXPECT_TRUE(is_valid_order_quantity(spec, Q("0.00000001")));
    EXPECT_FALSE(is_valid_order_quantity(spec, Q("0.000000005")));  // below lot / min
    EXPECT_FALSE(is_valid_order_quantity(spec, Q("0")));
    EXPECT_FALSE(is_valid_order_quantity(spec, Q("-0.1")));

    auto with_min = spec;
    with_min.min_quantity = Q("0.0001");
    EXPECT_FALSE(is_valid_order_quantity(with_min, Q("0.00009999")));
    EXPECT_TRUE(is_valid_order_quantity(with_min, Q("0.0001")));
}

TEST(Instrument, FractionalEquityQuantities) {
    const auto spec = equity_spec();
    EXPECT_TRUE(is_valid_order_quantity(spec, Q("0.5")));
    EXPECT_TRUE(is_valid_order_quantity(spec, Q("0.123456789")));
}

TEST(Instrument, EnumNames) {
    EXPECT_EQ(to_string(Venue::Alpaca), "alpaca");
    EXPECT_EQ(to_string(Venue::Coinbase), "coinbase");
    EXPECT_EQ(to_string(AssetClass::CryptoSpot), "crypto_spot");
    EXPECT_EQ(to_string(SessionType::Continuous), "continuous");
}

}  // namespace
}  // namespace hte
