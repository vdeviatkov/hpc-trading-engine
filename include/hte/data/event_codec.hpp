#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "hte/events/market_events.hpp"
#include "hte/market/instrument.hpp"

namespace hte {

/// Explicit little-endian binary encoding of normalized events and instrument
/// definitions for the event log. Field-by-field (no struct memcpy), so the
/// format is independent of compiler padding and struct layout. Any change
/// to an encoding requires bumping kEventLogVersion.
static_assert(std::endian::native == std::endian::little,
              "event encoding assumes a little-endian host");

enum class CodecError : std::uint8_t {
    Truncated,      ///< Payload ended before the encoding was complete.
    UnknownType,    ///< Unknown event type tag.
    InvalidValue,   ///< Enum out of range or string too long.
    TrailingBytes,  ///< Bytes left over after decoding.
};

[[nodiscard]] std::string_view to_string(CodecError error) noexcept;

/// Appends little-endian primitives to a byte buffer.
class ByteWriter {
public:
    explicit ByteWriter(std::vector<std::byte>& out) noexcept : out_{out} {}

    template <typename T>
        requires std::is_integral_v<T>
    void put(T value) {
        const std::size_t offset = out_.size();
        out_.resize(offset + sizeof(T));
        std::memcpy(out_.data() + offset, &value, sizeof(T));
    }
    /// Length-prefixed (u16) string; caller guarantees size <= 65535.
    void put_string(std::string_view text);

private:
    std::vector<std::byte>& out_;
};

/// Reads little-endian primitives; sticky failure flag on underflow.
class ByteReader {
public:
    explicit ByteReader(std::span<const std::byte> data) noexcept : data_{data} {}

    template <typename T>
        requires std::is_integral_v<T>
    T get() noexcept {
        T value{};
        if (pos_ + sizeof(T) > data_.size()) {
            ok_ = false;
            pos_ = data_.size();
            return value;
        }
        std::memcpy(&value, data_.data() + pos_, sizeof(T));
        pos_ += sizeof(T);
        return value;
    }
    std::string get_string();

    [[nodiscard]] bool ok() const noexcept { return ok_; }
    [[nodiscard]] bool at_end() const noexcept { return pos_ == data_.size(); }

private:
    std::span<const std::byte> data_;
    std::size_t pos_{0};
    bool ok_{true};
};

void encode_market_event(const MarketEvent& event, std::vector<std::byte>& out);
[[nodiscard]] std::expected<MarketEvent, CodecError> decode_market_event(
    std::span<const std::byte> payload);

void encode_instrument(const Instrument& instrument, std::vector<std::byte>& out);
[[nodiscard]] std::expected<Instrument, CodecError> decode_instrument(
    std::span<const std::byte> payload);

}  // namespace hte
