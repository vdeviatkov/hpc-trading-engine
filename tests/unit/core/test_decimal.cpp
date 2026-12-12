#include <gtest/gtest.h>

#include <array>
#include <limits>
#include <random>
#include <string>

#include "hte/core/decimal.hpp"

namespace hte {
namespace {

constexpr auto kMax = std::numeric_limits<std::int64_t>::max();
constexpr auto kMin = std::numeric_limits<std::int64_t>::min();

std::int64_t parse9(std::string_view text) {
    return parse_decimal(text, 9).value();
}
DecimalParseError parse9_error(std::string_view text) {
    return parse_decimal(text, 9).error();
}

TEST(ParseDecimal, ValidInputs) {
    EXPECT_EQ(parse9("0"), 0);
    EXPECT_EQ(parse9("-0"), 0);
    EXPECT_EQ(parse9("1"), 1'000'000'000);
    EXPECT_EQ(parse9("+1"), 1'000'000'000);
    EXPECT_EQ(parse9("187.43"), 187'430'000'000);
    EXPECT_EQ(parse9("-187.43"), -187'430'000'000);
    EXPECT_EQ(parse9("0.00012345"), 123'450);
    EXPECT_EQ(parse9("0.000000001"), 1);
    EXPECT_EQ(parse9("00042.500"), 42'500'000'000);
    EXPECT_EQ(parse9("97123.45000000"), 97'123'450'000'000);
}

TEST(ParseDecimal, TrailingZerosBeyondScaleAreAccepted) {
    EXPECT_EQ(parse9("1.50000000000000000000000000000000000000000000"), 1'500'000'000);
    EXPECT_EQ(parse9("0.0000000010"), 1);
}

TEST(ParseDecimal, ExponentNotation) {
    EXPECT_EQ(parse9("1e3"), 1'000'000'000'000);
    EXPECT_EQ(parse9("1.5E-3"), 1'500'000);
    EXPECT_EQ(parse9("1e-9"), 1);
    EXPECT_EQ(parse9("1000e-12"), 1);
    EXPECT_EQ(parse9("-2.5e+2"), -250'000'000'000);
    EXPECT_EQ(parse9("0e64"), 0);
}

TEST(ParseDecimal, ScaleExtremes) {
    EXPECT_EQ(parse9("9223372036.854775807"), kMax);
    EXPECT_EQ(parse9("-9223372036.854775808"), kMin);
    EXPECT_EQ(parse_decimal("9223372036854775807", 0).value(), kMax);
    EXPECT_EQ(parse_decimal("-9223372036854775808", 0).value(), kMin);
    EXPECT_EQ(parse_decimal("9.223372036854775807", 18).value(), kMax);
    EXPECT_EQ(parse_decimal("0.000000000000000001", 18).value(), 1);
}

TEST(ParseDecimal, Overflow) {
    EXPECT_EQ(parse9_error("9223372036.854775808"), DecimalParseError::Overflow);
    EXPECT_EQ(parse9_error("-9223372036.854775809"), DecimalParseError::Overflow);
    EXPECT_EQ(parse9_error("9223372037"), DecimalParseError::Overflow);
    EXPECT_EQ(parse9_error("-9223372037"), DecimalParseError::Overflow);
    EXPECT_EQ(parse_decimal("9223372036854775808", 0).error(), DecimalParseError::Overflow);
    EXPECT_EQ(parse9_error("123456789012345678901234567890123456789"), DecimalParseError::Overflow);
    EXPECT_EQ(parse9_error("1e60"), DecimalParseError::Overflow);
}

TEST(ParseDecimal, PrecisionLoss) {
    EXPECT_EQ(parse9_error("0.0000000001"), DecimalParseError::PrecisionLoss);
    EXPECT_EQ(parse9_error("1.0000000005"), DecimalParseError::PrecisionLoss);
    EXPECT_EQ(parse9_error("1e-10"), DecimalParseError::PrecisionLoss);
    EXPECT_EQ(parse_decimal("0.5", 0).error(), DecimalParseError::PrecisionLoss);
}

TEST(ParseDecimal, InvalidSyntax) {
    EXPECT_EQ(parse9_error(""), DecimalParseError::Empty);
    for (const char* text : {"-", "+", ".", ".5", "5.", "1.2.3", "abc", "1a", " 1", "1 ", "1,000",
                             "--1", "1e", "1e+", "e5", "0x10", "inf", "nan", "1_000"}) {
        SCOPED_TRACE(text);
        EXPECT_EQ(parse9_error(text), DecimalParseError::InvalidSyntax);
    }
}

TEST(ParseDecimal, ExponentOutOfRange) {
    EXPECT_EQ(parse9_error("1e65"), DecimalParseError::ExponentOutOfRange);
    EXPECT_EQ(parse9_error("1e-1000"), DecimalParseError::ExponentOutOfRange);
}

TEST(ParseDecimal, ParseFixedProducesTypedValues) {
    EXPECT_EQ(parse_fixed<Price>("187.43").value(), Price::from_raw(187'430'000'000));
    EXPECT_EQ(parse_fixed<Quantity>("0.5").value(), Quantity::from_raw(500'000'000));
    EXPECT_FALSE(parse_fixed<Amount>("x").has_value());
}

TEST(FormatDecimal, TrimsTrailingZeros) {
    EXPECT_EQ(format_decimal(187'430'000'000, 9), "187.43");
    EXPECT_EQ(format_decimal(100'000'000'000, 9), "100");
    EXPECT_EQ(format_decimal(0, 9), "0");
    EXPECT_EQ(format_decimal(1, 9), "0.000000001");
    EXPECT_EQ(format_decimal(-500'000'000, 9), "-0.5");
    EXPECT_EQ(format_decimal(123'450, 9), "0.00012345");
}

TEST(FormatDecimal, MinFractionDigits) {
    EXPECT_EQ(format_decimal(100'000'000'000, 9, 2), "100.00");
    EXPECT_EQ(format_decimal(187'400'000'000, 9, 2), "187.40");
    EXPECT_EQ(format_decimal(187'435'000'000, 9, 2), "187.435");
    EXPECT_EQ(format_decimal(0, 9, 9), "0.000000000");
}

TEST(FormatDecimal, Extremes) {
    EXPECT_EQ(format_decimal(kMax, 9), "9223372036.854775807");
    EXPECT_EQ(format_decimal(kMin, 9), "-9223372036.854775808");
    EXPECT_EQ(format_decimal(kMin, 0), "-9223372036854775808");
    EXPECT_EQ(format_decimal(kMin, 18), "-9.223372036854775808");
}

TEST(FormatDecimal, BufferTooSmallReturnsZero) {
    std::array<char, 3> small{};
    EXPECT_EQ(format_decimal(small, 187'430'000'000, 9), 0U);
    std::array<char, kMaxFormattedDecimalLength> big{};
    EXPECT_EQ(format_decimal(big, 187'430'000'000, 9), 6U);
}

TEST(FormatDecimal, ToStringForFixedPoint) {
    EXPECT_EQ(to_string(Price::from_raw(187'430'000'000)), "187.43");
    EXPECT_EQ(to_string(Amount::from_raw(-1'000'000'000), 2), "-1.00");
}

TEST(Decimal, RandomizedRoundTrip) {
    std::mt19937_64 rng{1234};
    std::uniform_int_distribution<std::int64_t> dist(kMin, kMax);
    std::uniform_int_distribution<int> decimals_dist(0, kMaxDecimalPlaces);
    for (int i = 0; i < 200'000; ++i) {
        const std::int64_t value = (i % 4 == 0) ? dist(rng) % 1'000'000'000'000 : dist(rng);
        const int decimals = decimals_dist(rng);
        const std::string text = format_decimal(value, decimals);
        const auto parsed = parse_decimal(text, decimals);
        ASSERT_TRUE(parsed.has_value()) << text << " decimals=" << decimals;
        ASSERT_EQ(parsed.value(), value) << text << " decimals=" << decimals;
    }
}

}  // namespace
}  // namespace hte
