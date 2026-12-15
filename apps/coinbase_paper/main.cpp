#include <array>
#include <charconv>
#include <csignal>
#include <cstdio>

#include "hte/adapters/coinbase/coinbase_protocol.hpp"
#include "hte/core/decimal.hpp"
#include "hte/net/websocket_client.hpp"
#include "hte/paper/coinbase.hpp"

namespace {
using namespace hte;
volatile std::sig_atomic_t interrupted = 0;
void interrupt(int) {
    interrupted = 1;
}

void report(const paper::Monitor& m) {
    std::printf(
        "mode=local state=%s observations=%llu submitted=%llu rejected=%llu fills=%llu "
        "reconciled=%llu cash=%s position=%s pnl=%s\n",
        to_string(m.state).data(), static_cast<unsigned long long>(m.observations),
        static_cast<unsigned long long>(m.submitted), static_cast<unsigned long long>(m.rejected),
        static_cast<unsigned long long>(m.fills), static_cast<unsigned long long>(m.reconciled),
        to_string(m.cash).c_str(), to_string(m.position).c_str(), to_string(m.pnl).c_str());
    std::fflush(stdout);
}
}  // namespace

int main(int argc, char** argv) {
    using namespace hte;
    if (argc != 7 || std::string_view{argv[1]} != "--local") {
        std::fputs("Usage: hte_coinbase_paper --local PRODUCT CLIP MAX_LOSS SECONDS NEW_JOURNAL\n",
                   stderr);
        return 2;
    }
    const std::array<std::string, 1> products{argv[2]};
    const auto clip = parse_fixed<Quantity>(argv[3]);
    const auto loss = parse_fixed<Amount>(argv[4]);
    const std::string_view duration = argv[5];
    int seconds{};
    const auto [end, error] = std::from_chars(duration.begin(), duration.end(), seconds);
    if (!coinbase::is_valid_product_id(products.front()) || !clip || !clip->is_positive() ||
        !loss || !loss->is_positive() || *loss > *Amount::from_units(500) || error != std::errc{} ||
        end != duration.end() || seconds < 1 || seconds > 86400)
        return 2;
    std::signal(SIGINT, interrupt);
    std::signal(SIGTERM, interrupt);
    const auto response =
        net::https_get(std::string{coinbase::kRestHost}, std::string{coinbase::kRestPort},
                       std::string{coinbase::kPublicProductPath} + products.front());
    if (!response || response->status != 200)
        return 1;
    const auto product = coinbase::parse_product(response->body);
    if (!product || product->spec.symbol != products.front() || interrupted)
        return 1;
    const RealtimeClock clock;
    paper::Coinbase session{*product, clock, *clip, *loss, argv[6]};
    const auto& state = session.monitor();
    report(state);
    if (state.state != paper::Stop::Running)
        return 1;
    const auto deadline = clock.now() + std::chrono::seconds{seconds};
    net::WebSocketConfig config;
    config.host = coinbase::kWebSocketHost;
    config.target = coinbase::kWebSocketTarget;
    config.subscribe_messages = {
        coinbase::make_subscribe_message(coinbase::kChannelHeartbeats, {}),
        coinbase::make_subscribe_message(coinbase::kChannelLevel2, products)};
    std::optional<net::WebSocketClient> client;
    net::WebSocketCallbacks callbacks;
    const auto check = [&] {
        if (interrupted || clock.now() >= deadline)
            session.stop();
        if (state.state != paper::Stop::Running)
            client->stop();
        return state.state == paper::Stop::Running;
    };
    callbacks.on_message = [&](std::string_view frame, Timestamp receive) {
        if (check())
            session.message(frame, receive);
        check();
    };
    callbacks.on_tick = [&](Timestamp) {
        session.tick();
        check();
        report(state);
    };
    callbacks.on_disconnected = [&](std::string_view) {
        session.stop(paper::Stop::Disconnect);
        client->stop();
    };
    client.emplace(std::move(config), std::move(callbacks), clock);
    client->run();
    report(state);
    return state.state == paper::Stop::Operator && state.observations > 0 ? 0 : 1;
}
