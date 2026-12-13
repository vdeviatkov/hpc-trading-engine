#include "hte/adapters/coinbase/coinbase_products.hpp"

#include "hte/adapters/coinbase/coinbase_protocol.hpp"
#include "hte/core/decimal.hpp"

#include <simdjson.h>

namespace hte::coinbase {

namespace {

using simdjson::dom::element;

std::expected<std::string, std::string> required_string(const element& doc, std::string_view key) {
    std::string_view value;
    if (doc[key].get_string().get(value) != simdjson::SUCCESS) {
        return std::unexpected("missing or non-string field '" + std::string{key} + "'");
    }
    return std::string{value};
}

std::string optional_string(const element& doc, std::string_view key) {
    std::string_view value;
    if (doc[key].get_string().get(value) != simdjson::SUCCESS) {
        return {};
    }
    return std::string{value};
}

std::expected<bool, std::string> required_bool(const element& doc, std::string_view key) {
    bool value = false;
    if (doc[key].get_bool().get(value) != simdjson::SUCCESS) {
        return std::unexpected("missing or non-boolean field '" + std::string{key} + "'");
    }
    return value;
}

template <typename FixedPointT>
std::expected<FixedPointT, std::string> decimal_field(std::string_view key, std::string_view text) {
    auto parsed = parse_fixed<FixedPointT>(text);
    if (!parsed) {
        return std::unexpected("field '" + std::string{key} + "' = '" + std::string{text} +
                               "': " + std::string{to_string(parsed.error())});
    }
    return *parsed;
}

}  // namespace

std::expected<Product, std::string> parse_product(std::string_view json) {
    simdjson::dom::parser parser;
    element doc;
    if (const auto error = parser.parse(json.data(), json.size()).get(doc);
        error != simdjson::SUCCESS) {
        return std::unexpected(std::string{"invalid JSON: "} + simdjson::error_message(error));
    }

#define HTE_TRY(var, expr)                            \
    auto var##_result = (expr);                       \
    if (!var##_result) {                              \
        return std::unexpected(var##_result.error()); \
    }                                                 \
    auto var = std::move(*var##_result)

    HTE_TRY(product_id, required_string(doc, "product_id"));
    if (!is_valid_product_id(product_id)) {
        return std::unexpected("unexpected product_id format: " + product_id);
    }
    const std::string product_type = optional_string(doc, "product_type");
    if (product_type != "SPOT") {
        return std::unexpected("unsupported product_type '" + product_type + "' for " + product_id);
    }
    HTE_TRY(quote_increment, required_string(doc, "quote_increment"));
    HTE_TRY(base_increment, required_string(doc, "base_increment"));
    HTE_TRY(base_min_size, required_string(doc, "base_min_size"));
    HTE_TRY(quote_min_size, required_string(doc, "quote_min_size"));
    HTE_TRY(status, required_string(doc, "status"));
    HTE_TRY(trading_disabled, required_bool(doc, "trading_disabled"));
    HTE_TRY(is_disabled, required_bool(doc, "is_disabled"));
    HTE_TRY(cancel_only, required_bool(doc, "cancel_only"));
    HTE_TRY(limit_only, required_bool(doc, "limit_only"));
    HTE_TRY(post_only, required_bool(doc, "post_only"));
    HTE_TRY(auction_mode, required_bool(doc, "auction_mode"));

    std::string price_increment = optional_string(doc, "price_increment");
    if (price_increment.empty()) {
        price_increment = quote_increment;
    }
    std::string base = optional_string(doc, "base_currency_id");
    if (base.empty()) {
        HTE_TRY(display, required_string(doc, "base_display_symbol"));
        base = display;
    }
    std::string quote = optional_string(doc, "quote_currency_id");
    if (quote.empty()) {
        HTE_TRY(display, required_string(doc, "quote_display_symbol"));
        quote = display;
    }

    HTE_TRY(tick, decimal_field<Price>("price_increment", price_increment));
    HTE_TRY(lot, decimal_field<Quantity>("base_increment", base_increment));
    HTE_TRY(min_qty, decimal_field<Quantity>("base_min_size", base_min_size));
    HTE_TRY(min_notional, decimal_field<Amount>("quote_min_size", quote_min_size));
#undef HTE_TRY

    Product product{
        .spec = InstrumentSpec{.symbol = product_id,
                               .venue = Venue::Coinbase,
                               .asset_class = AssetClass::CryptoSpot,
                               .base_asset = base,
                               .quote_asset = quote,
                               .tick_size = tick,
                               .lot_size = lot,
                               .min_quantity = min_qty,
                               .min_notional = min_notional,
                               .session = SessionType::Continuous},
        .status = status,
        .trading_disabled = trading_disabled,
        .is_disabled = is_disabled,
        .cancel_only = cancel_only,
        .limit_only = limit_only,
        .post_only = post_only,
        .auction_mode = auction_mode,
    };
    if (const auto valid = validate(product.spec); !valid) {
        return std::unexpected("inconsistent reference data for " + product_id + ": " +
                               std::string{to_string(valid.error())});
    }
    return product;
}

}  // namespace hte::coinbase
