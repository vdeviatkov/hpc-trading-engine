#pragma once

#include <concepts>
#include <cstdint>
#include <expected>
#include <string_view>
#include <type_traits>

namespace hte {

/// Signed 128-bit integer used for intermediate products of 64-bit
/// fixed-point values. `__extension__` silences -Wpedantic on GCC.
__extension__ using int128_t = __int128;
__extension__ using uint128_t = unsigned __int128;

enum class ArithmeticError : std::uint8_t {
    Overflow,
    DivisionByZero,
};

[[nodiscard]] constexpr std::string_view to_string(ArithmeticError error) noexcept {
    switch (error) {
        case ArithmeticError::Overflow:
            return "overflow";
        case ArithmeticError::DivisionByZero:
            return "division by zero";
    }
    return "unknown";
}

/// Rounding policy for operations whose exact result is not representable.
enum class RoundingMode : std::uint8_t {
    TowardZero,  ///< Truncate.
    Down,        ///< Toward negative infinity (floor).
    Up,          ///< Toward positive infinity (ceil).
    HalfEven,    ///< Round half to even (banker's rounding).
};

template <typename T>
concept CheckedInteger = std::same_as<T, std::int64_t> || std::same_as<T, int128_t>;

template <CheckedInteger T>
[[nodiscard]] constexpr std::expected<T, ArithmeticError> checked_add(T a, T b) noexcept {
    T result{};
    if (__builtin_add_overflow(a, b, &result)) {
        return std::unexpected(ArithmeticError::Overflow);
    }
    return result;
}

template <CheckedInteger T>
[[nodiscard]] constexpr std::expected<T, ArithmeticError> checked_sub(T a, T b) noexcept {
    T result{};
    if (__builtin_sub_overflow(a, b, &result)) {
        return std::unexpected(ArithmeticError::Overflow);
    }
    return result;
}

template <CheckedInteger T>
[[nodiscard]] constexpr std::expected<T, ArithmeticError> checked_mul(T a, T b) noexcept {
    T result{};
    if (__builtin_mul_overflow(a, b, &result)) {
        return std::unexpected(ArithmeticError::Overflow);
    }
    return result;
}

/// Divides `numerator` by `denominator` with the given rounding mode.
/// Fails on division by zero and on the single overflowing case MIN / -1.
template <CheckedInteger T>
[[nodiscard]] constexpr std::expected<T, ArithmeticError> checked_div(T numerator, T denominator,
                                                                      RoundingMode mode) noexcept {
    if (denominator == 0) {
        return std::unexpected(ArithmeticError::DivisionByZero);
    }
    if (denominator == -1) {
        T result{};
        if (__builtin_sub_overflow(T{0}, numerator, &result)) {
            return std::unexpected(ArithmeticError::Overflow);
        }
        return result;
    }

    const T quotient = numerator / denominator;  // truncates toward zero
    const T remainder = numerator % denominator;
    if (remainder == 0) {
        return quotient;
    }

    // Sign of the exact (non-integer) result.
    const bool negative = (numerator < 0) != (denominator < 0);
    switch (mode) {
        case RoundingMode::TowardZero:
            return quotient;
        case RoundingMode::Down:
            return negative ? quotient - 1 : quotient;
        case RoundingMode::Up:
            return negative ? quotient : quotient + 1;
        case RoundingMode::HalfEven: {
            // Compare |remainder| with |denominator| - |remainder| in the
            // unsigned domain, which also handles denominator == MIN.
            using U = std::conditional_t<std::same_as<T, std::int64_t>, std::uint64_t, uint128_t>;
            const auto abs_u = [](T v) {
                return v < 0 ? U{0} - static_cast<U>(v) : static_cast<U>(v);
            };
            const U abs_rem = abs_u(remainder);
            const U distance_to_next = abs_u(denominator) - abs_rem;
            const T away = negative ? quotient - 1 : quotient + 1;
            if (abs_rem > distance_to_next) {
                return away;
            }
            if (abs_rem < distance_to_next) {
                return quotient;
            }
            return (quotient % 2 == 0) ? quotient : away;
        }
    }
    return quotient;
}

/// Narrows a 128-bit value to 64 bits, failing if it does not fit.
[[nodiscard]] constexpr std::expected<std::int64_t, ArithmeticError> narrow_to_int64(
    int128_t value) noexcept {
    constexpr auto kMin = static_cast<int128_t>(INT64_MIN);
    constexpr auto kMax = static_cast<int128_t>(INT64_MAX);
    if (value < kMin || value > kMax) {
        return std::unexpected(ArithmeticError::Overflow);
    }
    return static_cast<std::int64_t>(value);
}

}  // namespace hte
