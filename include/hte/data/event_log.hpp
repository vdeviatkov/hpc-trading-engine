#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "hte/core/time.hpp"
#include "hte/events/market_events.hpp"
#include "hte/market/instrument.hpp"

namespace hte {

/// Versioned, append-only binary event log for recorded market data.
///
/// File layout (all integers little-endian):
///
///   Header (64 bytes)
///     0  char[8]  magic "HTEEVLOG"
///     8  u16      format version (kEventLogVersion)
///    10  u16      header size (64)
///    12  u32      reserved (0)
///    16  i64      created_at, UTC ns since epoch
///    24  char[32] source, NUL-padded (e.g. "coinbase")
///    56  u32      reserved (0)
///    60  u32      CRC-32C of bytes [0, 60)
///
///   Records, repeated:
///     u32  payload length
///     u16  record type (RecordType)
///     u16  reserved (0)
///     i64  receive time, UTC ns since epoch
///     ...  payload
///     u32  CRC-32C of everything above (length .. end of payload)
///
/// Every record is independently checksummed, so a reader detects
/// corruption and a truncated tail (e.g. after a crash or power loss) and
/// stops cleanly at the last complete record.
inline constexpr std::array<char, 8> kEventLogMagic{'H', 'T', 'E', 'E', 'V', 'L', 'O', 'G'};
inline constexpr std::uint16_t kEventLogVersion = 1;
inline constexpr std::size_t kEventLogHeaderSize = 64;
inline constexpr std::size_t kRecordFrameSize = 4 + 2 + 2 + 8 + 4;
inline constexpr std::uint32_t kMaxRecordPayload = 64U * 1024U * 1024U;

enum class RecordType : std::uint16_t {
    RawMessage = 1,       ///< Venue message exactly as received (e.g. WebSocket text).
    NormalizedEvent = 2,  ///< Normalized MarketEvent (see event_codec.hpp).
    Instrument = 3,       ///< Instrument definition valid for the rest of the file.
    Annotation = 4,       ///< Session/connectivity event: u16 AnnotationKind + text.
};

enum class AnnotationKind : std::uint16_t {
    SessionStart = 1,
    Connected = 2,
    Disconnected = 3,
    Subscribed = 4,
    SequenceGap = 5,
    Note = 6,
};

[[nodiscard]] std::string_view to_string(RecordType type) noexcept;
[[nodiscard]] std::string_view to_string(AnnotationKind kind) noexcept;

struct EventLogHeader {
    std::uint16_t version{kEventLogVersion};
    Timestamp created_at{};
    std::string source;  ///< At most 32 bytes.
};

/// Buffered writer. Not thread-safe. Write errors (e.g. disk full) are
/// sticky: once a write fails, ok() is false and further writes are refused.
class EventLogWriter {
public:
    [[nodiscard]] static std::expected<EventLogWriter, std::string> create(
        const std::filesystem::path& path, const EventLogHeader& header);

    EventLogWriter(EventLogWriter&&) noexcept = default;
    // Deleted: memberwise move-assignment would free the old stdio buffer
    // before closing the old FILE. Use std::optional<EventLogWriter>::emplace.
    EventLogWriter& operator=(EventLogWriter&&) = delete;
    EventLogWriter(const EventLogWriter&) = delete;
    EventLogWriter& operator=(const EventLogWriter&) = delete;
    ~EventLogWriter();

    bool write_raw(Timestamp receive_time, std::string_view message);
    bool write_event(Timestamp receive_time, const MarketEvent& event);
    bool write_instrument(Timestamp receive_time, const Instrument& instrument);
    bool write_annotation(Timestamp receive_time, AnnotationKind kind, std::string_view text);

    /// Flushes user-space buffers to the OS.
    bool flush();
    /// Flushes and asks the OS to persist to storage (fsync).
    bool sync();
    /// Syncs and closes; returns false if any write failed.
    bool close();

    [[nodiscard]] bool ok() const noexcept { return ok_; }
    [[nodiscard]] std::uint64_t bytes_written() const noexcept { return bytes_written_; }
    [[nodiscard]] std::uint64_t records_written() const noexcept { return records_written_; }
    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

private:
    struct FileCloser {
        void operator()(std::FILE* file) const noexcept;
    };

    EventLogWriter(std::filesystem::path path, std::FILE* file);
    bool write_record(RecordType type, Timestamp receive_time, std::span<const std::byte> payload);

    std::filesystem::path path_;
    // Declared before file_ so it is destroyed after the FILE is closed
    // (fclose flushes through this buffer).
    std::unique_ptr<char[]> buffer_;
    std::unique_ptr<std::FILE, FileCloser> file_;
    std::vector<std::byte> scratch_;
    std::uint64_t bytes_written_{0};
    std::uint64_t records_written_{0};
    bool ok_{true};
};

struct LogRecord {
    RecordType type{};
    Timestamp receive_time{};
    std::span<const std::byte> payload;  ///< Valid until the next read.
};

enum class LogReadStatus : std::uint8_t {
    Ok,             ///< A record was read.
    End,            ///< Clean end of file.
    TruncatedTail,  ///< File ends inside a record (e.g. writer crashed).
    Corrupt,        ///< Checksum mismatch or invalid framing.
};

[[nodiscard]] std::string_view to_string(LogReadStatus status) noexcept;

/// Sequential reader. Not thread-safe.
class EventLogReader {
public:
    [[nodiscard]] static std::expected<EventLogReader, std::string> open(
        const std::filesystem::path& path);

    [[nodiscard]] const EventLogHeader& header() const noexcept { return header_; }

    /// Reads the next record into `record`. After a non-Ok status, reading stops.
    LogReadStatus next(LogRecord& record);

    /// Byte offset of the next record (or of the failure point).
    [[nodiscard]] std::uint64_t offset() const noexcept { return offset_; }

private:
    struct FileCloser {
        void operator()(std::FILE* file) const noexcept;
    };

    EventLogReader(std::FILE* file, EventLogHeader header);

    std::unique_ptr<std::FILE, FileCloser> file_;
    EventLogHeader header_;
    std::vector<std::byte> buffer_;
    std::uint64_t offset_{kEventLogHeaderSize};
    bool done_{false};
};

/// Payload of an Annotation record.
struct Annotation {
    AnnotationKind kind{};
    std::string text;
};

[[nodiscard]] std::expected<Annotation, std::string> decode_annotation(
    std::span<const std::byte> payload);

}  // namespace hte
