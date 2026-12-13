#pragma once

// Builds ITCH 5.0 messages byte by byte from the specification's offset
// tables, independently of the decoder (so tests catch offset mistakes in
// either). Synthetic data only.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace hte::itch::test {

class MessageBuilder {
public:
    MessageBuilder(char type, std::size_t length) : bytes_(length, std::byte{0}) {
        bytes_[0] = static_cast<std::byte>(type);
    }

    MessageBuilder& u16(std::size_t offset, std::uint16_t v) { return put_be(offset, v, 2); }
    MessageBuilder& u32(std::size_t offset, std::uint32_t v) { return put_be(offset, v, 4); }
    MessageBuilder& u48(std::size_t offset, std::uint64_t v) { return put_be(offset, v, 6); }
    MessageBuilder& u64(std::size_t offset, std::uint64_t v) { return put_be(offset, v, 8); }
    MessageBuilder& ch(std::size_t offset, char c) {
        bytes_.at(offset) = static_cast<std::byte>(c);
        return *this;
    }
    /// Left-justified, space-padded alpha field.
    MessageBuilder& alpha(std::size_t offset, std::size_t length, std::string_view text) {
        for (std::size_t i = 0; i < length; ++i) {
            bytes_.at(offset + i) = static_cast<std::byte>(i < text.size() ? text[i] : ' ');
        }
        return *this;
    }
    /// Common header: locate @1, tracking @3, timestamp @5 (6 bytes).
    MessageBuilder& header(std::uint16_t locate, std::uint16_t tracking, std::uint64_t ts) {
        return u16(1, locate).u16(3, tracking).u48(5, ts);
    }

    [[nodiscard]] std::span<const std::byte> bytes() const noexcept { return bytes_; }
    [[nodiscard]] const std::vector<std::byte>& vector() const noexcept { return bytes_; }

private:
    MessageBuilder& put_be(std::size_t offset, std::uint64_t v, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) {
            bytes_.at(offset + i) = static_cast<std::byte>((v >> (8 * (n - 1 - i))) & 0xFFU);
        }
        return *this;
    }

    std::vector<std::byte> bytes_;
};

// Convenience builders for the book-affecting messages (offsets per spec).
inline MessageBuilder add_order(std::uint16_t locate, std::uint64_t ts, std::uint64_t ref,
                                char side, std::uint32_t shares, std::string_view stock,
                                std::uint32_t price) {
    MessageBuilder m{'A', 36};
    m.header(locate, 0, ts)
        .u64(11, ref)
        .ch(19, side)
        .u32(20, shares)
        .alpha(24, 8, stock)
        .u32(32, price);
    return m;
}
inline MessageBuilder executed(std::uint16_t locate, std::uint64_t ts, std::uint64_t ref,
                               std::uint32_t shares, std::uint64_t match) {
    MessageBuilder m{'E', 31};
    m.header(locate, 0, ts).u64(11, ref).u32(19, shares).u64(23, match);
    return m;
}
inline MessageBuilder cancel(std::uint16_t locate, std::uint64_t ts, std::uint64_t ref,
                             std::uint32_t shares) {
    MessageBuilder m{'X', 23};
    m.header(locate, 0, ts).u64(11, ref).u32(19, shares);
    return m;
}
inline MessageBuilder order_delete(std::uint16_t locate, std::uint64_t ts, std::uint64_t ref) {
    MessageBuilder m{'D', 19};
    m.header(locate, 0, ts).u64(11, ref);
    return m;
}
inline MessageBuilder replace(std::uint16_t locate, std::uint64_t ts, std::uint64_t old_ref,
                              std::uint64_t new_ref, std::uint32_t shares, std::uint32_t price) {
    MessageBuilder m{'U', 35};
    m.header(locate, 0, ts).u64(11, old_ref).u64(19, new_ref).u32(27, shares).u32(31, price);
    return m;
}

/// Wraps messages in BinaryFILE framing (2-byte big-endian length prefix).
inline std::vector<std::byte> binary_file(std::span<const MessageBuilder> messages,
                                          bool end_marker) {
    std::vector<std::byte> out;
    for (const MessageBuilder& m : messages) {
        const auto n = m.bytes().size();
        out.push_back(static_cast<std::byte>((n >> 8) & 0xFFU));
        out.push_back(static_cast<std::byte>(n & 0xFFU));
        out.insert(out.end(), m.bytes().begin(), m.bytes().end());
    }
    if (end_marker) {
        out.push_back(std::byte{0});
        out.push_back(std::byte{0});
    }
    return out;
}

}  // namespace hte::itch::test
