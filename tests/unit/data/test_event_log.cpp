#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "hte/data/crc32c.hpp"
#include "hte/data/event_codec.hpp"
#include "hte/data/event_log.hpp"

namespace hte {
namespace {

namespace fs = std::filesystem;

std::span<const std::byte> bytes_of(std::string_view s) {
    return std::as_bytes(std::span{s});
}

// -- CRC-32C -----------------------------------------------------------------

TEST(Crc32c, KnownVectors) {
    EXPECT_EQ(crc32c(bytes_of("")), 0x00000000U);
    EXPECT_EQ(crc32c(bytes_of("123456789")), 0xE3069283U);  // standard check value
    EXPECT_EQ(crc32c(bytes_of("a")), 0xC1D04330U);
}

TEST(Crc32c, Incremental) {
    EXPECT_EQ(crc32c(bytes_of("56789"), crc32c(bytes_of("1234"))), crc32c(bytes_of("123456789")));
}

// -- Codec --------------------------------------------------------------------

EventHeader header(std::uint32_t instrument) {
    return EventHeader{.instrument = InstrumentId{instrument},
                       .exchange_time = timestamp_from_unix_nanos(1'700'000'000'123'456'789),
                       .receive_time = timestamp_from_unix_nanos(1'700'000'000'223'456'789),
                       .venue_sequence = 42};
}

std::vector<MarketEvent> sample_events() {
    return {
        TradeEvent{.header = header(1),
                   .price = Price::from_raw(48'076'960'000'000),
                   .quantity = Quantity::from_raw(12'345),
                   .aggressor = AggressorSide::Sell},
        QuoteEvent{.header = header(2),
                   .bid_price = Price::from_raw(100),
                   .bid_quantity = Quantity::from_raw(1),
                   .ask_price = Price::from_raw(101),
                   .ask_quantity = Quantity::from_raw(2)},
        BookLevelUpdate{.header = header(3),
                        .price = Price::from_raw(57'710'000'000),
                        .quantity = Quantity::zero(),
                        .side = Side::Sell,
                        .kind = BookUpdateKind::Snapshot},
        BookResetEvent{.header = header(4)},
        BookSnapshotEndEvent{.header = header(5)},
        BarEvent{.header = header(6),
                 .interval = std::chrono::minutes{1},
                 .open = Price::from_raw(1),
                 .high = Price::from_raw(4),
                 .low = Price::from_raw(-1),
                 .close = Price::from_raw(2),
                 .volume = Quantity::from_raw(99)},
        InstrumentStatusEvent{.header = header(7), .status = TradingStatus::Halted},
    };
}

std::vector<std::byte> encode(const MarketEvent& e) {
    std::vector<std::byte> out;
    encode_market_event(e, out);
    return out;
}

TEST(EventCodec, RoundTripsEveryEventType) {
    for (const MarketEvent& event : sample_events()) {
        const auto bytes = encode(event);
        const auto decoded = decode_market_event(bytes);
        ASSERT_TRUE(decoded.has_value()) << "variant index " << event.index();
        ASSERT_EQ(decoded->index(), event.index());
        EXPECT_EQ(encode(*decoded), bytes);  // canonical encoding
    }
}

TEST(EventCodec, RejectsTruncatedUnknownAndTrailing) {
    const auto bytes = encode(sample_events()[0]);
    ASSERT_FALSE(bytes.empty());
    for (std::size_t n = 0; n < bytes.size(); ++n) {
        EXPECT_EQ(decode_market_event(std::span{bytes}.first(n)).error(), CodecError::Truncated)
            << "length " << n;
    }
    auto unknown = bytes;
    unknown[0] = std::byte{200};
    EXPECT_EQ(decode_market_event(unknown).error(), CodecError::UnknownType);
    auto trailing = bytes;
    trailing.push_back(std::byte{0});
    EXPECT_EQ(decode_market_event(trailing).error(), CodecError::TrailingBytes);
    auto bad_enum = bytes;
    bad_enum.at(bytes.size() - 1) = std::byte{9};  // aggressor out of range
    EXPECT_EQ(decode_market_event(bad_enum).error(), CodecError::InvalidValue);
}

Instrument sample_instrument() {
    return Instrument{.id = InstrumentId{2},
                      .spec = InstrumentSpec{.symbol = "SOL-USD",
                                             .venue = Venue::Coinbase,
                                             .asset_class = AssetClass::CryptoSpot,
                                             .base_asset = "SOL",
                                             .quote_asset = "USD",
                                             .tick_size = Price::from_raw(10'000'000),
                                             .lot_size = Quantity::from_raw(10),
                                             .min_quantity = Quantity::from_raw(10),
                                             .min_notional = Amount::from_raw(1'000'000'000),
                                             .session = SessionType::Continuous}};
}

TEST(EventCodec, InstrumentRoundTrip) {
    std::vector<std::byte> bytes;
    encode_instrument(sample_instrument(), bytes);
    const auto decoded = decode_instrument(bytes);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->id, InstrumentId{2});
    EXPECT_EQ(decoded->spec.symbol, "SOL-USD");
    EXPECT_EQ(decoded->spec.venue, Venue::Coinbase);
    EXPECT_EQ(decoded->spec.tick_size, Price::from_raw(10'000'000));
    EXPECT_EQ(decoded->spec.min_notional, Amount::from_raw(1'000'000'000));
    EXPECT_EQ(decoded->spec.session, SessionType::Continuous);
    EXPECT_FALSE(decode_instrument(std::span{bytes}.first(bytes.size() - 1)).has_value());
}

// -- Log file -----------------------------------------------------------------

class EventLogTest : public ::testing::Test {
protected:
    void SetUp() override {
        dir_ = fs::temp_directory_path() /
               ("hte_event_log_test_" +
                std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + "_" +
                ::testing::UnitTest::GetInstance()->current_test_info()->name());
        fs::remove_all(dir_);
        fs::create_directories(dir_);
    }
    void TearDown() override { fs::remove_all(dir_); }

    fs::path write_sample_log() {
        const fs::path path = dir_ / "sample.hlog";
        auto writer = EventLogWriter::create(
            path, EventLogHeader{.version = kEventLogVersion,
                                 .created_at = timestamp_from_unix_nanos(1'000),
                                 .source = "test"});
        EXPECT_TRUE(writer.has_value());
        EXPECT_TRUE(writer->write_annotation(timestamp_from_unix_nanos(1),
                                             AnnotationKind::SessionStart, "hello"));
        EXPECT_TRUE(writer->write_instrument(timestamp_from_unix_nanos(2), sample_instrument()));
        EXPECT_TRUE(writer->write_raw(timestamp_from_unix_nanos(3), R"({"channel":"heartbeats"})"));
        for (const MarketEvent& event : sample_events()) {
            EXPECT_TRUE(writer->write_event(timestamp_from_unix_nanos(4), event));
        }
        EXPECT_EQ(writer->records_written(), 3 + sample_events().size());
        EXPECT_TRUE(writer->close());
        return path;
    }

    fs::path dir_;
};

TEST_F(EventLogTest, WriteThenReadAllRecords) {
    const fs::path path = write_sample_log();
    auto reader = EventLogReader::open(path);
    ASSERT_TRUE(reader.has_value()) << reader.error();
    EXPECT_EQ(reader->header().source, "test");
    EXPECT_EQ(to_unix_nanos(reader->header().created_at), 1'000);

    LogRecord record;
    ASSERT_EQ(reader->next(record), LogReadStatus::Ok);
    EXPECT_EQ(record.type, RecordType::Annotation);
    const auto annotation = decode_annotation(record.payload);
    ASSERT_TRUE(annotation.has_value());
    EXPECT_EQ(annotation->kind, AnnotationKind::SessionStart);
    EXPECT_EQ(annotation->text, "hello");

    ASSERT_EQ(reader->next(record), LogReadStatus::Ok);
    EXPECT_EQ(record.type, RecordType::Instrument);
    EXPECT_EQ(decode_instrument(record.payload)->spec.symbol, "SOL-USD");

    ASSERT_EQ(reader->next(record), LogReadStatus::Ok);
    EXPECT_EQ(record.type, RecordType::RawMessage);
    EXPECT_EQ(to_unix_nanos(record.receive_time), 3);
    EXPECT_EQ(
        std::string(reinterpret_cast<const char*>(record.payload.data()), record.payload.size()),
        R"({"channel":"heartbeats"})");

    for (const MarketEvent& event : sample_events()) {
        ASSERT_EQ(reader->next(record), LogReadStatus::Ok);
        EXPECT_EQ(record.type, RecordType::NormalizedEvent);
        const std::vector<std::byte> payload(record.payload.begin(), record.payload.end());
        EXPECT_EQ(payload, encode(event));
    }
    EXPECT_EQ(reader->next(record), LogReadStatus::End);
    EXPECT_EQ(reader->offset(), fs::file_size(path));
}

TEST_F(EventLogTest, EveryTruncationPointIsDetected) {
    const fs::path path = write_sample_log();
    const auto full_size = fs::file_size(path);
    std::vector<char> content(full_size);
    std::ifstream{path, std::ios::binary}.read(content.data(),
                                               static_cast<std::streamsize>(full_size));

    // Record boundaries: offsets where a clean End is expected.
    std::vector<std::uint64_t> boundaries;
    {
        auto reader = EventLogReader::open(path);
        LogRecord record;
        boundaries.push_back(reader->offset());
        while (reader->next(record) == LogReadStatus::Ok) {
            boundaries.push_back(reader->offset());
        }
    }
    const fs::path cut = dir_ / "cut.hlog";
    for (std::uint64_t size = kEventLogHeaderSize; size < full_size; ++size) {
        std::ofstream{cut, std::ios::binary | std::ios::trunc}.write(
            content.data(), static_cast<std::streamsize>(size));
        auto reader = EventLogReader::open(cut);
        ASSERT_TRUE(reader.has_value());
        LogRecord record;
        LogReadStatus status;
        std::size_t complete = 0;
        while ((status = reader->next(record)) == LogReadStatus::Ok) {
            ++complete;
        }
        const bool at_boundary = std::ranges::find(boundaries, size) != boundaries.end();
        ASSERT_EQ(status, at_boundary ? LogReadStatus::End : LogReadStatus::TruncatedTail)
            << "size " << size;
        ASSERT_EQ(boundaries[complete], reader->offset()) << "size " << size;
    }
}

TEST_F(EventLogTest, EveryFlippedPayloadByteIsDetected) {
    const fs::path path = write_sample_log();
    const auto size = fs::file_size(path);
    std::vector<char> original(size);
    std::ifstream{path, std::ios::binary}.read(original.data(), static_cast<std::streamsize>(size));
    const fs::path bad = dir_ / "bad.hlog";
    for (std::uint64_t offset = kEventLogHeaderSize; offset < size; ++offset) {
        auto copy = original;
        copy[offset] = static_cast<char>(copy[offset] ^ 0x5A);
        std::ofstream{bad, std::ios::binary | std::ios::trunc}.write(
            copy.data(), static_cast<std::streamsize>(size));
        auto reader = EventLogReader::open(bad);
        ASSERT_TRUE(reader.has_value());
        LogRecord record;
        LogReadStatus status;
        while ((status = reader->next(record)) == LogReadStatus::Ok) {
        }
        // A flipped length field can also look like a truncated tail.
        ASSERT_NE(status, LogReadStatus::End) << "corruption at byte " << offset << " undetected";
    }
}

TEST_F(EventLogTest, HeaderValidation) {
    const fs::path path = write_sample_log();
    {
        std::fstream file{path, std::ios::binary | std::ios::in | std::ios::out};
        file.seekp(30);
        file.put('X');  // inside source field -> header CRC mismatch
    }
    EXPECT_FALSE(EventLogReader::open(path).has_value());

    const fs::path junk = dir_ / "junk.hlog";
    std::ofstream{junk} << std::string(100, 'j');
    EXPECT_FALSE(EventLogReader::open(junk).has_value());
    EXPECT_FALSE(EventLogReader::open(dir_ / "missing.hlog").has_value());
}

TEST_F(EventLogTest, NeverOverwritesExistingFile) {
    const fs::path path = write_sample_log();
    const auto size = fs::file_size(path);
    EXPECT_FALSE(
        EventLogWriter::create(
            path, EventLogHeader{.version = kEventLogVersion, .created_at = {}, .source = "x"})
            .has_value());
    EXPECT_EQ(fs::file_size(path), size);
}

TEST_F(EventLogTest, RejectsOverlongSource) {
    EXPECT_FALSE(
        EventLogWriter::create(dir_ / "a.hlog", EventLogHeader{.version = kEventLogVersion,
                                                               .created_at = {},
                                                               .source = std::string(33, 's')})
            .has_value());
}

}  // namespace
}  // namespace hte
