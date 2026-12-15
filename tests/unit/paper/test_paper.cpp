#include <gtest/gtest.h>

#include <fstream>
#include <iterator>

#include "hte/core/decimal.hpp"
#include "hte/net/alpaca_paper.hpp"
#include "hte/paper/coinbase.hpp"

#include <unistd.h>

namespace hte::paper {
namespace {
using namespace std::chrono_literals;
using State = oms::OrderState;
constexpr auto one = Quantity::from_raw(kFixedPointScale);
constexpr Price tick = Price::from_raw(10'000'000);
constexpr auto budget = *Amount::from_units(200);
const auto now = *parse_rfc3339("2026-11-27T14:30:01Z");

std::string fixture(std::string_view name) {
    std::ifstream file{std::string{HTE_FIXTURES} + "/" + std::string{name} + ".json"};
    EXPECT_TRUE(file);
    return {std::istreambuf_iterator<char>{file}, {}};
}
std::string change(std::string text, std::string_view from, std::string_view to) {
    const auto pos = text.find(from);
    EXPECT_NE(pos, std::string::npos);
    if (pos != std::string::npos)
        text.replace(pos, from.size(), to);
    return text;
}

class Paper : public ::testing::Test {
protected:
    SimulatedClock clock{now};
    const std::filesystem::path journal =
        std::filesystem::temp_directory_path() /
        ("hte-paper-" + std::to_string(::getpid()) + "-" +
         ::testing::UnitTest::GetInstance()->current_test_info()->name());
    bool owned{};
    void SetUp() override {
        ASSERT_FALSE(std::filesystem::exists(journal));
        owned = true;
    }
    void TearDown() override {
        if (owned)
            std::filesystem::remove(journal);
    }
};

class Local : public Paper {
protected:
    const std::string snapshot = fixture("coinbase/paper_snapshot");
    const std::string update = fixture("coinbase/paper_update");
    coinbase::Product product{{"BTC-USD",
                               Venue::Coinbase,
                               AssetClass::CryptoSpot,
                               "BTC",
                               "USD",
                               tick,
                               one,
                               one,
                               {},
                               SessionType::Continuous},
                              "test"};
};

TEST_F(Local, LostAndDuplicateExecutionsAreBookedOnce) {
    Coinbase session{product, clock, one, budget, journal};
    const auto& m = session.monitor();
    session.message(snapshot, now, oms::Delivery::Lost);
    ASSERT_EQ(m.state, Stop::Running);
    EXPECT_EQ(m.observations, 1U);
    EXPECT_EQ(m.reconciled, 1U);
    EXPECT_EQ(m.position, one);
    EXPECT_EQ(m.cash, *parse_fixed<Amount>("9899.919985"));
    EXPECT_EQ(m.pnl, *parse_fixed<Amount>("-0.080015"));
    ASSERT_TRUE(clock.advance_by(1s));
    session.message(update, clock.now(), oms::Delivery::Duplicate);
    EXPECT_EQ(m.observations, 2U);
    EXPECT_EQ(m.fills, 2U);
    EXPECT_EQ(m.position, Quantity{});
    EXPECT_EQ(m.pnl, *parse_fixed<Amount>("-5.13751"));
    session.stop();
    session.message(snapshot, clock.now());
    EXPECT_EQ(m.state, Stop::Operator);
    EXPECT_EQ(m.observations, 2U);
}

TEST_F(Local, LossStopsOnMarkBeforeNextIntent) {
    Coinbase session{product, clock, one, *Amount::from_units(5), journal};
    session.message(snapshot, now);
    session.message(update, now);
    EXPECT_EQ(session.monitor().state, Stop::Loss);
    EXPECT_EQ(session.monitor().submitted, 1U);
    EXPECT_EQ(session.monitor().position, one);
}
TEST_F(Local, LossIncludesFeeImmediately) {
    Coinbase session{product, clock, one, *parse_fixed<Amount>("0.080015"), journal};
    session.message(snapshot, now);
    EXPECT_EQ(session.monitor().state, Stop::Loss);
}
TEST_F(Local, DisconnectIsSticky) {
    Coinbase session{product, clock, one, budget, journal};
    session.message(snapshot, now);
    session.stop(Stop::Disconnect);
    session.message(update, now);
    EXPECT_EQ(session.monitor().state, Stop::Disconnect);
    EXPECT_EQ(session.monitor().observations, 1U);
}
TEST_F(Local, GapInvalidatesBeforeDecision) {
    Coinbase session{product, clock, one, budget, journal};
    session.message(snapshot, now);
    session.message(change(update, "sequence_num\": 1", "sequence_num\": 3"), now);
    EXPECT_EQ(session.monitor().state, Stop::Market);
    EXPECT_EQ(session.monitor().observations, 1U);
}
TEST_F(Local, MalformedTailCannotTradePartialFrame) {
    Coinbase session{product, clock, one, budget, journal};
    session.message(change(snapshot, "offer", "bad"), now);
    EXPECT_EQ(session.monitor().state, Stop::Market);
    EXPECT_EQ(session.monitor().submitted, 0U);
}
TEST_F(Local, MissingSequenceFailsClosed) {
    Coinbase session{product, clock, one, budget, journal};
    session.message(change(snapshot, "sequence_num", "missing"), now);
    EXPECT_EQ(session.monitor().state, Stop::Market);
    EXPECT_EQ(session.monitor().submitted, 0U);
}
TEST_F(Local, StaleExchangeTimeStops) {
    Coinbase session{product, clock, one, budget, journal};
    ASSERT_TRUE(clock.advance_by(3s));
    session.message(snapshot, clock.now());
    EXPECT_EQ(session.monitor().state, Stop::Stale);
    EXPECT_EQ(session.monitor().submitted, 0U);
}
TEST_F(Local, SilenceStopsEvenWithoutAnIntent) {
    Coinbase session{product, clock, one, budget, journal};
    session.message(snapshot, now);
    ASSERT_TRUE(clock.advance_by(2s + 1ns));
    session.tick();
    EXPECT_EQ(session.monitor().state, Stop::Stale);
}
TEST_F(Local, NoDayRollover) {
    Coinbase session{product, clock, one, budget, journal};
    ASSERT_TRUE(clock.advance_by(24h));
    session.tick();
    EXPECT_EQ(session.monitor().state, Stop::Clock);
}
TEST_F(Local, DisabledProductCannotStart) {
    product.trading_disabled = true;
    Coinbase session{product, clock, one, budget, journal};
    session.message(snapshot, now);
    EXPECT_EQ(session.monitor().state, Stop::Configuration);
    EXPECT_FALSE(std::filesystem::exists(journal));
}
TEST_F(Local, PartialFillExpiresResidualAndRecoversGap) {
    Coinbase session{product, clock, *Quantity::from_units(2), budget, journal};
    session.message(snapshot, now, oms::Delivery::Lost);
    EXPECT_EQ(session.monitor().state, Stop::Running);
    EXPECT_EQ(session.monitor().position, one);
    EXPECT_EQ(session.monitor().reconciled, 1U);
}

static_assert(std::is_final_v<net::AlpacaPaper>);
static_assert(!std::is_constructible_v<oms::OrderManager, const InstrumentRegistry&, const Clock&,
                                       oms::AdmissionLimits, const std::map<std::string, Amount>&,
                                       const std::filesystem::path&, oms::ExecutionGateway*>);

class Broker : public Paper, public Transport {
protected:
    Purchase request{{"XYZ",
                      Venue::Alpaca,
                      AssetClass::Equity,
                      "XYZ",
                      "USD",
                      tick,
                      one,
                      one,
                      {},
                      SessionType::ExchangeSessions},
                     {now - 1s, now + 1h},
                     *parse_fixed<Price>("100.02"),
                     budget,
                     journal};
    QuoteEvent quote{{InstrumentId{0}, now, now}, *Price::from_units(100), one, request.limit, one};
    std::string before = fixture("alpaca/paper_account"), after = before;
    std::string open = "[]", positions = "[]", after_positions = "[]";
    const std::string working = fixture("alpaca/paper_order");
    const std::string canceled = change(working, "\"new\"", "\"canceled\"");
    net::HttpResponse post{200, working}, lookup{200, canceled}, cancel{204, {}};
    int submits{}, cancels{}, queries{};
    bool delay{}, interrupt{}, stop_after_post{}, disconnected{};
    std::optional<net::HttpResponse> first_lookup;
    std::expected<Receipt, PaperError> run() {
        return buy_once(
            request, clock, *this,
            [&]() -> std::optional<QuoteEvent> {
                if (disconnected)
                    return {};
                return quote;
            },
            [&] { return interrupt; });
    }

