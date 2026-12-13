#include <gtest/gtest.h>

#include <array>

#include "hte/core/decimal.hpp"
#include "hte/orderbook/l2_book.hpp"

namespace hte {
namespace {

constexpr InstrumentId kInstrument{3};
constexpr InstrumentId kOther{4};

Price P(std::string_view text) {
    return parse_fixed<Price>(text).value();
}
Quantity Q(std::string_view text) {
    return parse_fixed<Quantity>(text).value();
}

EventHeader header(InstrumentId instrument = kInstrument, std::int64_t receive_ns = 1'000) {
    return EventHeader{.instrument = instrument,
                       .exchange_time = timestamp_from_unix_nanos(receive_ns - 10),
                       .receive_time = timestamp_from_unix_nanos(receive_ns),
                       .venue_sequence = 0};
}

BookResetEvent reset(InstrumentId instrument = kInstrument) {
    return BookResetEvent{.header = header(instrument)};
}

BookSnapshotEndEvent snapshot_end(InstrumentId instrument = kInstrument) {
    return BookSnapshotEndEvent{.header = header(instrument)};
}

BookLevelUpdate level(Side side, std::string_view price, std::string_view qty,
                      BookUpdateKind kind = BookUpdateKind::Delta,
                      InstrumentId instrument = kInstrument, std::int64_t receive_ns = 1'000) {
    return BookLevelUpdate{.header = header(instrument, receive_ns),
                           .price = P(price),
                           .quantity = Q(qty),
                           .side = side,
                           .kind = kind};
}

BookLevelUpdate snap(Side side, std::string_view price, std::string_view qty) {
    return level(side, price, qty, BookUpdateKind::Snapshot);
}

/// Book with bids 100.00 x 1, 99.99 x 2 and asks 100.01 x 3, 100.02 x 4.
L2Book make_valid_book() {
    L2Book book{kInstrument};
    EXPECT_TRUE(book.apply(reset()));
    EXPECT_TRUE(book.apply(snap(Side::Buy, "99.99", "2")));
    EXPECT_TRUE(book.apply(snap(Side::Buy, "100.00", "1")));
    EXPECT_TRUE(book.apply(snap(Side::Sell, "100.02", "4")));
    EXPECT_TRUE(book.apply(snap(Side::Sell, "100.01", "3")));
    EXPECT_TRUE(book.apply(snapshot_end()));
    return book;
}

TEST(L2Book, InitiallyAwaitingSnapshotAndEmpty) {
    const L2Book book{kInstrument};
    EXPECT_EQ(book.state(), BookState::AwaitingSnapshot);
    EXPECT_FALSE(book.is_valid());
    EXPECT_FALSE(book.is_tradable());
    EXPECT_FALSE(book.best_bid().has_value());
    EXPECT_FALSE(book.best_ask().has_value());
    EXPECT_EQ(book.instrument(), kInstrument);
}

TEST(L2Book, SnapshotLifecycle) {
    L2Book book{kInstrument};
    ASSERT_TRUE(book.apply(reset()));
    EXPECT_EQ(book.state(), BookState::Snapshotting);
    ASSERT_TRUE(book.apply(snap(Side::Buy, "100.00", "1")));
    EXPECT_FALSE(book.is_valid());  // not valid until the snapshot ends
    ASSERT_TRUE(book.apply(snapshot_end()));
    EXPECT_EQ(book.state(), BookState::Valid);
    EXPECT_TRUE(book.is_tradable());
}

TEST(L2Book, BestPricesAndDepthOrdering) {
    const L2Book book = make_valid_book();
    EXPECT_EQ(book.best_bid(), (BookLevel{P("100.00"), Q("1")}));
    EXPECT_EQ(book.best_ask(), (BookLevel{P("100.01"), Q("3")}));
    EXPECT_EQ(book.level_count(Side::Buy), 2U);
    EXPECT_EQ(book.level_count(Side::Sell), 2U);

    std::array<BookLevel, 4> out{};
    ASSERT_EQ(book.depth(Side::Buy, out), 2U);
    EXPECT_EQ(out[0], (BookLevel{P("100.00"), Q("1")}));
    EXPECT_EQ(out[1], (BookLevel{P("99.99"), Q("2")}));
    ASSERT_EQ(book.depth(Side::Sell, out), 2U);
    EXPECT_EQ(out[0], (BookLevel{P("100.01"), Q("3")}));
    EXPECT_EQ(out[1], (BookLevel{P("100.02"), Q("4")}));

    std::array<BookLevel, 1> small{};
    EXPECT_EQ(book.depth(Side::Sell, small), 1U);
    EXPECT_EQ(small[0].price, P("100.01"));
}

TEST(L2Book, EmptySnapshotIsValid) {
    L2Book book{kInstrument};
    ASSERT_TRUE(book.apply(reset()));
    ASSERT_TRUE(book.apply(snapshot_end()));
    EXPECT_TRUE(book.is_valid());
    EXPECT_FALSE(book.best_bid().has_value());
}

TEST(L2Book, DeltasAddUpdateAndRemoveLevels) {
    L2Book book = make_valid_book();
    ASSERT_TRUE(book.apply(level(Side::Buy, "100.00", "5")));  // update
    EXPECT_EQ(book.quantity_at(Side::Buy, P("100.00")), Q("5"));
    ASSERT_TRUE(book.apply(level(Side::Buy, "100.005", "1")));  // new best (no tick check here)
    EXPECT_EQ(book.best_bid()->price, P("100.005"));
    ASSERT_TRUE(book.apply(level(Side::Buy, "100.005", "0")));  // remove
    EXPECT_EQ(book.best_bid()->price, P("100.00"));
    ASSERT_TRUE(book.apply(level(Side::Sell, "100.01", "0")));
    EXPECT_EQ(book.best_ask()->price, P("100.02"));
    EXPECT_EQ(book.quantity_at(Side::Sell, P("100.01")), Quantity::zero());
    EXPECT_TRUE(book.is_valid());
}

TEST(L2Book, RemovingAbsentLevelIsNoOp) {
    L2Book book = make_valid_book();
    ASSERT_TRUE(book.apply(level(Side::Buy, "50.00", "0")));
    EXPECT_EQ(book.level_count(Side::Buy), 2U);
    EXPECT_TRUE(book.is_valid());
}

TEST(L2Book, ZeroQuantitySnapshotLevelCreatesNothing) {
    L2Book book{kInstrument};
    ASSERT_TRUE(book.apply(reset()));
    ASSERT_TRUE(book.apply(snap(Side::Buy, "100.00", "0")));
    ASSERT_TRUE(book.apply(snapshot_end()));
    EXPECT_EQ(book.level_count(Side::Buy), 0U);
}

TEST(L2Book, DeltaBeforeSnapshotInvalidates) {
    L2Book book{kInstrument};
    EXPECT_EQ(book.apply(level(Side::Buy, "100.00", "1")).error(), L2BookError::UnexpectedDelta);
    EXPECT_EQ(book.state(), BookState::Invalid);
}

TEST(L2Book, DeltaDuringSnapshotInvalidates) {
    L2Book book{kInstrument};
    ASSERT_TRUE(book.apply(reset()));
    EXPECT_EQ(book.apply(level(Side::Buy, "100.00", "1")).error(), L2BookError::UnexpectedDelta);
    EXPECT_EQ(book.state(), BookState::Invalid);
}

TEST(L2Book, SnapshotDataOutsideSnapshotInvalidates) {
    L2Book book = make_valid_book();
    EXPECT_EQ(book.apply(snap(Side::Buy, "100.00", "1")).error(), L2BookError::UnexpectedSnapshot);
    EXPECT_EQ(book.state(), BookState::Invalid);

    L2Book other = make_valid_book();
    EXPECT_EQ(other.apply(snapshot_end()).error(), L2BookError::UnexpectedSnapshot);
    EXPECT_EQ(other.state(), BookState::Invalid);
}

TEST(L2Book, MalformedInputInvalidates) {
    {
        L2Book book = make_valid_book();
        EXPECT_EQ(
            book.apply(level(Side::Buy, "100.00", "1", BookUpdateKind::Delta, kOther)).error(),
            L2BookError::WrongInstrument);
        EXPECT_EQ(book.state(), BookState::Invalid);
    }
    {
        L2Book book = make_valid_book();
        EXPECT_EQ(book.apply(level(Side::Buy, "0", "1")).error(), L2BookError::NonPositivePrice);
        EXPECT_EQ(book.state(), BookState::Invalid);
    }
    {
        L2Book book = make_valid_book();
        EXPECT_EQ(book.apply(level(Side::Sell, "100.00", "-1")).error(),
                  L2BookError::NegativeQuantity);
        EXPECT_EQ(book.state(), BookState::Invalid);
    }
    {
        L2Book book = make_valid_book();
        EXPECT_EQ(book.apply(reset(kOther)).error(), L2BookError::WrongInstrument);
        EXPECT_EQ(book.state(), BookState::Invalid);
    }
}

TEST(L2Book, InvalidBookRejectsDeltasUntilNewSnapshot) {
    L2Book book = make_valid_book();
    book.invalidate();
    EXPECT_EQ(book.state(), BookState::Invalid);
    EXPECT_FALSE(book.apply(level(Side::Buy, "100.00", "9")).has_value());
    EXPECT_EQ(book.state(), BookState::Invalid);
}

TEST(L2Book, NewSnapshotRecoversAndClearsOldLevels) {
    L2Book book = make_valid_book();
    book.invalidate();
    ASSERT_TRUE(book.apply(reset()));
    EXPECT_EQ(book.level_count(Side::Buy), 0U);
    EXPECT_EQ(book.level_count(Side::Sell), 0U);
    ASSERT_TRUE(book.apply(snap(Side::Sell, "101.00", "1")));
    ASSERT_TRUE(book.apply(snapshot_end()));
    EXPECT_TRUE(book.is_valid());
    EXPECT_FALSE(book.best_bid().has_value());
    EXPECT_EQ(book.best_ask()->price, P("101.00"));
}

TEST(L2Book, ResetWhileValidStartsFreshSnapshot) {
    L2Book book = make_valid_book();
    ASSERT_TRUE(book.apply(reset()));
    EXPECT_EQ(book.state(), BookState::Snapshotting);
    EXPECT_EQ(book.level_count(Side::Buy), 0U);
}

TEST(L2Book, CrossedBookIsValidButNotTradable) {
    L2Book book = make_valid_book();
    ASSERT_TRUE(book.apply(level(Side::Buy, "100.01", "1")));  // locked
    EXPECT_TRUE(book.is_valid());
    EXPECT_TRUE(book.is_crossed());
    EXPECT_FALSE(book.is_tradable());
    ASSERT_TRUE(book.apply(level(Side::Buy, "100.01", "0")));
    EXPECT_FALSE(book.is_crossed());
    EXPECT_TRUE(book.is_tradable());
}

TEST(L2Book, TracksLastReceiveTime) {
    L2Book book = make_valid_book();
    ASSERT_TRUE(
        book.apply(level(Side::Buy, "100.00", "2", BookUpdateKind::Delta, kInstrument, 5'000)));
    EXPECT_EQ(to_unix_nanos(book.last_receive_time()), 5'000);
}

TEST(L2Book, EnumNames) {
    EXPECT_EQ(to_string(BookState::Valid), "valid");
    EXPECT_EQ(to_string(L2BookError::UnexpectedDelta), "delta while book is not valid");
}

}  // namespace
}  // namespace hte
