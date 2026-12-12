#pragma once

#include <compare>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <expected>
#include <type_traits>

#include "hte/core/checked.hpp"

namespace hte {

/// Number of decimal places shared by all fixed-point financial quantities.
///
/// A single engine-wide scale (1e-9) is used for prices, quantities and
/// monetary amounts. Instrument-specific precision is expressed through tick
/// and lot sizes, which are validated against this scale. A common scale
/// avoids an entire class of mixed-scale bugs and keeps comparisons trivial.
///
/// Range with int64 storage: +/- 9,223,372,036.854775807 units. This covers
/// equity prices, crypto quantities with up to 9 decimals and accounting
/// balances up to ~9.2 billion of the quote currency. Assets that need more
/// range (e.g. 1e12-unit meme tokens) are out of scope; see docs/architecture.md.
inline constexpr int kFixedPointDecimals = 9;
inline constexpr std::int64_t kFixedPointScale = 1'000'000'000;

namespace detail {
[[noreturn]] inline void fixed_point_overflow(const char* operation) noexcept {
    // Fail closed: a silently wrapped price or cash balance is far worse than
    // a crash. Use the checked_* members where overflow is a recoverable
    // condition (e.g. values derived from external input).
    std::fprintf(stderr, "hte: fixed-point overflow in %s\n", operation);
    std::abort();
}
}  // namespace detail

/// Signed 64-bit fixed-point value with kFixedPointDecimals decimals.
/// `Tag` makes Price, Quantity and Amount distinct, non-convertible types.
///
/// Arithmetic operators abort on overflow. The checked_* members return
/// std::expected instead and never abort.
template <typename Tag>
class FixedPoint {
public:
    using rep_type = std::int64_t;
    static constexpr int kDecimals = kFixedPointDecimals;
    static constexpr rep_type kScale = kFixedPointScale;

    constexpr FixedPoint() noexcept = default;

    [[nodiscard]] static constexpr FixedPoint from_raw(rep_type raw) noexcept {
        return FixedPoint{raw};
    }

    /// Constructs from a whole number of units, e.g. from_units(5) == 5.0.
    [[nodiscard]] static constexpr std::expected<FixedPoint, ArithmeticError> from_units(
        std::int64_t units) noexcept {
        return hte::checked_mul(units, kScale).transform(&FixedPoint::from_raw);
    }

    [[nodiscard]] static constexpr FixedPoint zero() noexcept { return FixedPoint{0}; }

    [[nodiscard]] constexpr rep_type raw() const noexcept { return raw_; }

    /// Lossy conversion for research, indicators and display only. Never use
    /// the result for order prices, quantities or accounting.
    [[nodiscard]] constexpr double to_double() const noexcept {
        return static_cast<double>(raw_) / static_cast<double>(kScale);
    }

    [[nodiscard]] constexpr bool is_zero() const noexcept { return raw_ == 0; }
    [[nodiscard]] constexpr bool is_positive() const noexcept { return raw_ > 0; }
    [[nodiscard]] constexpr bool is_negative() const noexcept { return raw_ < 0; }

    // -- Checked arithmetic (never aborts) ----------------------------------

    [[nodiscard]] constexpr std::expected<FixedPoint, ArithmeticError> checked_add(
        FixedPoint other) const noexcept {
        return hte::checked_add(raw_, other.raw_).transform(&FixedPoint::from_raw);
    }

    [[nodiscard]] constexpr std::expected<FixedPoint, ArithmeticError> checked_sub(
        FixedPoint other) const noexcept {
        return hte::checked_sub(raw_, other.raw_).transform(&FixedPoint::from_raw);
    }

    [[nodiscard]] constexpr std::expected<FixedPoint, ArithmeticError> checked_negate()
        const noexcept {
        return hte::checked_sub(rep_type{0}, raw_).transform(&FixedPoint::from_raw);
    }

