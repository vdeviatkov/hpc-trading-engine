#include "hte/data/event_log.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>

#include "hte/data/crc32c.hpp"
#include "hte/data/event_codec.hpp"

#if defined(__unix__) || defined(__APPLE__)
#include <unistd.h>
#endif

namespace hte {

namespace {

constexpr std::size_t kStdioBufferSize = 1U << 20;

template <typename T>
void store(std::byte* out, T value) noexcept {
    std::memcpy(out, &value, sizeof(T));
}

template <typename T>
T load(const std::byte* in) noexcept {
    T value{};
    std::memcpy(&value, in, sizeof(T));
    return value;
}

std::string errno_message(std::string_view what) {
    return std::string{what} + ": " + std::strerror(errno);
}

}  // namespace

std::string_view to_string(RecordType type) noexcept {
    switch (type) {
        case RecordType::RawMessage:
            return "raw_message";
        case RecordType::NormalizedEvent:
            return "normalized_event";
        case RecordType::Instrument:
            return "instrument";
        case RecordType::Annotation:
            return "annotation";
    }
    return "unknown";
}

std::string_view to_string(AnnotationKind kind) noexcept {
    switch (kind) {
        case AnnotationKind::SessionStart:
            return "session_start";
        case AnnotationKind::Connected:
            return "connected";
        case AnnotationKind::Disconnected:
            return "disconnected";
        case AnnotationKind::Subscribed:
            return "subscribed";
        case AnnotationKind::SequenceGap:
            return "sequence_gap";
        case AnnotationKind::Note:
            return "note";
    }
    return "unknown";
}

std::string_view to_string(LogReadStatus status) noexcept {
    switch (status) {
        case LogReadStatus::Ok:
            return "ok";
        case LogReadStatus::End:
            return "end";
        case LogReadStatus::TruncatedTail:
            return "truncated_tail";
        case LogReadStatus::Corrupt:
            return "corrupt";
    }
    return "unknown";
}

// -- Writer -------------------------------------------------------------------

void EventLogWriter::FileCloser::operator()(std::FILE* file) const noexcept {
    if (file != nullptr) {
        std::fclose(file);
    }
}

EventLogWriter::EventLogWriter(std::filesystem::path path, std::FILE* file)
    : path_{std::move(path)}, buffer_{std::make_unique<char[]>(kStdioBufferSize)}, file_{file} {
    std::setvbuf(file_.get(), buffer_.get(), _IOFBF, kStdioBufferSize);
    scratch_.reserve(4096);
}

EventLogWriter::~EventLogWriter() {
    if (file_) {
        close();
    }
}

std::expected<EventLogWriter, std::string> EventLogWriter::create(const std::filesystem::path& path,
                                                                  const EventLogHeader& header) {
    if (header.source.size() > 32) {
        return std::unexpected(std::string{"source name longer than 32 bytes"});
    }
    // "x": fail if the file exists; never overwrite recorded data.
    std::FILE* file = std::fopen(path.c_str(), "wbx");
    if (file == nullptr) {
        return std::unexpected(errno_message("cannot create " + path.string()));
    }
    EventLogWriter writer{path, file};

    std::array<std::byte, kEventLogHeaderSize> bytes{};
    std::memcpy(bytes.data(), kEventLogMagic.data(), kEventLogMagic.size());
    store<std::uint16_t>(bytes.data() + 8, kEventLogVersion);
    store<std::uint16_t>(bytes.data() + 10, static_cast<std::uint16_t>(kEventLogHeaderSize));
    store<std::int64_t>(bytes.data() + 16, to_unix_nanos(header.created_at));
    std::memcpy(bytes.data() + 24, header.source.data(), header.source.size());
    store<std::uint32_t>(bytes.data() + 60, crc32c(std::span{bytes}.first(60)));
    if (std::fwrite(bytes.data(), 1, bytes.size(), file) != bytes.size()) {
        return std::unexpected(errno_message("cannot write header to " + path.string()));
    }
    writer.bytes_written_ = bytes.size();
    return writer;
}

bool EventLogWriter::write_record(RecordType type, Timestamp receive_time,
                                  std::span<const std::byte> payload) {
    if (!ok_ || !file_) {
        return false;
    }
    if (payload.size() > kMaxRecordPayload) {
        ok_ = false;
        return false;
    }
    std::array<std::byte, 16> frame{};
    store<std::uint32_t>(frame.data(), static_cast<std::uint32_t>(payload.size()));
    store<std::uint16_t>(frame.data() + 4, static_cast<std::uint16_t>(type));
    store<std::uint16_t>(frame.data() + 6, 0);
    store<std::int64_t>(frame.data() + 8, to_unix_nanos(receive_time));
    const std::uint32_t crc = crc32c(payload, crc32c(frame));
    std::array<std::byte, 4> trailer{};
    store<std::uint32_t>(trailer.data(), crc);

    std::FILE* f = file_.get();
    if (std::fwrite(frame.data(), 1, frame.size(), f) != frame.size() ||
        std::fwrite(payload.data(), 1, payload.size(), f) != payload.size() ||
        std::fwrite(trailer.data(), 1, trailer.size(), f) != trailer.size()) {
        ok_ = false;
        return false;
    }
    bytes_written_ += kRecordFrameSize + payload.size();
    ++records_written_;
    return true;
}

bool EventLogWriter::write_raw(Timestamp receive_time, std::string_view message) {
    return write_record(RecordType::RawMessage, receive_time, std::as_bytes(std::span{message}));
}

bool EventLogWriter::write_event(Timestamp receive_time, const MarketEvent& event) {
    scratch_.clear();
    encode_market_event(event, scratch_);
    return write_record(RecordType::NormalizedEvent, receive_time, scratch_);
}

bool EventLogWriter::write_instrument(Timestamp receive_time, const Instrument& instrument) {
    scratch_.clear();
    encode_instrument(instrument, scratch_);
    return write_record(RecordType::Instrument, receive_time, scratch_);
}

bool EventLogWriter::write_annotation(Timestamp receive_time, AnnotationKind kind,
                                      std::string_view text) {
    scratch_.clear();
    ByteWriter w{scratch_};
    w.put<std::uint16_t>(static_cast<std::uint16_t>(kind));
    const std::size_t offset = scratch_.size();
    scratch_.resize(offset + text.size());
    std::memcpy(scratch_.data() + offset, text.data(), text.size());
    return write_record(RecordType::Annotation, receive_time, scratch_);
}

bool EventLogWriter::flush() {
    if (!file_) {
        return false;
    }
    if (std::fflush(file_.get()) != 0) {
        ok_ = false;
    }
    return ok_;
}

bool EventLogWriter::sync() {
    if (!flush()) {
        return false;
    }
#if defined(__unix__) || defined(__APPLE__)
    if (::fsync(fileno(file_.get())) != 0) {
        ok_ = false;
    }
#endif
    return ok_;
}

bool EventLogWriter::close() {
    if (!file_) {
        return ok_;
    }
    sync();
    if (std::fclose(file_.release()) != 0) {
        ok_ = false;
    }
    return ok_;
}

// -- Reader -------------------------------------------------------------------

void EventLogReader::FileCloser::operator()(std::FILE* file) const noexcept {
    if (file != nullptr) {
        std::fclose(file);
    }
}

EventLogReader::EventLogReader(std::FILE* file, EventLogHeader header)
    : file_{file}, header_{std::move(header)} {}

std::expected<EventLogReader, std::string> EventLogReader::open(const std::filesystem::path& path) {
    std::FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        return std::unexpected(errno_message("cannot open " + path.string()));
    }
    std::unique_ptr<std::FILE, FileCloser> guard{file};
    std::array<std::byte, kEventLogHeaderSize> bytes{};
    if (std::fread(bytes.data(), 1, bytes.size(), file) != bytes.size()) {
        return std::unexpected(std::string{"file too short for an event log header"});
    }
    if (std::memcmp(bytes.data(), kEventLogMagic.data(), kEventLogMagic.size()) != 0) {
        return std::unexpected(std::string{"not an event log (bad magic)"});
    }
    if (load<std::uint32_t>(bytes.data() + 60) != crc32c(std::span{bytes}.first(60))) {
        return std::unexpected(std::string{"header checksum mismatch"});
    }
    EventLogHeader header;
    header.version = load<std::uint16_t>(bytes.data() + 8);
    if (header.version != kEventLogVersion) {
        return std::unexpected("unsupported format version " + std::to_string(header.version));
    }
    if (load<std::uint16_t>(bytes.data() + 10) != kEventLogHeaderSize) {
        return std::unexpected(std::string{"unexpected header size"});
    }
    header.created_at = timestamp_from_unix_nanos(load<std::int64_t>(bytes.data() + 16));
    const auto* source = reinterpret_cast<const char*>(bytes.data() + 24);
    header.source.assign(source, strnlen(source, 32));
    return EventLogReader{guard.release(), std::move(header)};
}

