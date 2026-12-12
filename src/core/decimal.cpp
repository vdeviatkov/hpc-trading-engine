#include "hte/core/decimal.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <charconv>

#include "hte/core/checked.hpp"

namespace hte {

namespace {

constexpr bool is_digit(char c) noexcept {
    return c >= '0' && c <= '9';
}

constexpr int digit_value(char c) noexcept {
    return c - '0';
}

// 10^38 < 2^127 - 1 < 10^39, so up to 38 significant digits fit in uint128.
constexpr int kMaxSignificantDigits = 38;
// Bounds the exponent so all scale shifts stay small and loops are bounded.
constexpr std::int64_t kMaxExponentMagnitude = 64;

constexpr std::array<std::uint64_t, 20> kPow10 = [] {
    std::array<std::uint64_t, 20> table{};
    std::uint64_t value = 1;
    for (auto& entry : table) {
        entry = value;
        value *= 10;
    }
    return table;
}();

}  // namespace

std::string_view to_string(DecimalParseError error) noexcept {
    switch (error) {
        case DecimalParseError::Empty:
            return "empty input";
        case DecimalParseError::InvalidSyntax:
            return "invalid decimal syntax";
        case DecimalParseError::PrecisionLoss:
            return "precision loss";
        case DecimalParseError::Overflow:
            return "overflow";
        case DecimalParseError::ExponentOutOfRange:
            return "exponent out of range";
    }
    return "unknown";
}

std::expected<std::int64_t, DecimalParseError> parse_decimal(std::string_view text,
                                                             int decimals) noexcept {
    assert(decimals >= 0 && decimals <= kMaxDecimalPlaces);
    if (text.empty()) {
        return std::unexpected(DecimalParseError::Empty);
    }

    std::size_t pos = 0;
    const std::size_t size = text.size();

    bool negative = false;
    if (text[pos] == '+' || text[pos] == '-') {
        negative = text[pos] == '-';
        ++pos;
    }

    const std::size_t int_begin = pos;
    while (pos < size && is_digit(text[pos])) {
        ++pos;
    }
    const std::size_t int_end = pos;
    if (int_end == int_begin) {
        return std::unexpected(DecimalParseError::InvalidSyntax);
    }

    std::size_t frac_begin = pos;
    std::size_t frac_end = pos;
    if (pos < size && text[pos] == '.') {
        ++pos;
        frac_begin = pos;
        while (pos < size && is_digit(text[pos])) {
            ++pos;
        }
        frac_end = pos;
        if (frac_end == frac_begin) {
            return std::unexpected(DecimalParseError::InvalidSyntax);
        }
    }

    std::int64_t exponent = 0;
    if (pos < size && (text[pos] == 'e' || text[pos] == 'E')) {
        ++pos;
        bool exponent_negative = false;
        if (pos < size && (text[pos] == '+' || text[pos] == '-')) {
            exponent_negative = text[pos] == '-';
            ++pos;
        }
        const std::size_t exp_begin = pos;
        while (pos < size && is_digit(text[pos])) {
            exponent = exponent * 10 + digit_value(text[pos]);
            if (exponent > kMaxExponentMagnitude) {
                return std::unexpected(DecimalParseError::ExponentOutOfRange);
            }
            ++pos;
        }
        if (pos == exp_begin) {
            return std::unexpected(DecimalParseError::InvalidSyntax);
        }
        if (exponent_negative) {
            exponent = -exponent;
        }
    }

    if (pos != size) {
        return std::unexpected(DecimalParseError::InvalidSyntax);
    }

    // Trailing fractional zeros carry no information.
    while (frac_end > frac_begin && text[frac_end - 1] == '0') {
        --frac_end;
    }

    // Accumulate all significant digits into a 128-bit mantissa.
    uint128_t mantissa = 0;
    int significant_digits = 0;
    const auto accumulate = [&](std::size_t begin, std::size_t end) {
        for (std::size_t i = begin; i < end; ++i) {
            if (mantissa == 0 && text[i] == '0') {
                continue;  // leading zero
            }
            if (++significant_digits > kMaxSignificantDigits) {
                return false;
            }
            mantissa = mantissa * 10 + static_cast<uint128_t>(digit_value(text[i]));
        }
        return true;
    };
    if (!accumulate(int_begin, int_end) || !accumulate(frac_begin, frac_end)) {
        return std::unexpected(DecimalParseError::Overflow);
    }

    // value = mantissa * 10^shift
    const std::int64_t shift =
        decimals - static_cast<std::int64_t>(frac_end - frac_begin) + exponent;

    if (shift >= 0) {
        constexpr uint128_t kLimit = static_cast<uint128_t>(INT64_MAX) + 1;
        for (std::int64_t i = 0; i < shift && mantissa != 0; ++i) {
            mantissa *= 10;
            if (mantissa > kLimit) {
                return std::unexpected(DecimalParseError::Overflow);
            }
        }
    } else {
        for (std::int64_t i = 0; i < -shift && mantissa != 0; ++i) {
            if (mantissa % 10 != 0) {
                return std::unexpected(DecimalParseError::PrecisionLoss);
            }
            mantissa /= 10;
        }
    }

    // |INT64_MIN| = INT64_MAX + 1 is representable only for negative values.
    const auto max_magnitude = static_cast<uint128_t>(INT64_MAX) + (negative ? 1U : 0U);
    if (mantissa > max_magnitude) {
        return std::unexpected(DecimalParseError::Overflow);
    }
    if (negative) {
        return static_cast<std::int64_t>(uint128_t{0} - mantissa);
    }
    return static_cast<std::int64_t>(mantissa);
}

std::size_t format_decimal(std::span<char> out, std::int64_t scaled, int decimals,
                           int min_fraction_digits) noexcept {
    assert(decimals >= 0 && decimals <= kMaxDecimalPlaces);
    assert(min_fraction_digits >= 0 && min_fraction_digits <= decimals);

    std::array<char, kMaxFormattedDecimalLength> buffer{};
    char* cursor = buffer.data();
    char* const end = buffer.data() + buffer.size();

    // Unsigned magnitude handles INT64_MIN without overflow.
    const std::uint64_t magnitude = scaled < 0
                                        ? std::uint64_t{0} - static_cast<std::uint64_t>(scaled)
                                        : static_cast<std::uint64_t>(scaled);
    const std::uint64_t divisor = kPow10[static_cast<std::size_t>(decimals)];
    const std::uint64_t integer_part = magnitude / divisor;
    std::uint64_t fraction_part = magnitude % divisor;

    if (scaled < 0) {
        *cursor++ = '-';
    }
    cursor = std::to_chars(cursor, end, integer_part).ptr;

    // Trim trailing zeros, keeping at least min_fraction_digits.
    int fraction_digits = decimals;
    while (fraction_digits > min_fraction_digits && fraction_part % 10 == 0) {
        fraction_part /= 10;
        --fraction_digits;
    }
    if (fraction_digits > 0) {
        *cursor++ = '.';
        for (int i = fraction_digits - 1; i >= 0; --i) {
            cursor[i] = static_cast<char>('0' + fraction_part % 10);
            fraction_part /= 10;
        }
        cursor += fraction_digits;
    }

    const auto length = static_cast<std::size_t>(cursor - buffer.data());
    if (length > out.size()) {
        return 0;
    }
    std::copy_n(buffer.data(), length, out.data());
    return length;
}

std::string format_decimal(std::int64_t scaled, int decimals, int min_fraction_digits) {
    std::array<char, kMaxFormattedDecimalLength> buffer{};
    const std::size_t length = format_decimal(buffer, scaled, decimals, min_fraction_digits);
    return std::string(buffer.data(), length);
}

}  // namespace hte
