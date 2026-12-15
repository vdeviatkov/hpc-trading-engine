#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>

#include "hte/adapters/alpaca/market_data.hpp"
#include "hte/backtest/backtest.hpp"
#include "hte/data/log_event_source.hpp"

#include <unistd.h>

namespace hte::alpaca {
namespace {
using namespace std::chrono_literals;
constexpr InstrumentId id{0};
constexpr auto tick = Price::from_raw(10'000'000);
constexpr auto share = Quantity::from_raw(kFixedPointScale);
constexpr auto round_lot = *Quantity::from_units(25);
const Instrument stock{id,
                       {"XYZ",
                        Venue::Alpaca,
                        AssetClass::Equity,
                        "XYZ",
                        "USD",
                        tick,
                        share,
                        share,
                        {},
                        SessionType::ExchangeSessions}};

std::string fixture(std::string_view name) {
    std::ifstream file{std::filesystem::path{HTE_FIXTURES} / "alpaca" / name};
    EXPECT_TRUE(file);
    return std::string{std::istreambuf_iterator<char>{file}, {}};
}

std::vector<std::string> frames() {
    std::ifstream file{std::filesystem::path{HTE_FIXTURES} / "alpaca" / "stream.jsonl"};
    std::vector<std::string> result;
    for (std::string line; std::getline(file, line);) {
        result.push_back(line);
    }
    return result;
}

std::string change(std::string body, std::string_view from, std::string_view to) {
    return body.replace(body.find(from), from.size(), to);
}

Session early() {
    return parse_calendar(fixture("calendar.json"), "NYSE", "2026-11-27").value();
}

Feed client(Mode mode) {
    return Feed::create(stock, early(), mode, round_lot).value();
}

TEST(Alpaca, CalendarUsesExplicitOffsetsAndShortDays) {
    EXPECT_EQ(calendar_target("NYSE", "2026-11-27"),
              "/v3/calendar/NYSE?start=2026-11-27&end=2026-11-27&timezone=UTC");
    EXPECT_FALSE(calendar_target("NYSE", "2026-02-29"));
    EXPECT_FALSE(calendar_target("NYSE?", "2026-11-27"));
    const auto session = early();
    EXPECT_EQ(session.open, parse_rfc3339("2026-11-27T14:30:00Z").value());
    EXPECT_EQ(session.close - session.open, 3h + 30min);
    auto summer = fixture("calendar.json");
    for (auto pos = summer.find("2026-11-27"); pos != std::string::npos;
         pos = summer.find("2026-11-27")) {
        summer.replace(pos, 10, "2026-07-01");
    }
    summer = change(summer, "13:00:00-05:00", "16:00:00-04:00");
    summer = change(summer, "-05:00", "-04:00");
    const auto day = parse_calendar(summer, "NYSE", "2026-07-01");
    ASSERT_TRUE(day);
    EXPECT_EQ(day->open, parse_rfc3339("2026-07-01T13:30:00Z").value());
    EXPECT_EQ(day->close - day->open, 6h + 30min);
}

TEST(Alpaca, HolidaysAndUntrustedCalendarsFailClosed) {
    EXPECT_EQ(parse_calendar(fixture("holiday.json"), "NYSE", "2026-11-26"),
              std::unexpected{Error::Closed});
    const auto day = fixture("calendar.json");
    EXPECT_FALSE(parse_calendar(day, "NASDAQ", "2026-11-27"));
    EXPECT_FALSE(parse_calendar(day, "NYSE", "2026-11-26"));
    EXPECT_FALSE(parse_calendar(change(day, "13:00", "08:00"), "NYSE", "2026-11-27"));
    EXPECT_FALSE(parse_calendar(change(day, "2026-11-27T", "9999-11-27T"), "NYSE", "2026-11-27"));
    EXPECT_FALSE(Feed::create(stock, early(), Mode::Stream, {}));
    auto bad = stock;
    bad.spec.symbol = "XYZ/other";
    EXPECT_FALSE(Feed::create(bad, early(), Mode::Quotes, round_lot));
}

TEST(Alpaca, HistoricalPagesPreserveDecimalsAndEncodeOpaqueTokens) {
    auto feed = client(Mode::Quotes);
    EXPECT_TRUE(feed.target().starts_with("/v2/stocks/XYZ/quotes?feed=iex&sort=asc&asof=-"));
    auto first = feed.page(fixture("page.json"));
    ASSERT_TRUE(first);
    ASSERT_EQ(first->events.size(), 2U);
    const auto& quote = std::get<QuoteEvent>(first->events.back());
    EXPECT_EQ(quote.ask_price, Price::from_raw(100'000'000'001));
    EXPECT_EQ(quote.ask_quantity, *Quantity::from_units(4));
    EXPECT_EQ(first->next_page, "p+/=&");
    EXPECT_TRUE(feed.target().ends_with("&page_token=p%2B%2F%3D%26"));
    auto last = feed.page(change(fixture("page.json"), "\"p+/=&\"", "null"));
    ASSERT_TRUE(last);
    EXPECT_FALSE(last->next_page);
    EXPECT_EQ(std::get<InstrumentStatusEvent>(last->events.back()).status, TradingStatus::Closed);
    EXPECT_FALSE(feed.page(fixture("page.json")));
}

TEST(Alpaca, RejectsRepeatedTokenMalformedDataAndTimestampRegression) {
    auto feed = client(Mode::Quotes);
    auto page = fixture("page.json");
    ASSERT_TRUE(feed.page(page));
    EXPECT_EQ(feed.page(page), std::unexpected{Error::Pagination});
    EXPECT_EQ(feed.page(page), std::unexpected{Error::Protocol});
    EXPECT_FALSE(client(Mode::Quotes).page(change(page, "XYZ", "OTHER")));
    EXPECT_FALSE(client(Mode::Quotes).page(change(page, "100.000000001", "100.0000000001")));
    EXPECT_FALSE(client(Mode::Quotes).page(change(page, "100.000000001", "\"100\"")));
    EXPECT_FALSE(client(Mode::Quotes).page(change(page, "\"as\":4", "\"as\":-1")));
    EXPECT_FALSE(client(Mode::Quotes).page(change(page, "next_page_token", "unknown")));
    EXPECT_FALSE(client(Mode::Quotes).page(page.substr(0, 30)));
    EXPECT_FALSE(client(Mode::Bars).page(change(fixture("bars.json"), "\"h\":102", "\"h\":97")));
    auto reversed = client(Mode::Quotes);
    ASSERT_TRUE(reversed.page(change(page, "14:30", "15:30")));
    EXPECT_EQ(reversed.page(fixture("quotes.json")), std::unexpected{Error::Time});
}

TEST(Alpaca, RejectsAmbiguousJsonCurrencyAndMisalignedBars) {
    const auto page = fixture("page.json");
    EXPECT_FALSE(client(Mode::Quotes).page(page + " {}"));
    EXPECT_FALSE(client(Mode::Quotes).page(change(page, R"("bs":9)", R"("bs":9,"bs":3)")));
    EXPECT_FALSE(client(Mode::Quotes).page(change(page, "{", R"({"currency":"EUR",)")));
    EXPECT_TRUE(client(Mode::Quotes).page(change(page, "{", R"({"currency":"USD",)")));
    EXPECT_FALSE(client(Mode::Bars).page(change(fixture("bars.json"), "14:30:00", "14:30:10")));
    EXPECT_FALSE(parse_calendar(change(fixture("calendar.json"), "{", R"({"calendar":[],)"), "NYSE",
                                "2026-11-27"));
    EXPECT_FALSE(client(Mode::Stream).message("[]", early().open));
}

TEST(Alpaca, HistoricalHaltsFilterOverlappingBarsAndCarryAcrossPages) {
    const auto day = early();
    std::istringstream intervals{fixture("halts.txt")};
    auto bars = Feed::create(stock, day, Mode::Bars, round_lot, &intervals).value();
    auto data = bars.page(fixture("bars.json"));
    ASSERT_TRUE(data);
    ASSERT_EQ(data->events.size(), 5U);
    EXPECT_EQ(std::get<InstrumentStatusEvent>(data->events[0]).status, TradingStatus::Halted);
    EXPECT_EQ(std::get<InstrumentStatusEvent>(data->events[1]).status, TradingStatus::Trading);
    EXPECT_EQ(std::get<BarEvent>(data->events[2]).header.receive_time, day.close - 1min);
    EXPECT_EQ(std::get<InstrumentStatusEvent>(data->events[3]).status, TradingStatus::Halted);
    EXPECT_EQ(std::get<InstrumentStatusEvent>(data->events[4]).status, TradingStatus::Closed);

    std::istringstream times{fixture("halts.txt")};
    auto quotes = Feed::create(stock, day, Mode::Quotes, round_lot, &times).value();
    const auto page = fixture("page.json");
    auto first = quotes.page(change(page, "14:30:00", "14:30:05"));
    ASSERT_TRUE(first);
    ASSERT_EQ(first->events.size(), 1U);
    EXPECT_EQ(std::get<InstrumentStatusEvent>(first->events[0]).status, TradingStatus::Halted);
    auto last = quotes.page(change(change(page, "14:30:00", "14:30:35"), R"("p+/=&")", "null"));
    ASSERT_TRUE(last);
    ASSERT_EQ(last->events.size(), 4U);
    EXPECT_EQ(std::get<InstrumentStatusEvent>(last->events[0]).status, TradingStatus::Trading);
    EXPECT_EQ(std::get<QuoteEvent>(last->events[1]).header.receive_time, day.open + 35s);
    EXPECT_EQ(std::get<InstrumentStatusEvent>(last->events[2]).status, TradingStatus::Halted);
    EXPECT_EQ(std::get<InstrumentStatusEvent>(last->events[3]).status, TradingStatus::Closed);
}

TEST(Alpaca, RejectsUntrustedHaltSchedules) {
    const auto halts = fixture("halts.txt");
    for (const auto& input :
         {std::string{}, change(halts, "XYZ", "ABC"), change(halts, "14:30", "14:29"),
          change(halts, "17:59:30", "14:30:15"), change(halts, "18:00", "18:01"), halts + "bad"}) {
        std::istringstream stream{input};
        EXPECT_FALSE(Feed::create(stock, early(), Mode::Bars, round_lot, &stream));
    }
    std::istringstream stream{halts};
    EXPECT_FALSE(Feed::create(stock, early(), Mode::Stream, round_lot, &stream));
}

TEST(Alpaca, HistoricalQuoteSizesUseDateSpecificUnits) {
    auto session = early();
    session.open -= std::chrono::days{400};
    session.close -= std::chrono::days{400};
    auto feed = Feed::create(stock, session, Mode::Quotes, round_lot).value();
    auto batch = feed.page(
        change(fixture("page.json"), "2026-11-27", format_rfc3339(session.open).substr(0, 10)));
    ASSERT_TRUE(batch);
    ASSERT_EQ(batch->events.size(), 2U);
    EXPECT_EQ(std::get<QuoteEvent>(batch->events.back()).ask_quantity, *Quantity::from_units(100));
}

TEST(Alpaca, StreamAuthSubscriptionHaltAndResume) {
    auto feed = client(Mode::Stream);
    const auto messages = frames();
    const auto start = early().open;
    ASSERT_EQ(messages.size(), 9U);
    EXPECT_EQ(feed.target(), "/v2/iex");
    EXPECT_EQ(feed.subscription(),
              R"({"action":"subscribe","quotes":["XYZ"],"bars":["XYZ"],"statuses":["XYZ"]})");
    ASSERT_TRUE(feed.message(messages[0], start));
    EXPECT_FALSE(feed.authenticated());
    ASSERT_TRUE(feed.message(messages[1], start));
    EXPECT_TRUE(feed.authenticated());
    EXPECT_FALSE(feed.subscribed());
    ASSERT_TRUE(feed.message(messages[2], start));
    EXPECT_TRUE(feed.subscribed());
    const auto quote = feed.message(messages[3], start + 1s);
    ASSERT_TRUE(quote);
    ASSERT_EQ(quote->events.size(), 2U);
    const auto& q = std::get<QuoteEvent>(quote->events.back());
    EXPECT_EQ(q.header.receive_time, start + 1s);
    EXPECT_EQ(q.header.exchange_time, start + 123456789ns);
    EXPECT_EQ(q.ask_quantity, *Quantity::from_units(50));
    EXPECT_EQ(q.bid_quantity, *Quantity::from_units(75));
    auto halted = feed.message(messages[4], start + 7s);
    ASSERT_TRUE(halted);
    ASSERT_EQ(halted->events.size(), 1U);
    EXPECT_EQ(std::get<InstrumentStatusEvent>(halted->events.front()).status,
              TradingStatus::Halted);
    auto resumed = feed.message(messages[5], start + 36s);
    ASSERT_TRUE(resumed);
    EXPECT_EQ(std::get<InstrumentStatusEvent>(resumed->events.front()).status,
              TradingStatus::Trading);
    EXPECT_TRUE(feed.message(messages[6], start + 61s).value().events.empty());
    const auto bar = feed.message(messages[7], start + 121s);
    ASSERT_TRUE(bar);
    EXPECT_EQ(std::get<BarEvent>(bar->events.front()).volume, *Quantity::from_units(203));
    EXPECT_EQ(feed.message(messages[8], start + 122s), std::unexpected{Error::Venue});
    EXPECT_FALSE(feed.subscribed());
    EXPECT_FALSE(feed.message(messages[0], start + 123s));
}

TEST(Alpaca, StreamRejectsDataBeforeAuthAndMissingStatusSubscription) {
    const auto messages = frames();
    const auto time = early().open;
    auto feed = client(Mode::Stream);
    EXPECT_EQ(feed.message(messages[3], time), std::unexpected{Error::Protocol});
    auto second = client(Mode::Stream);
    ASSERT_TRUE(second.message(messages[0], time));
    ASSERT_TRUE(second.message(messages[1], time));
    EXPECT_FALSE(
        second.message(change(messages[2], "\"statuses\":[\"XYZ\"]", "\"statuses\":[]"), time));
    EXPECT_FALSE(second.subscribed());
}

TEST(Alpaca, StreamRejectsFutureQuotesAndStaleResumptions) {
    const auto data = frames();
    const auto start = early().open;
    auto feed = client(Mode::Stream);
    for (auto i : {0U, 1U, 2U}) {
        ASSERT_TRUE(feed.message(data[i], start));
    }
    auto second = feed;
    EXPECT_EQ(second.message(data[3], start), std::unexpected{Error::Time});
    ASSERT_TRUE(feed.message(data[4], start + 7s));
    EXPECT_TRUE(
        feed.message(change(data[5], R"("3")", R"("7")"), start + 36s).value().events.empty());
    EXPECT_TRUE(
        feed.message(change(data[3], "14:30:00", "14:30:36"), start + 37s).value().events.empty());
    EXPECT_EQ(feed.message(change(data[5], "14:30:35", "14:30:04"), start + 38s),
              std::unexpected{Error::Time});
}

TEST(Alpaca, UtpQuotationResumptionDoesNotReleaseTradingHalt) {
    auto feed = client(Mode::Stream);
    const auto data = frames();
    const auto start = early().open;
    for (auto i : {0U, 1U, 2U}) {
        ASSERT_TRUE(feed.message(data[i], start));
    }
    const auto resume = change(data[5], "\"z\":\"A\"", "\"z\":\"C\"");
    for (auto code : {"H", "P", "Q", "unknown", "T"}) {
        const auto result =
            feed.message(change(resume, "\"3\"", std::string{"\""} + code + "\""), start + 36s);
        ASSERT_TRUE(result);
        ASSERT_EQ(result->events.size(), 1U);
        EXPECT_EQ(std::get<InstrumentStatusEvent>(result->events.front()).status,
                  std::string_view{code} == "T" ? TradingStatus::Trading : TradingStatus::Halted);
    }
}

TEST(Alpaca, HistoricalBarsAndQuotesReplayInsideTheSessionThroughOms) {
    InstrumentRegistry registry;
    ASSERT_EQ(registry.add(stock.spec), id);
    for (const auto mode : {Mode::Quotes, Mode::Bars}) {
        auto feed = client(mode);
        const bool bars = mode == Mode::Bars;
        if (bars) {
            EXPECT_TRUE(feed.target().ends_with("&timeframe=1Min&adjustment=raw"));
        }
        auto page = feed.page(fixture(bars ? "bars.json" : "quotes.json"));
        ASSERT_TRUE(page);
        ASSERT_EQ(page->events.size(), 4U);
        EXPECT_EQ(std::get<InstrumentStatusEvent>(page->events.front()).status,
                  TradingStatus::Trading);
        const auto path =
            std::filesystem::temp_directory_path() / ("hte-alpaca-" + std::to_string(::getpid()));
        ASSERT_TRUE(std::filesystem::create_directory(path));
        auto writer =
            EventLogWriter::create(path / "data.hlog", {kEventLogVersion, early().open, "test"});
        ASSERT_TRUE(writer);
        ASSERT_TRUE(writer->write_instrument(early().open, stock));
        for (const auto& event : page->events) {
            ASSERT_TRUE(writer->write_event(header_of(event).receive_time, event));
        }
        ASSERT_TRUE(writer->close());
        LogEventSource source{{path / "data.hlog"}};
        const auto cash = *Amount::from_units(1000);
        const backtest::Config config{id,   bars ? backtest::Feed::Bar : backtest::Feed::Quote,
                                      cash, {share, cash, share, cash, cash, {}, 500, 2, 1s, 1s},
                                      0ns,  0,
                                      0,    {}};
        std::size_t calls = 0;
        const auto day = early();
        const auto result =
            backtest::run(source, registry, config, path / "journal",
                          [&](const backtest::View& view) -> std::optional<oms::OrderIntent> {
                              EXPECT_GE(view.now, day.open);
                              EXPECT_LT(view.now, day.close);
                              if (calls++ == 0) {
                                  EXPECT_EQ(view.now, day.open + (bars ? 1min : 0min));
                                  return oms::OrderIntent{id,
                                                          Side::Buy,
                                                          OrderType::Limit,
                                                          TimeInForce::GoodTillCancel,
                                                          view.quote.ask_price,
                                                          share};
                              }
                              return std::nullopt;
                          });
        ASSERT_TRUE(result);
        EXPECT_EQ(calls, 2U);
        EXPECT_EQ(result->fills, 1U);
        EXPECT_EQ(result->position, share);
        EXPECT_EQ(result->last_mark, day.close - (bars ? 1min : 1ns));
        EXPECT_EQ(result->net_pnl, Amount::from_raw(bars ? 1'980'000'000 : 1'010'000'000));
        std::filesystem::remove_all(path);
    }
}
}  // namespace
}  // namespace hte::alpaca
