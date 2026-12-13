// Coinbase feed handler tests. Messages are synthetic fixtures shaped after
// the documented AsyncAPI schemas (heartbeats, l2_data, market_trades,
// subscriptions); no recorded venue data is committed.

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <variant>
#include <vector>

#include "hte/adapters/coinbase/coinbase_feed_handler.hpp"
#include "hte/core/decimal.hpp"
#include "hte/orderbook/l2_book.hpp"

namespace hte::coinbase {
namespace {

Price P(std::string_view t) {
    return parse_fixed<Price>(t).value();
}
Quantity Q(std::string_view t) {
    return parse_fixed<Quantity>(t).value();
}

InstrumentSpec spec(std::string symbol) {
    return InstrumentSpec{.symbol = std::move(symbol),
                          .venue = Venue::Coinbase,
                          .asset_class = AssetClass::CryptoSpot,
                          .base_asset = "BASE",
                          .quote_asset = "USD",
                          .tick_size = P("0.01"),
                          .lot_size = Q("0.00000001"),
                          .min_quantity = Q("0.00000001"),
                          .min_notional = Amount::zero(),
                          .session = SessionType::Continuous};
}

// -- Fixture builders ---------------------------------------------------------

std::string envelope(std::string_view channel, std::uint64_t seq, std::string_view events) {
    return R"({"channel":")" + std::string{channel} +
           R"(","client_id":"","timestamp":"2026-12-13T03:32:57.696799419Z","sequence_num":)" +
           std::to_string(seq) + R"(,"events":[)" + std::string{events} + "]}";
}

std::string level(std::string_view side, std::string_view price, std::string_view qty) {
    return R"({"side":")" + std::string{side} +
           R"(","event_time":"2026-12-13T03:32:57.608088Z","price_level":")" + std::string{price} +
           R"(","new_quantity":")" + std::string{qty} + R"("})";
}

std::string l2(std::uint64_t seq, std::string_view type, std::string_view product,
               std::initializer_list<std::string> levels) {
    std::string updates;
    for (const auto& l : levels) {
        updates += (updates.empty() ? "" : ",") + l;
    }
    return envelope("l2_data", seq,
                    R"({"type":")" + std::string{type} + R"(","product_id":")" +
                        std::string{product} + R"(","updates":[)" + updates + "]}");
}

std::string trade(std::string_view product, std::string_view price, std::string_view size,
                  std::string_view side) {
    return R"({"product_id":")" + std::string{product} + R"(","trade_id":"1184163917","price":")" +
           std::string{price} + R"(","size":")" + std::string{size} +
           R"(","time":"2026-12-13T03:32:58.655063Z","side":")" + std::string{side} + R"("})";
}

std::string trades(std::uint64_t seq, std::string_view type,
                   std::initializer_list<std::string> list) {
    std::string items;
    for (const auto& t : list) {
        items += (items.empty() ? "" : ",") + t;
    }
    return envelope("market_trades", seq,
                    R"({"type":")" + std::string{type} + R"(","trades":[)" + items + "]}");
}

std::string heartbeat(std::uint64_t seq) {
    return envelope(
        "heartbeats", seq,
        R"({"current_time":"2026-12-13 03:32:58.62071857 +0000 UTC m=+76181.252614753","heartbeat_counter":76181})");
}

std::string subscriptions_ack(std::uint64_t seq) {
    return envelope("subscriptions", seq, R"({"subscriptions":{"heartbeats":["heartbeats"]}})");
}

class FeedHandlerTest : public ::testing::Test {
protected:
    FeedHandlerTest() {
        btc_ = registry_.add(spec("BTC-USD")).value();
        eth_ = registry_.add(spec("ETH-USD")).value();
        handler_ = std::make_unique<FeedHandler>(registry_, [this](const MarketEvent& e) {
            events_.push_back(e);
            // Drive real books from the normalized stream.
            std::visit(
                [this](const auto& ev) {
                    using T = std::decay_t<decltype(ev)>;
                    if constexpr (std::is_same_v<T, BookResetEvent> ||
                                  std::is_same_v<T, BookLevelUpdate> ||
                                  std::is_same_v<T, BookSnapshotEndEvent>) {
                        (void)books_[ev.header.instrument.value()].apply(ev);
                    }
                },
                e);
        });
    }

