#include "hte/net/websocket_client.hpp"

#include <algorithm>
#include <optional>

#include "hte/core/random.hpp"

#include "tls.hpp"
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/redirect_error.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/ssl.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/beast/websocket/ssl.hpp>

namespace hte::net {

namespace beast = boost::beast;
namespace websocket = boost::beast::websocket;
namespace asio = boost::asio;
using tcp = asio::ip::tcp;
using asio::use_awaitable;

using WsStream = websocket::stream<beast::ssl_stream<beast::tcp_stream>>;

struct WebSocketClient::Impl {
    Impl(WebSocketConfig c, WebSocketCallbacks cb, const Clock& clk)
        : config{std::move(c)},
          callbacks{std::move(cb)},
          clock{clk},
          tls{detail::make_client_tls_context()},
          backoff_timer{io},
          tick_timer{io},
          rng{config.jitter_seed} {}

    WebSocketConfig config;
    WebSocketCallbacks callbacks;
    const Clock& clock;
    asio::io_context io;
    asio::ssl::context tls;
    asio::steady_timer backoff_timer;
    asio::steady_timer tick_timer;
    std::optional<WsStream> ws;
    Rng rng;
    WebSocketStats stats;
    bool stopping = false;
    bool is_connected = false;
    std::optional<std::string> reconnect_reason;

    void drop_connection() {
        if (ws) {
            beast::error_code ignored;
            beast::get_lowest_layer(*ws).socket().cancel(ignored);
        }
    }

    asio::awaitable<void> subscribe(WsStream& stream) {
        for (const std::string& message : config.subscribe_messages) {
            stream.text(true);
            co_await stream.async_write(asio::buffer(message), use_awaitable);
        }
    }

    /// Runs one connection to completion; returns the reason it ended.
    asio::awaitable<std::string> run_connection() {
        ++stats.connect_attempts;
        ws.emplace(io, tls);
        WsStream& stream = *ws;
        try {
            tcp::resolver resolver{io};
            beast::get_lowest_layer(stream).expires_after(config.handshake_timeout);
            const auto endpoints =
                co_await resolver.async_resolve(config.host, config.port, use_awaitable);
            co_await beast::get_lowest_layer(stream).async_connect(endpoints, use_awaitable);
            if (!detail::configure_client_stream(stream.next_layer(), config.host)) {
                co_return "failed to set TLS SNI host name";
            }
            co_await stream.next_layer().async_handshake(asio::ssl::stream_base::client,
                                                         use_awaitable);
            // The websocket stream manages timeouts from here on.
            beast::get_lowest_layer(stream).expires_never();
            websocket::stream_base::timeout timeouts{};
            timeouts.handshake_timeout = config.handshake_timeout;
            timeouts.idle_timeout = config.stale_timeout;
            timeouts.keep_alive_pings = false;  // stale = no venue data, not no pong
            stream.set_option(timeouts);
            stream.set_option(
                websocket::stream_base::decorator([this](websocket::request_type& req) {
                    for (const auto& [name, value] : config.handshake_headers) {
                        req.set(name, value);
                    }
                    req.set(beast::http::field::user_agent, "hpc-trading-engine/0.1");
                }));
            stream.read_message_max(config.max_message_bytes);
            co_await stream.async_handshake(config.host, config.target, use_awaitable);

            bool subscribed = !config.subscribe_when;
            if (subscribed) {
                co_await subscribe(stream);
            }
            ++stats.connections;
            is_connected = true;
            const auto connected_at = std::chrono::steady_clock::now();
            if (callbacks.on_connected) {
                callbacks.on_connected();
            }

            beast::flat_buffer buffer;
            while (!stopping && !reconnect_reason) {
                const std::size_t bytes = co_await stream.async_read(buffer, use_awaitable);
                const Timestamp received = clock.now();
                ++stats.messages;
                stats.bytes += bytes;
                const auto data = buffer.cdata();
                if (callbacks.on_message) {
                    callbacks.on_message(
                        std::string_view{static_cast<const char*>(data.data()), data.size()},
                        received);
                }
                buffer.consume(buffer.size());
                if (!stopping && !reconnect_reason && !subscribed && config.subscribe_when()) {
                    co_await subscribe(stream);
                    subscribed = true;
                }
                if (std::chrono::steady_clock::now() - connected_at > config.stable_after) {
                    current_backoff = config.initial_backoff;
                }
            }
        } catch (const boost::system::system_error& e) {
            is_connected = false;
            if (stopping) {
                co_return "stopped";
            }
            if (reconnect_reason) {
                co_return *reconnect_reason;
            }
            if (e.code() == beast::error::timeout) {
                co_return "stale feed: no message within stale timeout";
            }
            co_return e.code().message();
        }
        is_connected = false;
        // Graceful close (best effort) when stopping or reconnecting on request.
        try {
            co_await stream.async_close(websocket::close_code::normal, use_awaitable);
        } catch (const boost::system::system_error&) {
        }
        co_return stopping ? std::string{"stopped"}
                           : reconnect_reason.value_or(std::string{"closed"});
    }

    std::chrono::milliseconds current_backoff{0};

    asio::awaitable<void> session_loop() {
        current_backoff = config.initial_backoff;
        while (!stopping) {
            const std::string reason = co_await run_connection();
            ws.reset();
            reconnect_reason.reset();
            ++stats.disconnects;
            if (callbacks.on_disconnected) {
                callbacks.on_disconnected(reason);
            }
            if (stopping) {
                break;
            }
            // Jitter in [50%, 100%] of the current backoff.
            const auto max_ms = current_backoff.count();
            const auto delay = std::chrono::milliseconds{
                uniform_int<std::int64_t>(rng, std::max<std::int64_t>(1, max_ms / 2), max_ms)};
            backoff_timer.expires_after(delay);
            beast::error_code ec;
            co_await backoff_timer.async_wait(asio::redirect_error(use_awaitable, ec));
            current_backoff = std::min(current_backoff * 2, config.max_backoff);
        }
        tick_timer.cancel();
    }

    asio::awaitable<void> tick_loop() {
        while (!stopping) {
            tick_timer.expires_after(config.tick_interval);
            beast::error_code ec;
            co_await tick_timer.async_wait(asio::redirect_error(use_awaitable, ec));
            if (stopping) {
                break;
            }
            if (callbacks.on_tick) {
                callbacks.on_tick(clock.now());
            }
        }
    }
};

WebSocketClient::WebSocketClient(WebSocketConfig config, WebSocketCallbacks callbacks,
                                 const Clock& clock)
    : impl_{std::make_unique<Impl>(std::move(config), std::move(callbacks), clock)} {}

WebSocketClient::~WebSocketClient() = default;

void WebSocketClient::run() {
    asio::co_spawn(impl_->io, impl_->session_loop(), asio::detached);
    asio::co_spawn(impl_->io, impl_->tick_loop(), asio::detached);
    impl_->io.run();
}

void WebSocketClient::stop() {
    impl_->stopping = true;
    impl_->backoff_timer.cancel();
    impl_->tick_timer.cancel();
    impl_->drop_connection();
}

void WebSocketClient::request_reconnect(std::string reason) {
    if (!impl_->reconnect_reason) {
        impl_->reconnect_reason = std::move(reason);
    }
    impl_->drop_connection();
}

const WebSocketStats& WebSocketClient::stats() const noexcept {
    return impl_->stats;
}

bool WebSocketClient::connected() const noexcept {
    return impl_->is_connected;
}

}  // namespace hte::net
