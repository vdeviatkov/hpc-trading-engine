#include "hte/market/instrument.hpp"

namespace hte {

std::string_view to_string(AssetClass asset_class) noexcept {
    switch (asset_class) {
        case AssetClass::Equity:
            return "equity";
        case AssetClass::CryptoSpot:
            return "crypto_spot";
    }
    return "unknown";
}

std::string_view to_string(Venue venue) noexcept {
    switch (venue) {
        case Venue::Simulated:
            return "simulated";
        case Venue::Alpaca:
            return "alpaca";
        case Venue::Coinbase:
            return "coinbase";
    }
    return "unknown";
}

std::string_view to_string(SessionType session) noexcept {
    switch (session) {
        case SessionType::Continuous:
            return "continuous";
        case SessionType::ExchangeSessions:
            return "exchange_sessions";
    }
    return "unknown";
}

std::string_view to_string(InstrumentError error) noexcept {
    switch (error) {
        case InstrumentError::EmptySymbol:
            return "empty symbol";
        case InstrumentError::EmptyBaseAsset:
            return "empty base asset";
        case InstrumentError::EmptyQuoteAsset:
            return "empty quote asset";
        case InstrumentError::NonPositiveTickSize:
            return "tick size must be positive";
        case InstrumentError::NonPositiveLotSize:
            return "lot size must be positive";
        case InstrumentError::NegativeMinQuantity:
            return "minimum quantity must not be negative";
        case InstrumentError::NegativeMinNotional:
            return "minimum notional must not be negative";
        case InstrumentError::MinQuantityNotLotMultiple:
            return "minimum quantity must be a multiple of the lot size";
    }
    return "unknown";
}

std::expected<void, InstrumentError> validate(const InstrumentSpec& spec) noexcept {
    if (spec.symbol.empty()) {
        return std::unexpected(InstrumentError::EmptySymbol);
    }
    if (spec.base_asset.empty()) {
        return std::unexpected(InstrumentError::EmptyBaseAsset);
    }
    if (spec.quote_asset.empty()) {
        return std::unexpected(InstrumentError::EmptyQuoteAsset);
    }
    if (!spec.tick_size.is_positive()) {
        return std::unexpected(InstrumentError::NonPositiveTickSize);
    }
    if (!spec.lot_size.is_positive()) {
        return std::unexpected(InstrumentError::NonPositiveLotSize);
    }
    if (spec.min_quantity.is_negative()) {
        return std::unexpected(InstrumentError::NegativeMinQuantity);
    }
    if (spec.min_notional.is_negative()) {
        return std::unexpected(InstrumentError::NegativeMinNotional);
    }
    if (!is_multiple_of(spec.min_quantity, spec.lot_size)) {
        return std::unexpected(InstrumentError::MinQuantityNotLotMultiple);
    }
    return {};
}

int decimal_places(std::int64_t increment_raw) noexcept {
    if (increment_raw <= 0) {
        return 0;
    }
    int places = kFixedPointDecimals;
    while (places > 0 && increment_raw % 10 == 0) {
        increment_raw /= 10;
        --places;
    }
    return places;
}

bool is_valid_price(const InstrumentSpec& spec, Price price) noexcept {
    return price.is_positive() && is_multiple_of(price, spec.tick_size);
}

bool is_valid_order_quantity(const InstrumentSpec& spec, Quantity quantity) noexcept {
    return quantity.is_positive() && quantity >= spec.min_quantity &&
           is_multiple_of(quantity, spec.lot_size);
}

}  // namespace hte