    FeedStatus feed(const std::string& message) {
        return handler_->on_message(message, timestamp_from_unix_nanos(5'000));
    }

    template <typename T>
    std::size_t count() const {
        return static_cast<std::size_t>(std::ranges::count_if(
            events_, [](const MarketEvent& e) { return std::holds_alternative<T>(e); }));
    }

    void sync_btc(std::uint64_t first_seq = 1) {
        ASSERT_EQ(feed(l2(first_seq, "snapshot", "BTC-USD",
                          {level("bid", "48093.81", "0.5"), level("bid", "48093.37", "1"),
                           level("offer", "48093.82", "0.25"), level("offer", "48094.00", "2")})),
                  FeedStatus::Ok);
    }

    InstrumentRegistry registry_;
    InstrumentId btc_;
    InstrumentId eth_;
    std::unique_ptr<FeedHandler> handler_;
    std::vector<MarketEvent> events_;
    std::vector<L2Book> books_{L2Book{InstrumentId{0}}, L2Book{InstrumentId{1}}};
};

// -- Book synchronization ------------------------------------------------------

TEST_F(FeedHandlerTest, SnapshotProducesResetLevelsEnd) {
    sync_btc();
    ASSERT_EQ(events_.size(), 6U);
    EXPECT_TRUE(std::holds_alternative<BookResetEvent>(events_.front()));
    EXPECT_TRUE(std::holds_alternative<BookSnapshotEndEvent>(events_.back()));
    const auto& first = std::get<BookLevelUpdate>(events_[1]);
    EXPECT_EQ(first.header.instrument, btc_);
    EXPECT_EQ(first.side, Side::Buy);
    EXPECT_EQ(first.kind, BookUpdateKind::Snapshot);
    EXPECT_EQ(first.price, P("48093.81"));
    EXPECT_EQ(first.quantity, Q("0.5"));
    EXPECT_EQ(first.header.venue_sequence, 1U);
    EXPECT_EQ(first.header.exchange_time, parse_rfc3339("2026-12-13T03:32:57.608088Z").value());
    EXPECT_EQ(to_unix_nanos(first.header.receive_time), 5'000);

    const L2Book& book = books_[btc_.value()];
    EXPECT_TRUE(book.is_tradable());
    EXPECT_EQ(book.best_bid(), (BookLevel{P("48093.81"), Q("0.5")}));
    EXPECT_EQ(book.best_ask(), (BookLevel{P("48093.82"), Q("0.25")}));
    EXPECT_TRUE(handler_->is_synchronized(btc_));
    EXPECT_FALSE(handler_->is_synchronized(eth_));
}

TEST_F(FeedHandlerTest, UpdatesAreAbsoluteAndZeroRemoves) {
    sync_btc();
    ASSERT_EQ(feed(l2(2, "update", "BTC-USD",
                      {level("bid", "48093.81", "0.75"), level("offer", "48093.82", "0")})),
              FeedStatus::Ok);
    const L2Book& book = books_[btc_.value()];
    EXPECT_EQ(book.quantity_at(Side::Buy, P("48093.81")), Q("0.75"));  // replaced, not added
    EXPECT_EQ(book.best_ask()->price, P("48094.00"));
    const auto& last = std::get<BookLevelUpdate>(events_.back());
    EXPECT_EQ(last.kind, BookUpdateKind::Delta);
    EXPECT_EQ(handler_->stats().l2_updates, 6U);
}

TEST_F(FeedHandlerTest, UpdateBeforeSnapshotIsDropped) {
    EXPECT_EQ(feed(l2(1, "update", "ETH-USD", {level("bid", "1473.93", "1")})), FeedStatus::Ok);
    EXPECT_TRUE(events_.empty());
    EXPECT_EQ(handler_->stats().updates_before_snapshot, 1U);
}

TEST_F(FeedHandlerTest, UnknownProductIgnored) {
    EXPECT_EQ(feed(l2(1, "snapshot", "DOGE-USD", {level("bid", "0.1", "1")})), FeedStatus::Ok);
    EXPECT_TRUE(events_.empty());
    EXPECT_EQ(handler_->stats().unknown_products, 1U);
}

TEST_F(FeedHandlerTest, MultipleProductsInOneMessage) {
    const std::string message = envelope(
        "l2_data", 1,
        R"({"type":"snapshot","product_id":"BTC-USD","updates":[)" + level("bid", "1.00", "1") +
            R"(]},{"type":"snapshot","product_id":"ETH-USD","updates":[)" +
            level("offer", "2.00", "1") + "]}");
    ASSERT_EQ(feed(message), FeedStatus::Ok);
    EXPECT_TRUE(books_[btc_.value()].is_valid());
    EXPECT_TRUE(books_[eth_.value()].is_valid());
    EXPECT_EQ(handler_->stats().l2_snapshots, 2U);
}

// -- Trades --------------------------------------------------------------------

TEST_F(FeedHandlerTest, TradeAggressorIsOppositeOfMakerSide) {
    ASSERT_EQ(feed(trades(1, "update",
                          {trade("BTC-USD", "48093.81", "0.001", "BUY"),
                           trade("ETH-USD", "1473.90", "2", "SELL")})),
              FeedStatus::Ok);
    ASSERT_EQ(count<TradeEvent>(), 2U);
    const auto& a = std::get<TradeEvent>(events_[0]);
    EXPECT_EQ(a.header.instrument, btc_);
    EXPECT_EQ(a.price, P("48093.81"));
    EXPECT_EQ(a.quantity, Q("0.001"));
    EXPECT_EQ(a.aggressor, AggressorSide::Sell);  // maker BUY -> taker sold
    EXPECT_EQ(a.header.exchange_time, parse_rfc3339("2026-12-13T03:32:58.655063Z").value());
    EXPECT_EQ(std::get<TradeEvent>(events_[1]).aggressor, AggressorSide::Buy);
}

TEST_F(FeedHandlerTest, SnapshotTradesAreSkipped) {
    ASSERT_EQ(
        feed(trades(1, "snapshot",
                    {trade("BTC-USD", "1.00", "1", "BUY"), trade("BTC-USD", "1.01", "1", "SELL")})),
        FeedStatus::Ok);
    EXPECT_TRUE(events_.empty());
    EXPECT_EQ(handler_->stats().snapshot_trades_skipped, 2U);
}

// -- Other channels ----------------------------------------------------------------

TEST_F(FeedHandlerTest, HeartbeatsAndAcksAndUnknownChannels) {
    EXPECT_EQ(feed(subscriptions_ack(0)), FeedStatus::Ignored);
    EXPECT_EQ(feed(heartbeat(1)), FeedStatus::Ok);
    EXPECT_EQ(feed(envelope("ticker", 2, R"({"type":"update","tickers":[]})")),
              FeedStatus::Ignored);
    EXPECT_EQ(feed(R"({"type":"something_new"})"), FeedStatus::Ignored);
    EXPECT_EQ(handler_->stats().heartbeats, 1U);
    EXPECT_EQ(handler_->stats().ignored, 3U);
    EXPECT_TRUE(events_.empty());
}

// -- Fail closed -----------------------------------------------------------------

TEST_F(FeedHandlerTest, SequenceGapResetsSynchronizedBooks) {
    feed(subscriptions_ack(0));
    sync_btc(1);
    events_.clear();
    EXPECT_EQ(feed(heartbeat(3)), FeedStatus::SequenceGap);  // 2 is missing
    EXPECT_EQ(handler_->stats().sequence_gaps, 1U);
    EXPECT_NE(handler_->last_error().find("sequence_num 3 after 1"), std::string::npos);
    ASSERT_EQ(events_.size(), 1U);
    EXPECT_EQ(std::get<BookResetEvent>(events_[0]).header.instrument, btc_);
    EXPECT_FALSE(books_[btc_.value()].is_valid());
    EXPECT_FALSE(handler_->is_synchronized(btc_));
}

TEST_F(FeedHandlerTest, OutOfOrderSequenceIsTreatedAsGap) {
    feed(heartbeat(5));
    EXPECT_EQ(feed(heartbeat(4)), FeedStatus::SequenceGap);
    EXPECT_EQ(feed(heartbeat(4)), FeedStatus::Ok);  // new baseline after the failure
}

TEST_F(FeedHandlerTest, MalformedMessagesFailClosed) {
    sync_btc();
    events_.clear();
    EXPECT_EQ(feed(l2(2, "update", "BTC-USD", {level("bid", "48093.815", "1")})),
              FeedStatus::Ok);  // sub-tick price: allowed by the feed, not validated here
    EXPECT_EQ(feed(l2(3, "update", "BTC-USD", {level("bid", "1.0000000001", "1")})),
              FeedStatus::ProtocolError);  // more precision than the engine scale
    EXPECT_FALSE(books_[btc_.value()].is_valid());
    EXPECT_EQ(handler_->stats().protocol_errors, 1U);

    for (const std::string& bad : {
             std::string{"{not json"},
             l2(1, "snapshot", "BTC-USD", {level("middle", "1", "1")}),
             l2(1, "partial", "BTC-USD", {}),
             trades(1, "update", {trade("BTC-USD", "1", "1", "BOTH")}),
             envelope("l2_data", 1, R"({"type":"snapshot","product_id":"BTC-USD"})"),
             std::string{R"({"type":"error","message":"failure"})"},
         }) {
        SCOPED_TRACE(bad);
        handler_->on_connection_reset(timestamp_from_unix_nanos(1));  // independent cases
        EXPECT_EQ(feed(bad), FeedStatus::ProtocolError);
    }
}

// -- Reconnect / resync ------------------------------------------------------------

TEST_F(FeedHandlerTest, DisconnectResetsBooksAndNewSnapshotResyncs) {
    sync_btc(1);
    ASSERT_TRUE(books_[btc_.value()].is_valid());
    handler_->on_connection_reset(timestamp_from_unix_nanos(9'000));
    EXPECT_FALSE(books_[btc_.value()].is_valid());

    // New connection: sequence restarts from 0 and a new snapshot arrives.
    EXPECT_EQ(feed(subscriptions_ack(0)), FeedStatus::Ignored);
    EXPECT_EQ(feed(l2(1, "snapshot", "BTC-USD", {level("bid", "50000.00", "3")})), FeedStatus::Ok);
    const L2Book& book = books_[btc_.value()];
    EXPECT_TRUE(book.is_valid());
    EXPECT_EQ(book.level_count(Side::Buy), 1U);  // old levels cleared
    EXPECT_EQ(book.best_bid()->price, P("50000.00"));
}

TEST_F(FeedHandlerTest, GapThenReconnectRecoversExactState) {
    sync_btc(1);
    feed(l2(2, "update", "BTC-USD", {level("bid", "48093.00", "4")}));
    EXPECT_EQ(feed(l2(4, "update", "BTC-USD", {level("bid", "48092.00", "1")})),
              FeedStatus::SequenceGap);
    // The update in the gapped message must not have been applied.
    EXPECT_EQ(count<BookLevelUpdate>(), 5U);
    handler_->on_connection_reset(timestamp_from_unix_nanos(1));
    sync_btc(1);
    EXPECT_TRUE(books_[btc_.value()].is_tradable());
    EXPECT_EQ(books_[btc_.value()].quantity_at(Side::Buy, P("48093.00")), Quantity::zero());
}

}  // namespace
}  // namespace hte::coinbase
