#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstdlib>

#include "hte/core/decimal.hpp"
#include "hte/net/alpaca_paper.hpp"
#include "hte/net/websocket_client.hpp"

namespace {
using namespace hte;
using namespace std::chrono_literals;
volatile std::sig_atomic_t interrupted = 0;
void interrupt(int) {
    interrupted = 1;
}
bool stopped() {
    return interrupted != 0;
}

bool valid_header(const char* value) {
    return value && *value && std::ranges::all_of(std::string_view{value}, [](char c) {
               return c >= '!' && c <= '~';
           });
}

int fail(std::string_view reason) {
    std::fprintf(stderr, "hte_alpaca_paper: %.*s\n", static_cast<int>(reason.size()),
                 reason.data());
    return 1;
}

std::optional<QuoteEvent> next_quote(alpaca::Feed& feed, const Clock& clock, Timestamp close,
                                     const net::HttpHeaders& headers) {
    net::WebSocketConfig config;
    config.host = "stream.data.alpaca.markets";
    config.target = feed.target();
    config.handshake_headers = headers;
    config.subscribe_when = [&] { return feed.authenticated(); };
    config.subscribe_messages = {feed.subscription()};
    const auto deadline = std::min(close, clock.now() + 20s);
    std::optional<QuoteEvent> result;
    std::optional<net::WebSocketClient> client;
    net::WebSocketCallbacks callbacks;
    callbacks.on_message = [&](std::string_view body, Timestamp receive) {
        if (stopped() || receive >= deadline)
            return client->stop();
        const auto batch = feed.message(body, receive);
        if (!batch)
            return client->stop();
        for (const auto& event : batch->events) {
            if (const auto* status = std::get_if<InstrumentStatusEvent>(&event)) {
                result.reset();
                if (status->status != TradingStatus::Trading)
                    return client->stop();
            }
            if (const auto* q = std::get_if<QuoteEvent>(&event))
                result = *q;
        }
        if (result)
            client->stop();
    };
    callbacks.on_tick = [&](Timestamp now) {
        if (stopped() || now >= deadline)
            client->stop();
    };
    callbacks.on_disconnected = [&](std::string_view) { client->stop(); };
    client.emplace(std::move(config), std::move(callbacks), clock);
    client->run();
    return result;
}
}  // namespace

int main(int argc, char** argv) {
    using namespace hte;
    if (argc != 13 || std::string_view{argv[1]} != "--paper-buy-one") {
        std::fputs(
            "Usage: hte_alpaca_paper --paper-buy-one NYSE|NASDAQ YYYY-MM-DD SYMBOL "
            "TICK LOT MIN_QTY MIN_NOTIONAL ROUND_LOT LIMIT MAX_DAILY_LOSS NEW_JOURNAL\n",
            stderr);
        return 2;
    }
    const auto calendar = alpaca::calendar_target(argv[2], argv[3]);
    const auto tick = parse_fixed<Price>(argv[5]);
    const auto lot = parse_fixed<Quantity>(argv[6]);
    const auto minimum = parse_fixed<Quantity>(argv[7]);
    const auto notional_min = parse_fixed<Amount>(argv[8]);
    const auto round_lot = parse_fixed<Quantity>(argv[9]);
    const auto limit = parse_fixed<Price>(argv[10]);
    const auto loss = parse_fixed<Amount>(argv[11]);
    if (!calendar || !tick || !lot || !minimum || !notional_min || !round_lot || !limit || !loss)
        return fail("invalid reference data or limits");
    const Instrument inst{InstrumentId{0},
                          {argv[4], Venue::Alpaca, AssetClass::Equity, argv[4], "USD", *tick, *lot,
                           *minimum, *notional_min, SessionType::ExchangeSessions}};
    const auto* key = std::getenv("HTE_ALPACA_PAPER_KEY_ID");
    const auto* secret = std::getenv("HTE_ALPACA_PAPER_SECRET_KEY");
    if (!valid_header(key) || !valid_header(secret))
        return fail("missing or malformed paper credentials");
    std::signal(SIGINT, interrupt);
    std::signal(SIGTERM, interrupt);
    const net::HttpHeaders headers{{"APCA-API-KEY-ID", key}, {"APCA-API-SECRET-KEY", secret}};
    const auto response =
        net::https_get("paper-api.alpaca.markets", "443", *calendar, 10s, headers);
    if (!response || response->status != 200)
        return fail("calendar unavailable");
    const auto session = alpaca::parse_calendar(response->body, argv[2], argv[3]);
    if (!session)
        return fail("no calendar session");
    auto feed = alpaca::Feed::create(inst, *session, alpaca::Mode::Stream, *round_lot);
    if (!feed)
        return fail("invalid feed configuration");
    const RealtimeClock clock;
    net::AlpacaPaper broker{key, secret};
    const paper::Purchase request{inst.spec, *session, *limit, *loss, argv[12]};
    const auto result = paper::buy_once(
        request, clock, broker, [&] { return next_quote(*feed, clock, session->close, headers); },
        stopped);
    if (!result)
        return fail(paper::to_string(result.error()));
    std::printf("mode=paper state=%s cash=%s position=%s daily_change=%s\n",
                oms::to_string(result->state).data(), to_string(result->cash).c_str(),
                to_string(result->position).c_str(), to_string(result->daily_change).c_str());
    return result->state == oms::OrderState::Rejected ? 1 : 0;
}
