#include <gtest/gtest.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>

#include "hte/adapters/coinbase/coinbase_log_source.hpp"
#include "hte/backtest/backtest.hpp"
#include "hte/backtest/recording.hpp"
#include "hte/data/log_event_source.hpp"

#include <unistd.h>

namespace hte::backtest {
namespace {
using namespace std::chrono_literals;
constexpr InstrumentId id{0};
constexpr Price p(std::int64_t n) {
    return *Price::from_units(n);
}
constexpr Quantity q(std::int64_t n) {
    return *Quantity::from_units(n);
}
constexpr Amount a(std::int64_t n) {
    return *Amount::from_units(n);
}

EventHeader header(Duration time) {
    return {id, Timestamp{time}, Timestamp{time}, 1};
}

QuoteEvent quote(Duration time, int bid = 99, int ask = 100, int depth = 5) {
    return {header(time), p(bid), q(depth), p(ask), q(depth)};
}

oms::OrderIntent buy(int price = 100, int size = 1) {
    return {id, Side::Buy, OrderType::Limit, TimeInForce::GoodTillCancel, p(price), q(size)};
}

Strategy once(oms::OrderIntent intent = buy()) {
    return [next = std::optional{intent}](const View&) mutable {
        return std::exchange(next, std::nullopt);
    };
}

class Stream final : public EventSource {
public:
    explicit Stream(std::vector<MarketEvent> input) : events_{std::move(input)} {}
    std::optional<TimedEvent> next() override {
        if (index_ == events_.size()) {
            return std::nullopt;
        }
        const auto& event = events_[index_++];
        return TimedEvent{header_of(event).receive_time, event};
    }

private:
    std::vector<MarketEvent> events_;
    std::size_t index_{};
};

class Backtest : public ::testing::Test {
protected:
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() /
        ("hte-backtest-" + std::to_string(::getpid()) + "-" +
         ::testing::UnitTest::GetInstance()->current_test_info()->name());
    bool created{};
    InstrumentRegistry registry;
    Config cfg{
        id,  Feed::Quote, a(1000), {q(5), a(700), q(7), a(1500), a(100), a(2), 2000, 10, 1s, 1s},
        0ns, 0,           0,       {}};
    void SetUp() override {
        created = std::filesystem::create_directory(dir);
        ASSERT_TRUE(created);
        ASSERT_EQ(registry.add({"X", Venue::Simulated, AssetClass::CryptoSpot, "X", "USD", p(1),
                                q(1), q(1), a(1), SessionType::Continuous}),
                  id);
    }
    void TearDown() override {
        if (created) {
            std::filesystem::remove_all(dir);
        }
    }
    std::expected<Report, Error> replay(std::vector<MarketEvent> events,
                                        const Strategy& strategy = once(),
                                        std::string_view file = "journal") {
        Stream stream{std::move(events)};
        return run(stream, registry, cfg, dir / file, strategy);
    }
};

TEST_F(Backtest, LaterBetterQuoteCannotImproveOrEnlargeDelayedFill) {
    cfg.report_latency = 10ms;
    int calls = 0;
    auto result = replay({quote(1s, 99, 100, 1), quote(1001ms, 89, 90, 5), quote(1010ms, 101, 102)},
                         [&](const View& view) -> std::optional<oms::OrderIntent> {
                             ++calls;
                             if (calls == 1) {
                                 EXPECT_EQ(view.quote.ask_price, p(100));
                                 return buy(100, 3);
                             }
                             EXPECT_EQ(view.position.quantity, calls == 2 ? q(0) : q(1));
                             return std::nullopt;
                         });
    ASSERT_TRUE(result);
    EXPECT_EQ(calls, 3);
    EXPECT_EQ(result->cash, a(900));
    EXPECT_EQ(result->position, q(1));
    EXPECT_EQ(result->expirations, 1U);
    EXPECT_EQ(result->unrealized, a(1));
}

TEST_F(Backtest, PassiveOrderNeverUsesLaterTradeOrCross) {
    cfg.report_latency = 100ms;
    const TradeEvent trade{header(1020ms), p(98), q(5), AggressorSide::Sell};
    auto result = replay({quote(1s), trade, quote(1050ms, 97, 98)}, once(buy(99)));
    ASSERT_TRUE(result);
    EXPECT_EQ(result->fills, 0U);
    EXPECT_EQ(result->expirations, 1U);
    EXPECT_EQ(result->net_pnl, a(0));
    EXPECT_FALSE(result->sharpe);
    EXPECT_FALSE(result->sortino);
    EXPECT_FALSE(result->buy_hold_pnl);
}

TEST_F(Backtest, DelayedReportsDrainAfterLastObservationAndCannotReuseDepth) {
    cfg.report_latency = 5s;
    cfg.queue_ahead = q(2);
    auto result = replay({quote(1s), quote(2s)}, [](const View&) { return buy(100, 3); });
    ASSERT_TRUE(result);
    EXPECT_EQ(result->submitted, 2U);
    EXPECT_EQ(result->fills, 1U);
    EXPECT_EQ(result->expirations, 1U);
    EXPECT_EQ(result->position, q(3));
    EXPECT_EQ(result->cash, a(700));
}

TEST_F(Backtest, SlippageRespectsLimitsAndRoundsDepthDownToLots) {
    cfg.slippage_ticks = 1;
    auto fractional = quote(2s);
    fractional.ask_quantity = Quantity::from_raw(1'999'999'999);
    auto result = replay({quote(1s), fractional},
                         [](const View& v) { return buy(v.now == Timestamp{1s} ? 100 : 101, 2); });
    ASSERT_TRUE(result);
    EXPECT_EQ(result->fills, 1U);
    EXPECT_EQ(result->expirations, 2U);
    EXPECT_EQ(result->turnover, a(101));
    EXPECT_EQ(result->position, q(1));
}

TEST_F(Backtest, AccountingDrawdownReturnsAndHoldComparison) {
    cfg.fee_bps = 100;
    cfg.slippage_ticks = 1;
    auto result = replay({quote(1s), quote(2s, 111, 112), quote(3s, 90, 91)},
                         [](const View& view) -> std::optional<oms::OrderIntent> {
                             if (view.now == Timestamp{1s}) {
                                 return buy(101);
                             }
                             if (view.now == Timestamp{2s}) {
                                 auto sell = buy(110);
                                 sell.side = Side::Sell;
                                 return sell;
                             }
                             return std::nullopt;
                         });
    ASSERT_TRUE(result);
    EXPECT_EQ(result->fills, 2U);
    EXPECT_EQ(result->exposure, a(0));
    EXPECT_EQ(result->peak_exposure, a(111));
    EXPECT_EQ(result->turnover, a(211));
    EXPECT_EQ(result->realized, a(9));
    EXPECT_EQ(result->fees, Amount::from_raw(2'110'000'000));
    EXPECT_EQ(result->cash, Amount::from_raw(1'006'890'000'000));
    EXPECT_EQ(result->net_pnl, Amount::from_raw(6'890'000'000));
    EXPECT_EQ(result->buy_hold_pnl, Amount::from_raw(-12'010'000'000));
    EXPECT_EQ(result->max_drawdown, Amount::from_raw(3'010'000'000));
    // Independent two-pass calculation on the five quote/fill observations.
    const double returns[] = {0, -301.0 / 100000, 1200.0 / 99699, -210.0 / 100899, 0};
    double mean = 0;
    for (const auto r : returns) {
        mean += r / 5;
    }
    double variance = 0;
    double downside = 0;
    for (const auto r : returns) {
        variance += (r - mean) * (r - mean) / 4;
        if (r < 0) {
            downside += r * r / 5;
        }
    }
    ASSERT_TRUE(result->sharpe && result->sortino);
    EXPECT_NEAR(*result->sharpe, mean / std::sqrt(variance), 1e-12);
    EXPECT_NEAR(*result->sortino, mean / std::sqrt(downside), 1e-12);
}

TEST_F(Backtest, AdmissionRejectsNeverFillOrConsumeDepth) {
    auto result = replay({quote(1s), quote(2s)},
                         [](const View& v) { return buy(100, v.now == Timestamp{1s} ? 6 : 5); });
    ASSERT_TRUE(result);
    EXPECT_EQ(result->submitted, 1U);
    EXPECT_EQ(result->rejected, 1U);
    EXPECT_EQ(result->position, q(5));
}

TEST_F(Backtest, BookBatchesDeltasWithoutTradingThroughReset) {
    cfg.feed = Feed::Book;
    auto result =
        replay({BookResetEvent{header(1s)},
                BookLevelUpdate{header(1s), p(99), q(2), Side::Buy, BookUpdateKind::Snapshot},
                BookLevelUpdate{header(1s), p(100), q(2), Side::Sell, BookUpdateKind::Snapshot},
                BookSnapshotEndEvent{header(1s)},
                BookLevelUpdate{header(2s), p(100), q(0), Side::Sell, BookUpdateKind::Delta},
                BookLevelUpdate{header(2s), p(103), q(5), Side::Sell, BookUpdateKind::Delta},
                BookResetEvent{header(3s)},
                BookLevelUpdate{header(3s), p(98), q(5), Side::Sell, BookUpdateKind::Snapshot}},
               [](const View& v) {
                   EXPECT_EQ(v.now, v.quote.header.receive_time + 1ns);
                   return buy(102);
               });
    ASSERT_TRUE(result);
    EXPECT_EQ(result->observations, 2U);
    EXPECT_EQ(result->fills, 1U);
    EXPECT_EQ(result->expirations, 1U);
    EXPECT_EQ(result->turnover, a(100));
}

TEST_F(Backtest, DeltaWithoutSnapshotFailsClosed) {
    cfg.feed = Feed::Book;
    auto result =
        replay({BookLevelUpdate{header(1s), p(99), q(3), Side::Buy, BookUpdateKind::Delta}});
    EXPECT_EQ(result, std::unexpected(Error::InvalidMarket));
}

TEST_F(Backtest, BarOnlyUsesCompletedCloseAndVolume) {
    cfg.feed = Feed::Bar;
    auto bar = BarEvent{header(1s), 1s, p(80), p(150), p(75), p(100), q(1)};
    EXPECT_EQ(replay({bar}), std::unexpected(Error::InvalidTime));
    bar.header.receive_time = Timestamp{2s};
    auto result = replay({bar}, once(buy(101, 2)), "complete");
    ASSERT_TRUE(result);
    EXPECT_EQ(result->turnover, a(101));
    EXPECT_EQ(result->position, q(1));
    EXPECT_EQ(result->expirations, 1U);
    EXPECT_EQ(result->last_mark, Timestamp{2s});
    EXPECT_EQ(result->bid, p(99));
}

TEST_F(Backtest, StatusInvalidQuotesAndRegressionsFailClosed) {
    auto result = replay({InstrumentStatusEvent{header(1s), TradingStatus::Halted}, quote(2s),
                          InstrumentStatusEvent{header(3s), TradingStatus::Trading},
                          quote(4s, 100, 99), quote(5s, 99, 100, 0), quote(6s)});
    ASSERT_TRUE(result);
    EXPECT_EQ(result->observations, 1U);
    EXPECT_EQ(result->last_mark, Timestamp{6s});
    EXPECT_EQ(replay({quote(2s), quote(1s)}, once(), "regression"),
              std::unexpected(Error::InvalidTime));
    EXPECT_EQ(replay({quote(1s), quote(24h)}, once(), "day"), std::unexpected(Error::InvalidTime));
    EXPECT_EQ(replay({quote(1s)}), std::unexpected(Error::Journal));
}

TEST_F(Backtest, TruncatedTailCannotProducePartialBacktest) {
    const auto file = dir / "truncated";
    auto writer = EventLogWriter::create(file, {kEventLogVersion, Timestamp{}, "test"});
    ASSERT_TRUE(writer);
    ASSERT_TRUE(writer->write_instrument({}, *registry.find(id)));
    ASSERT_TRUE(writer->write_event(Timestamp{1s}, quote(1s)));
    ASSERT_TRUE(writer->write_event(Timestamp{2s}, quote(2s)));
    ASSERT_TRUE(writer->close());
    std::filesystem::resize_file(file, std::filesystem::file_size(file) - 1);
    LogEventSource source{{file}};
    EXPECT_EQ(run(source, registry, cfg, dir / "j", once()),
              std::unexpected(Error::IncompleteInput));
    EXPECT_EQ(source.truncated_files(), 1U);
    coinbase::RawLogEventSource raw{{file}};
    EXPECT_FALSE(raw.next());
    EXPECT_TRUE(raw.incomplete());
}

TEST_F(Backtest, ExchangeSessionsRequireExplicitTradingStatus) {
    InstrumentRegistry equities;
    ASSERT_EQ(equities.add({"ABC", Venue::Simulated, AssetClass::Equity, "ABC", "USD", p(1), q(1),
                            q(1), a(1), SessionType::ExchangeSessions}),
              id);
    Stream input{{quote(1s), InstrumentStatusEvent{header(2s), TradingStatus::Trading}, quote(3s),
                  InstrumentStatusEvent{header(4s), TradingStatus::Closed}, quote(5s)}};
    const auto result = run(input, equities, cfg, dir / "equity", once());
    ASSERT_TRUE(result);
    EXPECT_EQ(result->observations, 1U);
    EXPECT_EQ(result->last_mark, Timestamp{3s});
}

TEST_F(Backtest, RejectsBadModelsAndMalformedQuotes) {
    cfg.fee_bps = 10001;
    EXPECT_EQ(replay({quote(1s)}), std::unexpected(Error::InvalidConfig));
    cfg.fee_bps = 0;
    cfg.report_latency = -1ns;
    EXPECT_EQ(replay({quote(1s)}), std::unexpected(Error::InvalidConfig));
    cfg.report_latency = 0ns;
    EXPECT_EQ(replay({quote(1s, 99, 100, -1)}), std::unexpected(Error::InvalidMarket));
    EXPECT_EQ(replay({quote(1s, 99, 99)}, once(), "locked"), std::unexpected(Error::NoMarket));
}

TEST_F(Backtest, FractionalNotionalFeeRoundsUpOnce) {
    InstrumentRegistry tiny;
    const auto tick = Price::from_raw(1);
    const auto lot = Quantity::from_raw(1);
    ASSERT_EQ(tiny.add({"X",
                        Venue::Simulated,
                        AssetClass::CryptoSpot,
                        "X",
                        "USD",
                        tick,
                        lot,
                        lot,
                        {},
                        SessionType::Continuous}),
              id);
    Stream source{{QuoteEvent{header(1s), Price::from_raw(99), lot, Price::from_raw(100), lot}}};
    auto order = buy();
    order.price = Price::from_raw(100);
    order.quantity = lot;
    cfg.fee_bps = 1;
    const auto result = run(source, tiny, cfg, dir / "tiny", once(order));
    ASSERT_TRUE(result);
    EXPECT_EQ(result->fees, Amount::from_raw(1));
    EXPECT_EQ(result->net_pnl, Amount::from_raw(-2));
}

TEST_F(Backtest, WarmupCannotSubmitOrAffectMetricsEvenIfCallbackReturnsAnOrder) {
    cfg.measure_from = Timestamp{2s};
    std::size_t calls = 0;
    const auto result =
        replay({quote(1s), quote(2s)}, [&](const View& v) -> std::optional<oms::OrderIntent> {
            EXPECT_EQ(v.warming_up, calls++ == 0);
            EXPECT_EQ(v.cash, a(1000));
            EXPECT_EQ(v.position.quantity, q(0));
            if (v.warming_up) {
                return buy();
            }
            return std::nullopt;
        });
    ASSERT_TRUE(result);
    EXPECT_EQ(calls, 2U);
    EXPECT_EQ(result->observations, 1U);
    EXPECT_EQ(result->submitted, 0U);
    EXPECT_TRUE(result->net_pnl.is_zero());
    EXPECT_EQ(replay({quote(1s)}, once(), "empty"), std::unexpected(Error::NoMarket));
}

TEST_F(Backtest, ReadOnlyPeerUsesCompleteContemporaneousBatchAndExpires) {
    const InstrumentId peer{1};
    auto spec = registry.find(id)->spec;
    spec.symbol = "Y";
    ASSERT_EQ(registry.add(spec), peer);
    cfg.feed = Feed::Book;
    cfg.reference = peer;
    auto h = [](InstrumentId instrument, Duration time) {
        return EventHeader{instrument, Timestamp{time}, Timestamp{time}, 0};
    };
    std::vector<MarketEvent> events;
    for (const auto instrument : {id, peer}) {
        const auto first = h(instrument, 1s);
        events.emplace_back(BookResetEvent{first});
        events.emplace_back(
            BookLevelUpdate{first, p(99), q(2), Side::Buy, BookUpdateKind::Snapshot});
        events.emplace_back(
            BookLevelUpdate{first, p(101), q(2), Side::Sell, BookUpdateKind::Snapshot});
        events.emplace_back(BookSnapshotEndEvent{first});
    }
    const auto delta = [&](InstrumentId instrument, Duration time, int bid) {
        events.emplace_back(
            BookLevelUpdate{h(instrument, time), p(bid), q(2), Side::Buy, BookUpdateKind::Delta});
    };
    delta(peer, 1s, 100);
    delta(id, 1500ms, 99);
    delta(id, 3s, 99);
    delta(peer, 4s, 100);
    delta(id, 4s, 99);
    events.emplace_back(BookResetEvent{h(peer, 5s)});
    delta(id, 5s, 99);
    std::vector<Price> bids;
    const auto result =
        replay(std::move(events), [&](const View& v) -> std::optional<oms::OrderIntent> {
            bids.push_back(v.reference ? v.reference->bid_price : Price{});
            return std::nullopt;
        });
    ASSERT_TRUE(result);
    EXPECT_EQ(bids, (std::vector<Price>{p(100), p(100), p(0), p(100), p(0)}));
    cfg.reference = id;
    EXPECT_EQ(replay({}, once(), "same"), std::unexpected(Error::InvalidConfig));
    cfg.reference = InstrumentId{99};
    EXPECT_EQ(replay({}, once(), "unknown"), std::unexpected(Error::InvalidConfig));
}

TEST_F(Backtest, ScheduledLimitsWaitForLaterReceiveTimeAndPassThroughRisk) {
    const auto path = dir / "input";
    auto writer = EventLogWriter::create(path, {kEventLogVersion, Timestamp{}, "test"});
    ASSERT_TRUE(writer);
    ASSERT_TRUE(writer->write_instrument({}, *registry.find(id)));
    for (auto time : {1s, 1s, 2s, 3s}) {
        ASSERT_TRUE(
            writer->write_event(Timestamp{time}, time == 1s ? quote(time) : quote(time, 100, 101)));
    }
    ASSERT_TRUE(writer->close());
    std::vector<ScheduledOrder> orders{{Timestamp{1s}, Side::Buy, p(102), q(1)},
                                       {Timestamp{2s}, Side::Buy, p(102), q(2)},
                                       {Timestamp{3s}, Side::Sell, p(99), q(1)}};
    const auto result = run_recording(path, "X", Feed::Quote, q(1), dir / "j", orders);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->report.observations, 4U);
    EXPECT_EQ(result->report.fills, 1U);
    EXPECT_EQ(result->report.rejected, 1U);
    EXPECT_EQ(result->report.position, q(1));
    EXPECT_EQ(result->report.fees, Amount::from_raw(51'000'000));
    EXPECT_EQ(result->report.cash, Amount::from_raw(9'897'949'000'000));
    EXPECT_EQ(result->unused_orders, 1U);
    std::swap(orders.front(), orders.back());
    EXPECT_EQ(run_recording(path, "X", Feed::Quote, q(1), dir / "bad", orders),
              std::unexpected(Error::InvalidConfig));
    EXPECT_FALSE(std::filesystem::exists(dir / "bad"));
}

TEST_F(Backtest, RejectsInconsistentInstrumentMetadataEvenAfterMarketEvents) {
    for (const auto tick : {p(0), p(2)}) {
        const auto path = dir / std::to_string(tick.raw());
        auto writer = EventLogWriter::create(path, {kEventLogVersion, Timestamp{}, "test"});
        ASSERT_TRUE(writer);
        auto inst = *registry.find(id);
        ASSERT_TRUE(writer->write_instrument({}, inst));
        ASSERT_TRUE(writer->write_event(Timestamp{1s}, quote(1s)));
        inst.spec.tick_size = tick;
        ASSERT_TRUE(writer->write_instrument(Timestamp{2s}, inst));
        ASSERT_TRUE(writer->close());
        EXPECT_EQ(run_recording(path, "X", Feed::Quote, q(1), path.string() + ".journal"),
                  std::unexpected(Error::IncompleteInput));
    }
}

TEST_F(Backtest, ReplaysNormalizedLogWithByteIdenticalReportsAndJournals) {
    auto writer = EventLogWriter::create(dir / "input", {kEventLogVersion, Timestamp{}, "test"});
    ASSERT_TRUE(writer);
    ASSERT_TRUE(writer->write_instrument({}, *registry.find(id)));
    for (auto time : {1s, 2s, 3s}) {
        ASSERT_TRUE(writer->write_event(Timestamp{time}, quote(time)));
    }
    ASSERT_TRUE(writer->close());
    const auto repeat = [&](const std::string& path) {
        LogEventSource source{{dir / "input"}};
        auto result = run(source, registry, cfg, dir / path, once());
        EXPECT_FALSE(source.error());
        EXPECT_EQ(source.truncated_files(), 0U);
        return result.value().format();
    };
    EXPECT_EQ(repeat("a"), repeat("b"));
    const auto bytes = [&](const std::string& file) {
        std::ifstream in{dir / file, std::ios::binary};
        return std::string(std::istreambuf_iterator<char>{in}, {});
    };
    EXPECT_FALSE(bytes("a").empty());
    EXPECT_EQ(bytes("a"), bytes("b"));
}
}  // namespace
}  // namespace hte::backtest
