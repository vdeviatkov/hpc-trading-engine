#include <gtest/gtest.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "hte/adapters/coinbase/coinbase_feed_handler.hpp"
#include "hte/adapters/coinbase/coinbase_log_source.hpp"
#include "hte/core/decimal.hpp"
#include "hte/data/log_event_source.hpp"
#include "hte/events/determinism_probe.hpp"
#include "hte/events/event_loop.hpp"
#include "hte/events/timer_queue.hpp"

namespace hte {
namespace {

using namespace std::chrono_literals;

Timestamp at(std::int64_t ns) {
    return timestamp_from_unix_nanos(ns);
}

TradeEvent trade(std::int64_t receive_ns, std::int64_t price_raw = 1) {
    return TradeEvent{.header = EventHeader{.instrument = InstrumentId{0},
                                            .exchange_time = at(receive_ns),
                                            .receive_time = at(receive_ns),
                                            .venue_sequence = 0},
                      .price = Price::from_raw(price_raw),
                      .quantity = Quantity::from_raw(1),
                      .aggressor = AggressorSide::Buy};
}

// -- TimerQueue -----------------------------------------------------------------

TEST(TimerQueue, FiresInDueThenIdOrder) {
    TimerQueue timers;
    const auto a = timers.schedule(at(300));
    const auto b = timers.schedule(at(100));
    const auto c = timers.schedule(at(100));  // same time as b, scheduled later
    EXPECT_EQ(timers.next_due(), at(100));
    EXPECT_FALSE(timers.pop_due(at(99)).has_value());
    EXPECT_EQ(timers.pop_due(at(100))->timer_id, b);
    EXPECT_EQ(timers.pop_due(at(100))->timer_id, c);
    EXPECT_FALSE(timers.pop_due(at(299)).has_value());
    const auto fired = timers.pop_due(at(1'000));
    EXPECT_EQ(fired->timer_id, a);
    EXPECT_EQ(fired->scheduled_time, at(300));
    EXPECT_FALSE(timers.next_due().has_value());
}

TEST(TimerQueue, Cancellation) {
    TimerQueue timers;
    const auto a = timers.schedule(at(100));
    const auto b = timers.schedule(at(200));
    EXPECT_TRUE(timers.cancel(a));
    EXPECT_FALSE(timers.cancel(a));    // already cancelled
    EXPECT_FALSE(timers.cancel(999));  // unknown
    EXPECT_EQ(timers.pending(), 1U);
    EXPECT_EQ(timers.next_due(), at(200));
    EXPECT_EQ(timers.pop_due(at(500))->timer_id, b);
    EXPECT_FALSE(timers.cancel(b));  // already fired
}

// -- ReplayLoop -------------------------------------------------------------------

class VectorSource final : public EventSource {
public:
    explicit VectorSource(std::vector<TimedEvent> events) : events_{std::move(events)} {}
    std::optional<TimedEvent> next() override {
        if (index_ == events_.size()) {
            return std::nullopt;
        }
        return events_[index_++];
    }

private:
    std::vector<TimedEvent> events_;
    std::size_t index_ = 0;
};

/// Records the callback sequence as strings like "E@100" / "T1@150".
class RecordingHandler final : public EventHandler {
public:
    void on_market_event(const MarketEvent&, EventContext& context) override {
        log.push_back("E@" + std::to_string(to_unix_nanos(context.now())));
        if (on_event) {
            on_event(context);
        }
    }
    void on_timer(const TimerEvent& timer, EventContext& context) override {
        log.push_back("T" + std::to_string(timer.timer_id) + "@" +
                      std::to_string(to_unix_nanos(context.now())));
        if (on_timer_cb) {
            on_timer_cb(timer, context);
        }
    }
    std::vector<std::string> log;
    std::function<void(EventContext&)> on_event;
    std::function<void(const TimerEvent&, EventContext&)> on_timer_cb;
};

TEST(ReplayLoop, InterleavesTimersAndEventsByTime) {
    SimulatedClock clock{at(0)};
    RecordingHandler handler;
    ReplayLoop loop{clock, handler};
    loop.context().schedule_at(at(150));  // id 1
    loop.context().schedule_at(at(200));  // id 2: same time as an event -> fires first
    VectorSource source{{{at(100), trade(100)}, {at(200), trade(200)}, {at(300), trade(300)}}};
    const ReplayStats stats = loop.run(source);
    EXPECT_EQ(handler.log,
              (std::vector<std::string>{"E@100", "T1@150", "T2@200", "E@200", "E@300"}));
    EXPECT_EQ(stats.events, 3U);
    EXPECT_EQ(stats.timers_fired, 2U);
    EXPECT_EQ(stats.first_event, at(100));
    EXPECT_EQ(stats.last_event, at(300));
}

TEST(ReplayLoop, TimersScheduledFromCallbacksAndEndTime) {
    SimulatedClock clock{at(0)};
    RecordingHandler handler;
    handler.on_event = [](EventContext& ctx) {
        if (ctx.now() == at(100)) {
            ctx.schedule_after(50ns);  // id 1 at 150
        }
    };
    handler.on_timer_cb = [](const TimerEvent& t, EventContext& ctx) {
        if (t.timer_id == 1) {
            ctx.schedule_at(t.scheduled_time);  // id 2, due immediately: same pass
            ctx.schedule_after(1000ns);         // id 3 at 1150: only fires with end >= 1150
        }
    };
    ReplayLoop loop{clock, handler};
    VectorSource source{{{at(100), trade(100)}, {at(400), trade(400)}}};
    loop.run(source, at(2'000));
    EXPECT_EQ(handler.log,
              (std::vector<std::string>{"E@100", "T1@150", "T2@150", "E@400", "T3@1150"}));
    EXPECT_EQ(clock.now(), at(2'000));
}

TEST(ReplayLoop, ClockRegressionIsClampedAndCounted) {
    SimulatedClock clock{at(0)};
    RecordingHandler handler;
    ReplayLoop loop{clock, handler};
    VectorSource source{{{at(500), trade(500)}, {at(400), trade(400)}, {at(600), trade(600)}}};
    const ReplayStats stats = loop.run(source);
    EXPECT_EQ(handler.log, (std::vector<std::string>{"E@500", "E@500", "E@600"}));
    EXPECT_EQ(stats.clock_regressions, 1U);
}

TEST(ReplayLoop, HandlerCanStop) {
    SimulatedClock clock{at(0)};
    RecordingHandler handler;
    handler.on_event = [](EventContext& ctx) { ctx.stop(); };
    ReplayLoop loop{clock, handler};
    VectorSource source{{{at(1), trade(1)}, {at(2), trade(2)}}};
    EXPECT_EQ(loop.run(source).events, 1U);
}

TEST(ReplayLoop, EventsAfterEndAreNotDelivered) {
    SimulatedClock clock{at(0)};
    RecordingHandler handler;
    ReplayLoop loop{clock, handler};
    VectorSource source{{{at(1), trade(1)}, {at(10), trade(10)}}};
    EXPECT_EQ(loop.run(source, at(5)).events, 1U);
}

// -- Determinism over recorded logs -------------------------------------------------

/// Writes a small Coinbase-style recording: raw messages plus the normalized
/// events a FeedHandler derives from them, with connect/disconnect
/// annotations, exactly as hte_market_recorder does.
class RecordedLogTest : public ::testing::Test {
protected:
    void SetUp() override {
        dir_ = std::filesystem::temp_directory_path() /
               ("hte_replay_test_" +
                std::string{::testing::UnitTest::GetInstance()->current_test_info()->name()});
        std::filesystem::remove_all(dir_);
        std::filesystem::create_directories(dir_);
    }
    void TearDown() override { std::filesystem::remove_all(dir_); }

    static std::string l2(std::uint64_t seq, std::string_view type, std::string_view side,
                          std::string_view price, std::string_view qty) {
        return std::string{
                   R"({"channel":"l2_data","timestamp":"2026-12-13T03:32:57.696799419Z","sequence_num":)"} +
               std::to_string(seq) + R"(,"events":[{"type":")" + std::string{type} +
               R"(","product_id":"BTC-USD","updates":[{"side":")" + std::string{side} +
               R"(","event_time":"2026-12-13T03:32:57.608088Z","price_level":")" +
               std::string{price} + R"(","new_quantity":")" + std::string{qty} + R"("}]}]})";
    }

    std::filesystem::path write_recording(const std::string& name, std::int64_t start_ns) {
        const auto path = dir_ / name;
        auto writer = EventLogWriter::create(path, EventLogHeader{.version = kEventLogVersion,
                                                                  .created_at = at(start_ns),
                                                                  .source = "coinbase"});
        InstrumentRegistry registry;
        const InstrumentSpec spec{.symbol = "BTC-USD",
                                  .venue = Venue::Coinbase,
                                  .asset_class = AssetClass::CryptoSpot,
                                  .base_asset = "BTC",
                                  .quote_asset = "USD",
                                  .tick_size = parse_fixed<Price>("0.01").value(),
                                  .lot_size = parse_fixed<Quantity>("0.00000001").value(),
                                  .min_quantity = parse_fixed<Quantity>("0.00000001").value(),
                                  .min_notional = Amount::zero(),
                                  .session = SessionType::Continuous};
        const auto id = registry.add(spec).value();
        writer->write_instrument(at(start_ns), Instrument{.id = id, .spec = spec});
        coinbase::FeedHandler handler{registry, [&](const MarketEvent& e) {
                                          writer->write_event(header_of(e).receive_time, e);
                                      }};
        std::int64_t t = start_ns;
        const auto message = [&](const std::string& text) {
            t += 250'000'000;  // 250 ms apart
            writer->write_raw(at(t), text);
            handler.on_message(text, at(t));
        };
        const auto annotate = [&](AnnotationKind kind) {
            t += 1'000'000;
            writer->write_annotation(at(t), kind, "test");
            handler.on_connection_reset(at(t));
        };
        annotate(AnnotationKind::Connected);
        message(l2(0, "snapshot", "bid", "100.00", "1"));
        for (std::uint64_t seq = 1; seq < 40; ++seq) {
            message(l2(
                seq, "update", seq % 2 ? "offer" : "bid",
                seq % 2 ? "100.0" + std::to_string(seq % 9 + 1) : "99.9" + std::to_string(seq % 9),
                std::to_string(seq % 4)));
        }
        annotate(AnnotationKind::Disconnected);  // books reset
        annotate(AnnotationKind::Connected);
        message(l2(0, "snapshot", "offer", "101.00", "2"));
        message(l2(2, "update", "bid", "100.50", "1"));  // gap -> reset
        EXPECT_TRUE(writer->close());
        return path;
    }

    static std::uint64_t replay(EventSource& source, std::uint64_t* events = nullptr) {
        SimulatedClock clock;
        DeterminismProbe probe{1, 1s};
        ReplayLoop loop{clock, probe};
        const auto stats = loop.run(source);
        if (events != nullptr) {
            *events = stats.events;
        }
        EXPECT_GT(probe.snapshots(), 5U);
        return probe.fingerprint();
    }

    std::filesystem::path dir_;
};

TEST_F(RecordedLogTest, ReplayIsDeterministicAcrossRunsAndSources) {
    const std::vector<std::filesystem::path> files{write_recording("a.hlog", 1'000'000'000'000),
                                                   write_recording("b.hlog", 1'100'000'000'000)};
    LogEventSource first{files};
    std::uint64_t events = 0;
    const std::uint64_t h1 = replay(first, &events);
    EXPECT_FALSE(first.error().has_value());
    EXPECT_GT(events, 80U);

    LogEventSource second{files};
    EXPECT_EQ(replay(second), h1);

    coinbase::RawLogEventSource raw{files};
    EXPECT_EQ(replay(raw), h1);  // re-normalized raw == recorded normalized
    EXPECT_FALSE(raw.error().has_value());

    // Sensitivity: a different input must change the fingerprint.
    LogEventSource only_first{{files[0]}};
    EXPECT_NE(replay(only_first), h1);
}

TEST_F(RecordedLogTest, CorruptFileStopsReplay) {
    const auto path = write_recording("c.hlog", 1'000'000'000'000);
    {
        std::fstream f{path, std::ios::binary | std::ios::in | std::ios::out};
        f.seekp(200);
        f.put('\x7f');
    }
    LogEventSource source{{path}};
    while (source.next()) {
    }
    EXPECT_TRUE(source.error().has_value());
}

TEST(LogPaths, ExpandsDirectoriesInNameOrder) {
    const auto dir = std::filesystem::temp_directory_path() / "hte_expand_paths_test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    for (const char* name : {"b.hlog", "a.hlog", "notes.txt"}) {
        std::ofstream{dir / name} << "x";
    }
    const auto files = expand_log_paths({dir, dir / "z.hlog"});
    ASSERT_EQ(files.size(), 3U);
    EXPECT_EQ(files[0].filename(), "a.hlog");
    EXPECT_EQ(files[1].filename(), "b.hlog");
    EXPECT_EQ(files[2].filename(), "z.hlog");
    std::filesystem::remove_all(dir);
}

// -- LiveLoop -------------------------------------------------------------------

TEST(LiveLoop, ConsumesProducerThreadInOrder) {
    using Loop = LiveLoop<1024>;
    auto queue = std::make_unique<Loop::Queue>();
    static constexpr std::int64_t kEvents = 200'000;

    class Counter final : public EventHandler {
    public:
        void on_market_event(const MarketEvent& e, EventContext& ctx) override {
            const auto price = std::get<TradeEvent>(e).price.raw();
            errors += price != next;
            ++next;
            if (next == kEvents) {
                ctx.stop();
            }
        }
        void on_timer(const TimerEvent&, EventContext&) override { ++timers; }
        std::int64_t next = 0;
        std::int64_t errors = 0;
        int timers = 0;
    } counter;

    SimulatedClock clock{at(1'000)};  // static clock: the timer below is due
    Loop loop{clock, *queue, counter};
    loop.context().schedule_at(at(500));
    loop.context().schedule_at(at(5'000));  // never due on this clock

    std::thread producer([&] {
        for (std::int64_t i = 0; i < kEvents; ++i) {
            while (!queue->try_push(trade(i, i))) {
                cpu_relax();
            }
        }
    });
    const LiveLoopStats stats = loop.run();
    producer.join();
    EXPECT_EQ(counter.next, kEvents);
    EXPECT_EQ(counter.errors, 0);
    EXPECT_EQ(stats.events, static_cast<std::uint64_t>(kEvents));
    EXPECT_EQ(counter.timers, 1);
}

TEST(LiveLoop, RequestStopFromAnotherThread) {
    using Loop = LiveLoop<16>;
    auto queue = std::make_unique<Loop::Queue>();
    class Idle final : public EventHandler {
    public:
        void on_market_event(const MarketEvent&, EventContext&) override {}
    } idle;
    RealtimeClock clock;
    Loop loop{clock, *queue, idle};
    std::atomic<bool> started{false};
    std::thread runner([&] {
        started = true;
        loop.run();
    });
    while (!started) {
        cpu_relax();
    }
    std::this_thread::sleep_for(10ms);
    loop.request_stop();
    runner.join();  // must return
    SUCCEED();
}

}  // namespace
}  // namespace hte