    void fill() {
        auto body = change(working, "\"new\"", "\"filled\"");
        body = change(body, "\"filled_qty\": \"0\"", "\"filled_qty\": \"1\"");
        body = change(body, "\"filled_avg_price\": null", "\"filled_avg_price\": \"100.01\"");
        lookup = {200,
                  change(body, "\"filled_at\": null", "\"filled_at\": \"2026-11-27T14:30:01Z\"")};
        after = change(before, "\"cash\": \"10000\"", "\"cash\": \"9899.99\"");
        after_positions = fixture("alpaca/paper_position");
    }

private:
    net::HttpResponse send(Method method, const std::string& target, const std::string& body,
                           const std::function<bool()>& allow_write) override {
        if (method == Method::Submit) {
            if (delay) {
                EXPECT_TRUE(clock.advance_by(3s));
            }
            if (!allow_write())
                return {};
            ++submits;
            EXPECT_EQ(target, "/v2/orders");
            EXPECT_EQ(
                body,
                R"({"symbol":"XYZ","qty":"1","side":"buy","type":"limit","time_in_force":"gtc","extended_hours":false,"limit_price":"100.02","client_order_id":"hte-1795789801000000000-1"})");
            if (stop_after_post)
                interrupt = true;
            return post;
        }
        EXPECT_TRUE(body.empty());
        if (method == Method::Cancel) {
            ++cancels;
            EXPECT_EQ(target, "/v2/orders/ac2e7b75-77af-4550-8787-58bd0d47fa38");
            return cancel;
        }
        if (target == "/v2/account")
            return {200, submits ? after : before};
        if (target == "/v2/positions")
            return {200, submits ? after_positions : positions};
        if (target == "/v2/orders?status=open")
            return {200, open};
        EXPECT_EQ(target,
                  "/v2/orders:by_client_order_id?client_order_id=hte-1795789801000000000-1");
        ++queries;
        if (queries == 1 && first_lookup)
            return *first_lookup;
        return lookup;
    }
};

TEST_F(Broker, CalendarAndAuthenticatedQuoteFramesThroughOms) {
    const auto session = alpaca::parse_calendar(fixture("alpaca/calendar"), "NYSE", "2026-11-27");
    ASSERT_TRUE(session);
    request.session = *session;
    auto feed = alpaca::Feed::create({InstrumentId{0}, request.spec}, *session,
                                     alpaca::Mode::Stream, *Quantity::from_units(100));
    ASSERT_TRUE(feed);
    std::ifstream frames{std::string{HTE_FIXTURES} + "/alpaca/stream.jsonl"};
    auto source = [&]() -> std::optional<QuoteEvent> {
        std::string frame;
        while (std::getline(frames, frame)) {
            const auto batch = feed->message(frame, clock.now());
            if (!batch)
                return {};
            for (const auto& event : batch->events) {
                if (const auto* q = std::get_if<QuoteEvent>(&event))
                    return *q;
            }
        }
        return {};
    };
    fill();
    post = lookup;
    const auto result = buy_once(request, clock, *this, source, [] { return false; });
    ASSERT_TRUE(result);
    EXPECT_EQ(result->state, State::Filled);
    EXPECT_EQ(submits, 1);
    EXPECT_EQ(cancels, 0);
    EXPECT_EQ(queries, 1);
}
TEST_F(Broker, TerminalConfirmationCannotContradictPost) {
    fill();
    post = lookup;
    lookup = {200, canceled};
    EXPECT_EQ(run(), std::unexpected(PaperError::Unresolved));
    EXPECT_EQ(submits, 1);
    EXPECT_EQ(cancels, 0);
}
TEST_F(Broker, WorkingOrderCanceledAndConfirmed) {
    const auto result = run();
    ASSERT_TRUE(result);
    EXPECT_EQ(result->state, State::Canceled);
    EXPECT_EQ(submits, 1);
    EXPECT_EQ(cancels, 1);
    EXPECT_EQ(queries, 1);
}
TEST_F(Broker, FillWinsLostCancelEvenAfterStop) {
    fill();
    cancel = {};
    stop_after_post = true;
    const auto result = run();
    ASSERT_TRUE(result);
    EXPECT_EQ(result->state, State::Filled);
    EXPECT_EQ(result->position, one);
    EXPECT_EQ(result->cash, *parse_fixed<Amount>("9899.99"));
    EXPECT_EQ(submits, 1);
    EXPECT_EQ(cancels, 1);
}
TEST_F(Broker, LostPostFoundWorkingThenCanceledOnce) {
    post = {};
    first_lookup = net::HttpResponse{200, working};
    const auto result = run();
    ASSERT_TRUE(result);
    EXPECT_EQ(result->state, State::Canceled);
    EXPECT_EQ(submits, 1);
    EXPECT_EQ(cancels, 1);
    EXPECT_EQ(queries, 2);
}
TEST_F(Broker, LostPostAndTransientMissingOrderRecoverFill) {
    fill();
    post = {};
    first_lookup = net::HttpResponse{404, {}};
    const auto result = run();
    ASSERT_TRUE(result);
    EXPECT_EQ(result->state, State::Filled);
    EXPECT_EQ(submits, 1);
    EXPECT_EQ(cancels, 0);
    EXPECT_EQ(queries, 2);
}
TEST_F(Broker, MissingIsNeverProofOfRejection) {
    post = {};
    lookup = {404, {}};
    EXPECT_EQ(run(), std::unexpected(PaperError::Unresolved));
    EXPECT_EQ(submits, 1);
    EXPECT_EQ(cancels, 0);
    EXPECT_EQ(queries, 4);
}
TEST_F(Broker, SuccessfulDeleteIsNotTerminal) {
    lookup = {200, change(working, "\"new\"", "\"pending_cancel\"")};
    EXPECT_EQ(run(), std::unexpected(PaperError::Unresolved));
    EXPECT_EQ(cancels, 1);
    EXPECT_EQ(submits, 1);
}
TEST_F(Broker, VerifiedRejection) {
    post = {422, {}};
    lookup = {200, change(working, "\"new\"", "\"rejected\"")};
    const auto result = run();
    ASSERT_TRUE(result);
    EXPECT_EQ(result->state, State::Rejected);
    EXPECT_EQ(cancels, 0);
}
TEST_F(Broker, WrongUuidStaysUnknown) {
    lookup.body = change(canceled, "ac2e", "bc2e");
    EXPECT_EQ(run(), std::unexpected(PaperError::Unresolved));
}
TEST_F(Broker, ForeignOrderCannotBeCanceled) {
    post = {};
    lookup.body = change(working, "hte-", "bad-");
    EXPECT_EQ(run(), std::unexpected(PaperError::Unresolved));
    EXPECT_EQ(cancels, 0);
}
TEST_F(Broker, InvalidFillPrecisionFailsClosed) {
    fill();
    lookup.body = change(lookup.body, "100.01", "100.0100000001");
    EXPECT_EQ(run(), std::unexpected(PaperError::Unresolved));
}
TEST_F(Broker, PartialAcknowledgementCancelsAndRequiresReview) {
    post.body = change(working, "\"new\"", "\"partially_filled\"");
    post.body = change(post.body, "\"filled_qty\": \"0\"", "\"filled_qty\": \"0.5\"");
    post.body = change(post.body, "\"filled_avg_price\": null", "\"filled_avg_price\": \"100.01\"");
    EXPECT_EQ(run(), std::unexpected(PaperError::Unresolved));
    EXPECT_EQ(cancels, 1);
    EXPECT_EQ(submits, 1);
}
TEST_F(Broker, LookupMustKeepIdentityAcrossPendingStates) {
    post = {};
    first_lookup = net::HttpResponse{200, change(working, "\"new\"", "\"pending_cancel\"")};
    lookup.body = change(canceled, "ac2e", "bc2e");
    EXPECT_EQ(run(), std::unexpected(PaperError::Unresolved));
    EXPECT_EQ(cancels, 0);
}
TEST_F(Broker, AlreadyCancelingOnlyPolls) {
    post = {};
    first_lookup = net::HttpResponse{200, change(working, "\"new\"", "\"pending_cancel\"")};
    const auto result = run();
    ASSERT_TRUE(result);
    EXPECT_EQ(result->state, State::Canceled);
    EXPECT_EQ(queries, 2);
    EXPECT_EQ(cancels, 0);
}
TEST_F(Broker, UnsupportedPartialFillIsNotInvented) {
    lookup.body = change(working, "\"new\"", "\"partially_filled\"");
    EXPECT_EQ(run(), std::unexpected(PaperError::Unresolved));
}
TEST_F(Broker, NoOrdersWhileBlocked) {
    before = change(before, "trading_blocked\": false", "trading_blocked\": true");
    EXPECT_EQ(run(), std::unexpected(PaperError::Account));
    EXPECT_EQ(submits, 0);
}
TEST_F(Broker, DuplicateKeyBlocksAdmission) {
    before = change(before, "{", "{\"cash\":\"10\",");
    EXPECT_EQ(run(), std::unexpected(PaperError::Account));
    EXPECT_EQ(submits, 0);
}
TEST_F(Broker, ExistingPositionsBlockAdmission) {
    positions = fixture("alpaca/paper_position");
    EXPECT_EQ(run(), std::unexpected(PaperError::Account));
    EXPECT_EQ(submits, 0);
}
TEST_F(Broker, ClosedSessionCannotSubmit) {
    request.session.close = now;
    EXPECT_EQ(run(), std::unexpected(PaperError::Market));
    EXPECT_EQ(submits, 0);
}
TEST_F(Broker, OpenOrdersBlockAdmission) {
    open = "[" + working + "]";
    EXPECT_EQ(run(), std::unexpected(PaperError::Account));
    EXPECT_EQ(submits, 0);
}
TEST_F(Broker, PriorLossReducesBudget) {
    before = change(before, "last_equity\": \"10000\"", "last_equity\": \"10100\"");
    EXPECT_EQ(run(), std::unexpected(PaperError::Account));
    EXPECT_EQ(submits, 0);
}
TEST_F(Broker, PriceBandCheckedBeforeSend) {
    request.limit = *Price::from_units(150);
    EXPECT_EQ(run(), std::unexpected(PaperError::Risk));
    EXPECT_EQ(submits, 0);
}
TEST_F(Broker, DisconnectBeforeQuoteStopsAdmission) {
    disconnected = true;
    EXPECT_EQ(run(), std::unexpected(PaperError::Market));
    EXPECT_EQ(submits, 0);
}
TEST_F(Broker, StaleQuoteStopsAdmission) {
    ASSERT_TRUE(clock.advance_by(3s));
    EXPECT_EQ(run(), std::unexpected(PaperError::Market));
    EXPECT_EQ(submits, 0);
}
TEST_F(Broker, NoWriteWhenQuoteExpiresDuringHandshake) {
    delay = true;
    EXPECT_EQ(run(), std::unexpected(PaperError::Market));
    EXPECT_EQ(queries, 0);
    EXPECT_EQ(submits, 0);
    EXPECT_EQ(cancels, 0);
}
TEST_F(Broker, StopBeforeSend) {
    interrupt = true;
    EXPECT_EQ(run(), std::unexpected(PaperError::Interrupted));
    EXPECT_EQ(submits, 0);
}
TEST_F(Broker, PositionsMustAgree) {
    fill();
    after_positions = "[]";
    EXPECT_EQ(run(), std::unexpected(PaperError::Mismatch));
}
TEST_F(Broker, CashMustAgree) {
    fill();
    after = before;
    EXPECT_EQ(run(), std::unexpected(PaperError::Mismatch));
}
TEST_F(Broker, JournalCannotBeReused) {
    ASSERT_TRUE(run());
    EXPECT_EQ(run(), std::unexpected(PaperError::Journal));
    EXPECT_EQ(submits, 1);
}
}  // namespace
}  // namespace hte::paper
