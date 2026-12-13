#include <gtest/gtest.h>

#include <cstring>
#include <vector>

#include "hte/events/market_events.hpp"

namespace hte {
namespace {

EventHeader header(std::uint32_t instrument, std::int64_t receive_ns) {
    return EventHeader{
        .instrument = InstrumentId{instrument},
        .exchange_time = timestamp_from_unix_nanos(receive_ns - 100),
        .receive_time = timestamp_from_unix_nanos(receive_ns),
        .venue_sequence = 7,
    };
}

QuoteEvent quote(std::int64_t bid, std::int64_t bid_qty, std::int64_t ask, std::int64_t ask_qty) {
    return QuoteEvent{
        .header = header(0, 1'000),
        .bid_price = Price::from_raw(bid),
        .bid_quantity = Quantity::from_raw(bid_qty),
        .ask_price = Price::from_raw(ask),
        .ask_quantity = Quantity::from_raw(ask_qty),
    };
}

TEST(MarketEvents, DefaultHeaderHasInvalidInstrumentAndEpochTimes) {
    const EventHeader h{};
    EXPECT_FALSE(h.instrument.is_valid());
    EXPECT_EQ(to_unix_nanos(h.exchange_time), 0);
    EXPECT_EQ(h.venue_sequence, 0U);
}

TEST(MarketEvents, QuoteSidePresence) {
    EXPECT_TRUE(quote(100, 1, 101, 1).has_bid());
    EXPECT_FALSE(quote(100, 0, 101, 1).has_bid());
    EXPECT_FALSE(quote(100, 1, 101, 0).has_ask());
}

TEST(MarketEvents, QuoteCrossedOrLocked) {
    EXPECT_FALSE(quote(100, 1, 101, 1).is_crossed_or_locked());
    EXPECT_TRUE(quote(101, 1, 101, 1).is_crossed_or_locked());   // locked
    EXPECT_TRUE(quote(102, 1, 101, 1).is_crossed_or_locked());   // crossed
    EXPECT_FALSE(quote(102, 0, 101, 1).is_crossed_or_locked());  // one side empty
}

TEST(MarketEvents, HeaderOfVariant) {
    std::vector<MarketEvent> events;
    events.emplace_back(TradeEvent{.header = header(1, 10),
                                   .price = Price::from_raw(5),
                                   .quantity = Quantity::from_raw(2),
                                   .aggressor = AggressorSide::Buy});
    events.emplace_back(quote(100, 1, 101, 1));
    events.emplace_back(BookLevelUpdate{.header = header(2, 30),
                                        .price = Price::from_raw(100),
                                        .quantity = Quantity::zero(),
                                        .side = Side::Sell,
                                        .kind = BookUpdateKind::Delta});
    events.emplace_back(BookResetEvent{.header = header(3, 40)});
    events.emplace_back(BookSnapshotEndEvent{.header = header(5, 45)});
    events.emplace_back(
        InstrumentStatusEvent{.header = header(4, 50), .status = TradingStatus::Halted});

    EXPECT_EQ(header_of(events[0]).instrument, InstrumentId{1});
    EXPECT_EQ(header_of(events[1]).instrument, InstrumentId{0});
    EXPECT_EQ(header_of(events[2]).instrument, InstrumentId{2});
    EXPECT_EQ(to_unix_nanos(header_of(events[3]).receive_time), 40);
    EXPECT_EQ(header_of(events[4]).instrument, InstrumentId{5});
    EXPECT_EQ(header_of(events[5]).instrument, InstrumentId{4});
}

TEST(MarketEvents, TriviallyCopyableRoundTripThroughBytes) {
    const TradeEvent original{.header = header(9, 123),
                              .price = Price::from_raw(187'430'000'000),
                              .quantity = Quantity::from_raw(500'000'000),
                              .aggressor = AggressorSide::Sell};
    unsigned char bytes[sizeof(TradeEvent)];
    std::memcpy(bytes, &original, sizeof original);
    TradeEvent copy;
    std::memcpy(&copy, bytes, sizeof copy);
    EXPECT_EQ(copy.header.instrument, original.header.instrument);
    EXPECT_EQ(copy.price, original.price);
    EXPECT_EQ(copy.quantity, original.quantity);
    EXPECT_EQ(copy.aggressor, original.aggressor);
}

TEST(MarketEvents, StatusNames) {
    EXPECT_EQ(to_string(TradingStatus::Halted), "halted");
    EXPECT_EQ(to_string(TradingStatus::Trading), "trading");
}

}  // namespace
}  // namespace hte
