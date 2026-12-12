#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <random>

#include "hte/core/checked.hpp"

namespace hte {
namespace {

constexpr auto kMax = std::numeric_limits<std::int64_t>::max();
constexpr auto kMin = std::numeric_limits<std::int64_t>::min();

TEST(Checked, AddSubMulDetectOverflow) {
    EXPECT_EQ(checked_add<std::int64_t>(2, 3).value(), 5);
    EXPECT_EQ(checked_add<std::int64_t>(kMax, 1).error(), ArithmeticError::Overflow);
    EXPECT_EQ(checked_sub<std::int64_t>(kMin, 1).error(), ArithmeticError::Overflow);
    EXPECT_EQ(checked_mul<std::int64_t>(kMax / 2 + 1, 2).error(), ArithmeticError::Overflow);
    EXPECT_EQ(checked_mul<std::int64_t>(-4, 5).value(), -20);
}

TEST(Checked, UsableInConstantExpressions) {
    static_assert(checked_add<std::int64_t>(1, 2).value() == 3);
    static_assert(!checked_add<std::int64_t>(kMax, 1).has_value());
    static_assert(checked_div<std::int64_t>(7, 2, RoundingMode::HalfEven).value() == 4);
}

TEST(Checked, DivisionByZero) {
    EXPECT_EQ(checked_div<std::int64_t>(1, 0, RoundingMode::TowardZero).error(),
              ArithmeticError::DivisionByZero);
}

TEST(Checked, MinDividedByMinusOneOverflows) {
    EXPECT_EQ(checked_div<std::int64_t>(kMin, -1, RoundingMode::TowardZero).error(),
              ArithmeticError::Overflow);
    EXPECT_EQ(checked_div<std::int64_t>(5, -1, RoundingMode::TowardZero).value(), -5);
}

struct RoundingCase {
    std::int64_t numerator;
    std::int64_t denominator;
    std::int64_t toward_zero;
    std::int64_t down;
    std::int64_t up;
    std::int64_t half_even;
};

TEST(Checked, RoundingModes) {
    const RoundingCase cases[] = {
        // n,  d, trunc, floor, ceil, half-even
        {7, 2, 3, 3, 4, 4},       // 3.5  -> even is 4
        {5, 2, 2, 2, 3, 2},       // 2.5  -> even is 2
        {-7, 2, -3, -4, -3, -4},  // -3.5 -> even is -4
        {-5, 2, -2, -3, -2, -2},  // -2.5 -> even is -2
        {7, 3, 2, 2, 3, 2},       // 2.33
        {8, 3, 2, 2, 3, 3},       // 2.67
        {-8, 3, -2, -3, -2, -3},  // -2.67
        {8, -3, -2, -3, -2, -3},  // -2.67 (negative denominator)
        {-8, -3, 2, 2, 3, 3},     // 2.67 (both negative)
        {6, 3, 2, 2, 2, 2},       // exact
        {1, kMin, 0, -1, 0, 0},   // tiny negative: |den| = 2^63
    };
    for (const auto& c : cases) {
        SCOPED_TRACE(testing::Message() << c.numerator << " / " << c.denominator);
        EXPECT_EQ(checked_div(c.numerator, c.denominator, RoundingMode::TowardZero).value(),
                  c.toward_zero);
        EXPECT_EQ(checked_div(c.numerator, c.denominator, RoundingMode::Down).value(), c.down);
        EXPECT_EQ(checked_div(c.numerator, c.denominator, RoundingMode::Up).value(), c.up);
        EXPECT_EQ(checked_div(c.numerator, c.denominator, RoundingMode::HalfEven).value(),
                  c.half_even);
    }
}

TEST(Checked, RandomizedRoundingInvariants) {
    std::mt19937_64 rng{42};
    std::uniform_int_distribution<std::int64_t> num_dist(-1'000'000'000'000, 1'000'000'000'000);
    std::uniform_int_distribution<std::int64_t> den_dist(-1'000'000, 1'000'000);
    for (int i = 0; i < 100'000; ++i) {
        const std::int64_t n = num_dist(rng);
        std::int64_t d = den_dist(rng);
        if (d == 0) {
            d = 1;
        }
        const auto down = checked_div(n, d, RoundingMode::Down).value();
        const auto up = checked_div(n, d, RoundingMode::Up).value();
        const auto half_even = checked_div(n, d, RoundingMode::HalfEven).value();
        // floor(n/d) * d <= n  (in the direction of the denominator's sign)
        const int128_t lo = static_cast<int128_t>(down) * d;
        const int128_t hi = static_cast<int128_t>(up) * d;
        if (d > 0) {
            ASSERT_LE(lo, n);
            ASSERT_GE(hi, n);
        } else {
            ASSERT_GE(lo, n);
            ASSERT_LE(hi, n);
        }
        ASSERT_LE(up - down, 1);
        ASSERT_TRUE(half_even == down || half_even == up);
    }
}

TEST(Checked, NarrowToInt64) {
    EXPECT_EQ(narrow_to_int64(static_cast<int128_t>(kMax)).value(), kMax);
    EXPECT_EQ(narrow_to_int64(static_cast<int128_t>(kMin)).value(), kMin);
    EXPECT_FALSE(narrow_to_int64(static_cast<int128_t>(kMax) + 1).has_value());
    EXPECT_FALSE(narrow_to_int64(static_cast<int128_t>(kMin) - 1).has_value());
}

}  // namespace
}  // namespace hte
