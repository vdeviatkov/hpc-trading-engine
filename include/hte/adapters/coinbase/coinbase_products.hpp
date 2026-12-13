#pragma once

#include <expected>
#include <string>
#include <string_view>

#include "hte/market/instrument.hpp"

namespace hte::coinbase {

/// Reference data from GET /api/v3/brokerage/market/products/{product_id}.
struct Product {
    InstrumentSpec spec;
    std::string status;  ///< Venue status string (allowed values undocumented).
    bool trading_disabled{false};
    bool is_disabled{false};
    bool cancel_only{false};
    bool limit_only{false};
    bool post_only{false};
    bool auction_mode{false};
};

/// Parses a Get Public Product response into an InstrumentSpec.
///
/// Mapping (field names per the official API reference):
///   symbol       <- product_id
///   base/quote   <- base_currency_id / quote_currency_id (fall back to
///                   base_display_symbol / quote_display_symbol)
///   tick_size    <- price_increment (optional field) else quote_increment
///   lot_size     <- base_increment
///   min_quantity <- base_min_size
///   min_notional <- quote_min_size
/// Only product_type "SPOT" is accepted. All decimals are parsed exactly.
[[nodiscard]] std::expected<Product, std::string> parse_product(std::string_view json);

}  // namespace hte::coinbase
