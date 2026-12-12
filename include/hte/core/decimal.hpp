#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>

#include "hte/core/fixed_point.hpp"

namespace hte {

enum class DecimalParseError : std::uint8_t {
    Empty,              ///< Input is empty.
    InvalidSyntax,      ///< Not of the form [+-]digits[.digits][(e|E)[+-]digits].
    PrecisionLoss,      ///< More significant decimals than the target scale.
    Overflow,           ///< Value does not fit in int64 at the target scale.
    ExponentOutOfRange  ///< |exponent| larger than supported.
};

[[nodiscard]] std::string_view to_string(DecimalParseError error) noexcept;

/// Maximum decimal places supported by parse/format.
inline constexpr int kMaxDecimalPlaces = 18;

/// Parses a decimal string *exactly* into an integer scaled by 10^decimals.
///
/// Accepts `[+-]digits[.digits][(e|E)[+-]digits]`, e.g. "187.43", "-0.5",
/// "0.00012345", "1.5e-3". Leading and trailing whitespace is rejected.
/// Trailing fractional zeros beyond the scale are accepted ("1.50000000000"),
/// but any non-zero digit that cannot be represented yields PrecisionLoss:
/// venue data with more precision than the engine scale is an error, never
/// silently rounded.
///
/// Requires 0 <= decimals <= kMaxDecimalPlaces. Does not allocate.
[[nodiscard]] std::expected<std::int64_t, DecimalParseError> parse_decimal(std::string_view text,
                                                                           int decimals) noexcept;

/// Parses a decimal string into a fixed-point value. See parse_decimal().
template <typename FixedPointT>
[[nodiscard]] std::expected<FixedPointT, DecimalParseError> parse_fixed(
    std::string_view text) noexcept {
    return parse_decimal(text, FixedPointT::kDecimals).transform(&FixedPointT::from_raw);
}

/// Maximum characters written by format_decimal(): sign + 19 integer digits
/// (int64 at scale 0) + '.' + kMaxDecimalPlaces.
inline constexpr std::size_t kMaxFormattedDecimalLength = 1 + 19 + 1 + kMaxDecimalPlaces;

/// Formats `scaled / 10^decimals` into `out` without allocating.
///
/// Trailing fractional zeros are trimmed down to `min_fraction_digits`
/// (e.g. 187430000000 at 9 decimals -> "187.43"; with min 2 -> "187.43";
/// 100 -> "100" or "100.00"). Returns the number of characters written, or
/// 0 if `out` is too small (kMaxFormattedDecimalLength always suffices).
std::size_t format_decimal(std::span<char> out, std::int64_t scaled, int decimals,
                           int min_fraction_digits = 0) noexcept;

[[nodiscard]] std::string format_decimal(std::int64_t scaled, int decimals,
                                         int min_fraction_digits = 0);

template <typename Tag>
[[nodiscard]] std::string to_string(FixedPoint<Tag> value, int min_fraction_digits = 0) {
    return format_decimal(value.raw(), FixedPoint<Tag>::kDecimals, min_fraction_digits);
}

}  // namespace hte