LogReadStatus EventLogReader::next(LogRecord& record) {
    if (done_) {
        return LogReadStatus::End;
    }
    std::array<std::byte, 16> frame{};
    const std::size_t got = std::fread(frame.data(), 1, frame.size(), file_.get());
    if (got == 0 && std::ferror(file_.get()) == 0) {
        done_ = true;
        return LogReadStatus::End;
    }
    if (got != frame.size()) {
        done_ = true;
        return LogReadStatus::TruncatedTail;
    }
    const auto length = load<std::uint32_t>(frame.data());
    if (length > kMaxRecordPayload || load<std::uint16_t>(frame.data() + 6) != 0) {
        done_ = true;
        return LogReadStatus::Corrupt;
    }
    buffer_.resize(static_cast<std::size_t>(length) + 4);
    if (std::fread(buffer_.data(), 1, buffer_.size(), file_.get()) != buffer_.size()) {
        done_ = true;
        return LogReadStatus::TruncatedTail;
    }
    const std::span<const std::byte> payload{buffer_.data(), length};
    const auto expected_crc = load<std::uint32_t>(buffer_.data() + length);
    if (crc32c(payload, crc32c(frame)) != expected_crc) {
        done_ = true;
        return LogReadStatus::Corrupt;
    }
    record.type = static_cast<RecordType>(load<std::uint16_t>(frame.data() + 4));
    record.receive_time = timestamp_from_unix_nanos(load<std::int64_t>(frame.data() + 8));
    record.payload = payload;
    offset_ += kRecordFrameSize + length;
    return LogReadStatus::Ok;
}

std::expected<Annotation, std::string> decode_annotation(std::span<const std::byte> payload) {
    if (payload.size() < 2) {
        return std::unexpected(std::string{"annotation payload too short"});
    }
    Annotation annotation;
    annotation.kind = static_cast<AnnotationKind>(load<std::uint16_t>(payload.data()));
    annotation.text.assign(reinterpret_cast<const char*>(payload.data() + 2), payload.size() - 2);
    return annotation;
}

}  // namespace hte
