#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

#include "hte/core/fixed_point.hpp"
#include "hte/core/strong_id.hpp"

namespace hte {

enum class AssetClass : std::uint8_t {
    Equity,
    CryptoSpot,
};

/// Trading venue / broker the instrument is traded through. The same
/// underlying (e.g. BTC-USD) on two venues is two distinct instruments.
enum class Venue : std::uint8_t {
    Simulated,
    Alpaca,
    Coinbase,
};

inline constexpr std::size_t kVenueCount = 3;

/// How the instrument's trading hours are defined.
enum class SessionType : std::uint8_t {
    Continuous,        ///< Trades 24/7 (crypto spot).
    ExchangeSessions,  ///< Exchange calendar with sessions and holidays (US equities).
};

[[nodiscard]] std::string_view to_string(AssetClass asset_class) noexcept;
[[nodiscard]] std::string_view to_string(Venue venue) noexcept;
[[nodiscard]] std::string_view to_string(SessionType session) noexcept;

/// Static reference data for a tradable instrument. Cold data: looked up by
/// InstrumentId at startup or off the hot path; events carry only the id.
struct InstrumentSpec {
    std::string symbol;  ///< Venue-native symbol, e.g. "AAPL", "BTC-USD".
    Venue venue{Venue::Simulated};
    AssetClass asset_class{AssetClass::Equity};
    std::string base_asset;   ///< Asset bought/sold, e.g. "AAPL", "BTC".
    std::string quote_asset;  ///< Currency prices are quoted in, e.g. "USD".
    Price tick_size;          ///< Minimum price increment (> 0).
    Quantity lot_size;        ///< Quantity increment (> 0); 1e-9 for fractional shares.
    Quantity min_quantity;    ///< Minimum order quantity (>= 0).
    Amount min_notional;      ///< Minimum order notional in quote currency (>= 0; 0 = none).
    SessionType session{SessionType::ExchangeSessions};

    bool operator==(const InstrumentSpec&) const = default;
};

/// An instrument registered with the engine.
struct Instrument {
    InstrumentId id;
    InstrumentSpec spec;
};

enum class InstrumentError : std::uint8_t {
    EmptySymbol,
    EmptyBaseAsset,
    EmptyQuoteAsset,
    NonPositiveTickSize,
    NonPositiveLotSize,
    NegativeMinQuantity,
    NegativeMinNotional,
    MinQuantityNotLotMultiple,
};

[[nodiscard]] std::string_view to_string(InstrumentError error) noexcept;

/// Validates internal consistency of reference data.
[[nodiscard]] std::expected<void, InstrumentError> validate(const InstrumentSpec& spec) noexcept;

/// Number of decimal places implied by an increment, e.g. tick 0.01 -> 2.
[[nodiscard]] int decimal_places(std::int64_t increment_raw) noexcept;

/// True if `price` is positive and a multiple of the tick size.
[[nodiscard]] bool is_valid_price(const InstrumentSpec& spec, Price price) noexcept;

/// True if `quantity` is positive, >= min_quantity and a multiple of lot size.
[[nodiscard]] bool is_valid_order_quantity(const InstrumentSpec& spec, Quantity quantity) noexcept;

}  // namespace hte
