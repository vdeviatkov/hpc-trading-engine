#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <type_traits>

namespace hte {

/// 64-bit FNV-1a hash for determinism checks (output fingerprints), not for
/// hash tables or security. Byte-oriented and platform-independent as long
/// as callers feed values in a fixed byte representation.
class Fnv1a64 {
public:
    static constexpr std::uint64_t kOffsetBasis = 0xcbf29ce484222325ULL;
    static constexpr std::uint64_t kPrime = 0x100000001b3ULL;

    void update(std::span<const std::byte> bytes) noexcept {
        for (const std::byte b : bytes) {
            state_ = (state_ ^ static_cast<std::uint64_t>(b)) * kPrime;
        }
    }

    /// Hashes an integer's little-endian bytes (fixed width, any host).
    template <typename T>
        requires std::is_integral_v<T>
    void update_integer(T value) noexcept {
        auto v = static_cast<std::make_unsigned_t<T>>(value);
        for (std::size_t i = 0; i < sizeof(T); ++i) {
            state_ = (state_ ^ static_cast<std::uint64_t>(v & 0xFFU)) * kPrime;
            if constexpr (sizeof(T) > 1) {
                v = static_cast<std::make_unsigned_t<T>>(v >> 8);
            }
        }
    }

    [[nodiscard]] std::uint64_t value() const noexcept { return state_; }

private:
    std::uint64_t state_{kOffsetBasis};
};

}  // namespace hte