    /// Multiplies by a dimensionless integer factor (e.g. lots * lot_size).
    [[nodiscard]] constexpr std::expected<FixedPoint, ArithmeticError> checked_mul(
        std::int64_t factor) const noexcept {
        return hte::checked_mul(raw_, factor).transform(&FixedPoint::from_raw);
    }

    // -- Aborting arithmetic -------------------------------------------------

    [[nodiscard]] friend constexpr FixedPoint operator+(FixedPoint a, FixedPoint b) noexcept {
        rep_type result{};
        if (__builtin_add_overflow(a.raw_, b.raw_, &result)) {
            detail::fixed_point_overflow("operator+");
        }
        return FixedPoint{result};
    }

    [[nodiscard]] friend constexpr FixedPoint operator-(FixedPoint a, FixedPoint b) noexcept {
        rep_type result{};
        if (__builtin_sub_overflow(a.raw_, b.raw_, &result)) {
            detail::fixed_point_overflow("operator-");
        }
        return FixedPoint{result};
    }

    [[nodiscard]] friend constexpr FixedPoint operator-(FixedPoint a) noexcept {
        return FixedPoint{} - a;
    }

    constexpr FixedPoint& operator+=(FixedPoint other) noexcept { return *this = *this + other; }
    constexpr FixedPoint& operator-=(FixedPoint other) noexcept { return *this = *this - other; }

    friend constexpr auto operator<=>(FixedPoint, FixedPoint) noexcept = default;

private:
    constexpr explicit FixedPoint(rep_type raw) noexcept : raw_{raw} {}

    rep_type raw_{0};
};

struct PriceTag;
struct QuantityTag;
struct AmountTag;

/// Price per unit of the instrument, in the instrument's quote currency.
using Price = FixedPoint<PriceTag>;
/// Instrument quantity (shares, coins). Signed so it can represent positions.
using Quantity = FixedPoint<QuantityTag>;
/// Monetary amount (cash, notional, fees, P&L) in some currency.
using Amount = FixedPoint<AmountTag>;

static_assert(sizeof(Price) == sizeof(std::int64_t));
static_assert(std::is_trivially_copyable_v<Price>);
static_assert(std::is_trivially_copyable_v<Quantity>);
static_assert(std::is_trivially_copyable_v<Amount>);

/// Notional value price * quantity, rounded to the fixed-point scale.
/// Uses a 128-bit intermediate, so only the final result can overflow.
[[nodiscard]] constexpr std::expected<Amount, ArithmeticError> notional(
    Price price, Quantity quantity, RoundingMode mode) noexcept {
    const int128_t product = static_cast<int128_t>(price.raw()) * quantity.raw();
    return checked_div(product, static_cast<int128_t>(kFixedPointScale), mode)
        .and_then(narrow_to_int64)
        .transform(&Amount::from_raw);
}

/// True if `value` is an exact multiple of `increment` (> 0).
template <typename Tag>
[[nodiscard]] constexpr bool is_multiple_of(FixedPoint<Tag> value,
                                            FixedPoint<Tag> increment) noexcept {
    return increment.is_positive() && value.raw() % increment.raw() == 0;
}

/// Rounds `value` to a multiple of `increment` (> 0), e.g. a limit price to
/// the instrument tick size: buy prices typically RoundingMode::Down and sell
/// prices RoundingMode::Up so the rounded order is never more aggressive.
template <typename Tag>
[[nodiscard]] constexpr std::expected<FixedPoint<Tag>, ArithmeticError> round_to_increment(
    FixedPoint<Tag> value, FixedPoint<Tag> increment, RoundingMode mode) noexcept {
    if (!increment.is_positive()) {
        return std::unexpected(ArithmeticError::DivisionByZero);
    }
    return checked_div(value.raw(), increment.raw(), mode)
        .and_then(
            [increment](std::int64_t steps) { return hte::checked_mul(steps, increment.raw()); })
        .transform(&FixedPoint<Tag>::from_raw);
}

}  // namespace hte
