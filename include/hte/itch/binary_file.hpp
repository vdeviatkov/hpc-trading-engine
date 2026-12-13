#pragma once

// Nasdaq BinaryFILE framing (version 1.00), the format of historical ITCH
// files: each message is a 2-byte big-endian payload length followed by the
// payload. A zero-length message marks the end of the session; a file that
// does not end with one is incomplete.
//
// Source:
// https://m.nasdaqtrader.com/content/technicalSupport/specifications/dataproducts/binaryfile.pdf

#include <cstddef>
#include <cstdint>
#include <span>

#include "hte/itch/itch_messages.hpp"

namespace hte::itch {

enum class FrameStatus : std::uint8_t {
    Message,       ///< `payload` holds the next message.
    EndOfSession,  ///< Zero-length end-of-session marker reached.
    EndOfData,     ///< Buffer exhausted without an end-of-session marker.
    Truncated,     ///< Buffer ends inside a frame.
};

/// Zero-copy iterator over BinaryFILE frames in a contiguous buffer
/// (typically a memory-mapped file).
class BinaryFileReader {
public:
    explicit BinaryFileReader(std::span<const std::byte> data) noexcept : data_{data} {}

    FrameStatus next(std::span<const std::byte>& payload) noexcept {
        if (pos_ == data_.size()) {
            return FrameStatus::EndOfData;
        }
        if (pos_ + 2 > data_.size()) {
            return FrameStatus::Truncated;
        }
        const std::size_t length = read_u16(data_.data() + pos_);
        if (length == 0) {
            pos_ += 2;
            return FrameStatus::EndOfSession;
        }
        if (pos_ + 2 + length > data_.size()) {
            return FrameStatus::Truncated;
        }
        payload = data_.subspan(pos_ + 2, length);
        pos_ += 2 + length;
        return FrameStatus::Message;
    }

    [[nodiscard]] std::size_t offset() const noexcept { return pos_; }

private:
    std::span<const std::byte> data_;
    std::size_t pos_{0};
};

}  // namespace hte::itch
