#include <gtest/gtest.h>

#include <limits>
#include <type_traits>

#include "hte/core/fixed_point.hpp"

namespace hte {
namespace {

static_assert(!std::is_convertible_v<Price, Quantity>);
static_assert(!std::is_convertible_v<Quantity, Amount>);
static_assert(!std::is_convertible_v<std::int64_t, Price>);
static_assert(!std::is_constructible_v<Price, std::int64_t>);  // only via from_raw/from_units

constexpr auto kMaxRaw = std::numeric_limits<std::int64_t>::max();
constexpr auto kMinRaw = std::numeric_limits<std::int64_t>::min();

constexpr Price price(std::int64_t raw) {
    return Price::from_raw(raw);
}
constexpr Quantity qty(std::int64_t raw) {
    return Quantity::from_raw(raw);
}

TEST(FixedPoint, ScaleIsNanoUnits) {
    static_assert(Price::kScale == 1'000'000'000);
    EXPECT_EQ(Price::from_units(5).value().raw(), 5'000'000'000);
    EXPECT_EQ(Price::from_units(-3).value().raw(), -3'000'000'000);
}

TEST(FixedPoint, FromUnitsOverflow) {
    EXPECT_EQ(Price::from_units(10'000'000'000).error(), ArithmeticError::Overflow);
}

TEST(FixedPoint, DefaultIsZero) {
    constexpr Price p;
    EXPECT_TRUE(p.is_zero());
    EXPECT_EQ(p, Price::zero());
}

TEST(FixedPoint, ArithmeticAndComparison) {
    constexpr Price a = price(1'500'000'000);
    constexpr Price b = price(250'000'000);
    static_assert(a + b == price(1'750'000'000));
    static_assert(a - b == price(1'250'000'000));
    static_assert(-a == price(-1'500'000'000));
    static_assert(b < a);

    Price c = a;
    c += b;
    c -= price(1);
    EXPECT_EQ(c.raw(), 1'749'999'999);
    EXPECT_TRUE(c.is_positive());
    EXPECT_TRUE((-c).is_negative());
}

TEST(FixedPoint, CheckedOperationsReportOverflow) {
    EXPECT_EQ(price(kMaxRaw).checked_add(price(1)).error(), ArithmeticError::Overflow);
    EXPECT_EQ(price(kMinRaw).checked_sub(price(1)).error(), ArithmeticError::Overflow);
    EXPECT_EQ(price(kMinRaw).checked_negate().error(), ArithmeticError::Overflow);
    EXPECT_EQ(qty(kMaxRaw / 2 + 1).checked_mul(2).error(), ArithmeticError::Overflow);
    EXPECT_EQ(qty(3).checked_mul(4).value(), qty(12));
    EXPECT_EQ(price(10).checked_add(price(5)).value(), price(15));
}

TEST(FixedPointDeathTest, OperatorOverflowAborts) {
    EXPECT_DEATH(
        {
            volatile std::int64_t raw = kMaxRaw;
            [[maybe_unused]] auto r = price(raw) + price(1);
        },
        "fixed-point overflow");
    EXPECT_DEATH(
        {
            volatile std::int64_t raw = kMinRaw;
            [[maybe_unused]] auto r = -price(raw);
        },
        "fixed-point overflow");
}

TEST(FixedPoint, ToDoubleIsApproximate) {
    EXPECT_DOUBLE_EQ(price(187'430'000'000).to_double(), 187.43);
}

TEST(Notional, ExactProduct) {
    // 187.43 * 10 = 1874.30
    const auto n = notional(price(187'430'000'000), qty(10'000'000'000), RoundingMode::HalfEven);
    EXPECT_EQ(n.value().raw(), 1'874'300'000'000);
}

TEST(Notional, FractionalCrypto) {
    // exact: 97123.45 USD * 0.00012345 BTC = 11.9898899025 USD
    const Price p = price(97'123'450'000'000);
    const Quantity q = qty(123'450);
    EXPECT_EQ(notional(p, q, RoundingMode::TowardZero).value().raw(), 11'989'889'902);
    EXPECT_EQ(notional(p, q, RoundingMode::Up).value().raw(), 11'989'889'903);
    EXPECT_EQ(notional(p, q, RoundingMode::HalfEven).value().raw(), 11'989'889'902);
}

TEST(Notional, RoundingAppliedToSubNanoRemainder) {
    // 0.000000001 * 0.5 = 0.0000000005 -> half-even rounds to 0, Up to 1e-9.
    EXPECT_EQ(notional(price(1), qty(500'000'000), RoundingMode::HalfEven).value().raw(), 0);
    EXPECT_EQ(notional(price(1), qty(500'000'000), RoundingMode::Up).value().raw(), 1);
    EXPECT_EQ(notional(price(3), qty(500'000'000), RoundingMode::HalfEven).value().raw(), 2);
}

TEST(Notional, NegativeQuantity) {
    const auto n = notional(price(2'000'000'000), qty(-3'000'000'000), RoundingMode::HalfEven);
    EXPECT_EQ(n.value().raw(), -6'000'000'000);
}

TEST(Notional, IntermediateDoesNotOverflowButResultCan) {
    // 1e9 units * 1e9 units would overflow int64 raw product, but the
    // 128-bit intermediate handles it and the final 1e18 > 9.2e9 overflows.
    EXPECT_EQ(notional(price(kMaxRaw), qty(kMaxRaw), RoundingMode::HalfEven).error(),
              ArithmeticError::Overflow);
    // 1,000,000 * 1,000 = 1e9 fits.
    const auto ok = notional(Price::from_units(1'000'000).value(),
                             Quantity::from_units(1'000).value(), RoundingMode::HalfEven);
    EXPECT_EQ(ok.value(), Amount::from_units(1'000'000'000).value());
}

TEST(Increment, IsMultipleOf) {
    const Price tick = price(10'000'000);  // 0.01
    EXPECT_TRUE(is_multiple_of(price(187'430'000'000), tick));
    EXPECT_FALSE(is_multiple_of(price(187'435'000'000), tick));
    EXPECT_TRUE(is_multiple_of(price(-20'000'000), tick));
    EXPECT_FALSE(is_multiple_of(price(10'000'000), price(0)));
}

TEST(Increment, RoundToIncrement) {
    const Price tick = price(10'000'000);            // 0.01
    const Price raw_price = price(187'435'000'000);  // 187.435
    EXPECT_EQ(round_to_increment(raw_price, tick, RoundingMode::Down).value(),
              price(187'430'000'000));
    EXPECT_EQ(round_to_increment(raw_price, tick, RoundingMode::Up).value(),
              price(187'440'000'000));
    // 187.435 is exactly half-way: half-even -> 187.44 (18744 is even).
    EXPECT_EQ(round_to_increment(raw_price, tick, RoundingMode::HalfEven).value(),
              price(187'440'000'000));
    EXPECT_EQ(round_to_increment(raw_price, price(0), RoundingMode::Down).error(),
              ArithmeticError::DivisionByZero);
}

}  // namespace
}  // namespace hte
