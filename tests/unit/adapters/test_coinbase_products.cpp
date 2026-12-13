// Product reference-data parsing. Fixtures are synthetic, shaped after the
// documented Get Public Product response (no recorded venue data).

#include <gtest/gtest.h>

#include <string>

#include "hte/adapters/coinbase/coinbase_products.hpp"
#include "hte/adapters/coinbase/coinbase_protocol.hpp"
#include "hte/core/decimal.hpp"

namespace hte::coinbase {
namespace {

std::string product_json(std::string overrides = "") {
    std::string json = R"({
        "product_id": "BTC-USD", "price": "140.21",
        "price_percentage_change_24h": "0", "volume_24h": "0", "volume_percentage_change_24h": "0",
        "base_increment": "0.00000001", "quote_increment": "0.01", "price_increment": "0.01",
        "quote_min_size": "1", "quote_max_size": "150000000",
        "base_min_size": "0.00000001", "base_max_size": "3400",
        "base_name": "Bitcoin", "quote_name": "US Dollar", "watched": false,
        "is_disabled": false, "new": false, "status": "online",
        "cancel_only": false, "limit_only": false, "post_only": false,
        "trading_disabled": false, "auction_mode": false, "product_type": "SPOT",
        "quote_currency_id": "USD", "base_currency_id": "BTC",
        "base_display_symbol": "BTC", "quote_display_symbol": "USD")";
    json += overrides;
    json += "}";
    return json;
}

Price P(std::string_view t) {
    return parse_fixed<Price>(t).value();
}
Quantity Q(std::string_view t) {
    return parse_fixed<Quantity>(t).value();
}

TEST(CoinbaseProducts, ParsesSpotProduct) {
    const auto product = parse_product(product_json());
    ASSERT_TRUE(product.has_value()) << product.error();
    const InstrumentSpec& spec = product->spec;
    EXPECT_EQ(spec.symbol, "BTC-USD");
    EXPECT_EQ(spec.venue, Venue::Coinbase);
    EXPECT_EQ(spec.asset_class, AssetClass::CryptoSpot);
    EXPECT_EQ(spec.base_asset, "BTC");
    EXPECT_EQ(spec.quote_asset, "USD");
    EXPECT_EQ(spec.tick_size, P("0.01"));
    EXPECT_EQ(spec.lot_size, Q("0.00000001"));
    EXPECT_EQ(spec.min_quantity, Q("0.00000001"));
    EXPECT_EQ(spec.min_notional, Amount::from_units(1).value());
    EXPECT_EQ(spec.session, SessionType::Continuous);
    EXPECT_EQ(product->status, "online");
    EXPECT_FALSE(product->trading_disabled);
}

TEST(CoinbaseProducts, TickPrefersPriceIncrement) {
    std::string json = product_json();
    json.replace(json.find(R"("price_increment": "0.01")"), 25, R"("price_increment": "0.05")");
    const auto product = parse_product(json);
    ASSERT_TRUE(product.has_value()) << product.error();
    EXPECT_EQ(product->spec.tick_size, P("0.05"));
}

TEST(CoinbaseProducts, TickFallsBackToQuoteIncrement) {
    // price_increment is optional in the API reference.
    std::string json = product_json();
    const std::string field = R"("price_increment": "0.01",)";
    json.erase(json.find(field), field.size());
    const auto product = parse_product(json);
    ASSERT_TRUE(product.has_value()) << product.error();
    EXPECT_EQ(product->spec.tick_size, P("0.01"));
}

TEST(CoinbaseProducts, RejectsNonSpotAndBadData) {
    std::string json = product_json();
    json.replace(json.find("\"SPOT\""), 6, "\"FUTURE\"");
    EXPECT_FALSE(parse_product(json).has_value());

    std::string bad_tick = product_json();
    bad_tick.replace(bad_tick.find(R"("price_increment": "0.01")"), 25,
                     R"("price_increment": "abc!")");
    EXPECT_FALSE(parse_product(bad_tick).has_value());

    std::string too_precise = product_json();
    too_precise.replace(too_precise.find(R"("base_increment": "0.00000001")"), 30,
                        R"("base_increment": "0.0000000001")");
    const auto result = parse_product(too_precise);
    ASSERT_FALSE(result.has_value());
    EXPECT_NE(result.error().find("precision"), std::string::npos) << result.error();

    EXPECT_FALSE(parse_product("{not json").has_value());
    EXPECT_FALSE(parse_product(R"({"product_id":"BTC-USD"})").has_value());
}

TEST(CoinbaseProtocol, SubscribeMessages) {
    const std::vector<std::string> products{"BTC-USD", "ETH-USD"};
    EXPECT_EQ(make_subscribe_message(kChannelLevel2, products),
              R"({"type":"subscribe","channel":"level2","product_ids":["BTC-USD","ETH-USD"]})");
    EXPECT_EQ(make_subscribe_message(kChannelHeartbeats, {}),
              R"({"type":"subscribe","channel":"heartbeats"})");
}

TEST(CoinbaseProtocol, ProductIdValidation) {
    EXPECT_TRUE(is_valid_product_id("BTC-USD"));
    EXPECT_TRUE(is_valid_product_id("USDT-USDC"));
    EXPECT_FALSE(is_valid_product_id("btc-usd"));
    EXPECT_FALSE(is_valid_product_id("BTC\"USD"));
    EXPECT_FALSE(is_valid_product_id("B"));
    EXPECT_FALSE(is_valid_product_id(""));
    EXPECT_FALSE(is_valid_product_id("BTC-USD/../x"));
}

}  // namespace
}  // namespace hte::coinbase
