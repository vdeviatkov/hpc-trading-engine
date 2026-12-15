// Explicitly invoked data-only client. No trading API routes or order credentials in logs.
#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string_view>

#include "hte/adapters/alpaca/market_data.hpp"
#include "hte/core/decimal.hpp"
#include "hte/data/event_log.hpp"
#include "hte/net/https_client.hpp"
#include "hte/net/websocket_client.hpp"

namespace {
using namespace hte;
using namespace std::chrono_literals;
volatile std::sig_atomic_t interrupted = 0;
void interrupt(int) {
    interrupted = 1;
}

int fail(std::string_view reason) {
    std::fprintf(stderr, "hte_alpaca_data: %.*s\n", static_cast<int>(reason.size()), reason.data());
    return 1;
}

bool valid_header(const char* value) {
    return value && *value && std::ranges::all_of(std::string_view{value}, [](char c) {
               return c >= '!' && c <= '~';
           });
}

bool write_batch(EventLogWriter& writer, const alpaca::Batch& batch) {
    for (const auto& event : batch.events) {
        if (!writer.write_event(header_of(event).receive_time, event)) {
            return false;
        }
    }
    return true;
}

bool history(alpaca::Feed& feed, const net::HttpHeaders& headers, EventLogWriter& writer) {
    while (!interrupted) {
        auto response = net::https_get("data.alpaca.markets", "443", feed.target(), 20s, headers);
        if (!response || response->status != 200) {
            return false;
        }
        auto batch = feed.page(response->body);
        if (!batch) {
            fail(alpaca::to_string(batch.error()));
            return false;
        }
        if (!write_batch(writer, *batch)) {
            return false;
        }
        if (!batch->next_page) {
            return true;
        }
    }
    return false;
}

// All callbacks and writes run on the WebSocket thread. Losing the connection
// may conceal a status change, so never carry trading state across a reconnect.
bool stream(alpaca::Feed& feed, const net::HttpHeaders& headers, EventLogWriter& writer,
            const Clock& clock, Timestamp close) {
    net::WebSocketConfig config;
    config.host = "stream.data.alpaca.markets";
    config.target = feed.target();
    config.handshake_headers = headers;
    config.subscribe_when = [&] { return feed.authenticated(); };
    config.subscribe_messages = {feed.subscription()};
    config.stale_timeout = 120s;
    std::optional<net::WebSocketClient> client;
    bool finished = false;
    const auto finish = [&] {
        finished = feed.subscribed() && writer.write_event(close, feed.close_event());
        client->stop();
    };
    net::WebSocketCallbacks callbacks;
    callbacks.on_message = [&](std::string_view body, Timestamp receive) {
        if (receive >= close) {
            finish();
            return;
        }
        auto batch = feed.message(body, receive);
        if (!batch || !write_batch(writer, *batch)) {
            if (!batch) {
                fail(alpaca::to_string(batch.error()));
            }
            client->stop();
        }
    };
    callbacks.on_tick = [&](Timestamp now) {
        if (now >= close) {
            finish();
        } else if (interrupted || !writer.flush()) {
            client->stop();
        }
    };
    callbacks.on_disconnected = [&](std::string_view) { client->stop(); };
    client.emplace(std::move(config), std::move(callbacks), clock);
    client->run();
    return finished;
}
}  // namespace

int main(int argc, char** argv) {
    using namespace hte;
    using namespace std::chrono_literals;
    if (argc != 11 && argc != 12) {
        std::fputs(
            "Usage: hte_alpaca_data bars|quotes|stream NYSE|NASDAQ YYYY-MM-DD SYMBOL "
            "TICK LOT MIN_QTY MIN_NOTIONAL ROUND_LOT NEW_FILE.hlog [HISTORICAL_HALTS]\n",
            stderr);
        return 2;
    }
    const std::string_view operation = argv[1];
    alpaca::Mode mode{};
    if (operation == "bars") {
        mode = alpaca::Mode::Bars;
    } else if (operation == "quotes") {
        mode = alpaca::Mode::Quotes;
    } else if (operation == "stream") {
        mode = alpaca::Mode::Stream;
    } else {
        return fail("unknown operation");
    }
    std::ifstream halts;
    if (argc == 12) {
        halts.open(argv[11]);
        if (!halts || mode == alpaca::Mode::Stream) {
            return fail("halt file requires readable historical input");
        }
    }
    const auto calendar = alpaca::calendar_target(argv[2], argv[3]);
    const auto tick = parse_fixed<Price>(argv[5]);
    const auto lot = parse_fixed<Quantity>(argv[6]);
    const auto minimum = parse_fixed<Quantity>(argv[7]);
    const auto notional_min = parse_fixed<Amount>(argv[8]);
    const auto round_lot = parse_fixed<Quantity>(argv[9]);
    if (!calendar || !tick || !lot || !minimum || !notional_min || !round_lot) {
        return fail("invalid date, market or reference data");
    }
    const Instrument inst{InstrumentId{0},
                          {argv[4], Venue::Alpaca, AssetClass::Equity, argv[4], "USD", *tick, *lot,
                           *minimum, *notional_min, SessionType::ExchangeSessions}};
    const auto* key = std::getenv("APCA_API_KEY_ID");
    const auto* secret = std::getenv("APCA_API_SECRET_KEY");
    if (!valid_header(key) || !valid_header(secret)) {
        return fail("paper API credentials are missing or malformed");
    }
    const net::HttpHeaders headers{{"APCA-API-KEY-ID", key}, {"APCA-API-SECRET-KEY", secret}};
    const auto response =
        net::https_get("paper-api.alpaca.markets", "443", *calendar, 10s, headers);
    if (!response || response->status != 200) {
        return fail("calendar request failed");
    }
    const auto session = alpaca::parse_calendar(response->body, argv[2], argv[3]);
    if (!session) {
        return fail(alpaca::to_string(session.error()));
    }
    auto feed =
        alpaca::Feed::create(inst, *session, mode, *round_lot, halts.is_open() ? &halts : nullptr);
    if (!feed) {
        return fail(alpaca::to_string(feed.error()));
    }
    const RealtimeClock clock;
    const auto now = clock.now();
    if (mode == alpaca::Mode::Stream &&
        (now >= session->close || std::chrono::floor<std::chrono::days>(now) !=
                                      std::chrono::floor<std::chrono::days>(session->open))) {
        return fail("stream requires today's session before close");
    }
    if (mode != alpaca::Mode::Stream && now < session->close) {
        return fail("historical collection requires a completed session");
    }
    const std::filesystem::path output = argv[10];
    const auto temporary = output.string() + ".partial";
    std::error_code ec;
    if (std::filesystem::exists(output, ec) || ec) {
        return fail("output is not a new file");
    }
    auto writer = EventLogWriter::create(
        temporary, {kEventLogVersion, session->open, "alpaca-iex-" + std::string{operation}});
    if (!writer || !writer->write_instrument(session->open, inst)) {
        return fail("cannot start recording");
    }
    std::signal(SIGINT, interrupt);
    std::signal(SIGTERM, interrupt);
    const bool ok = mode == alpaca::Mode::Stream
                        ? stream(*feed, headers, *writer, clock, session->close)
                        : history(*feed, headers, *writer);
    if (!writer->close() || !ok) {
        return fail("incomplete recording, no output published");
    }
    // Link atomically without clobbering a concurrent writer.
    std::filesystem::create_hard_link(temporary, output, ec);
    if (ec) {
        return fail("could not publish completed recording");
    }
    std::filesystem::remove(temporary, ec);
    return 0;
}
