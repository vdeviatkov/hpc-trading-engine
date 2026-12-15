#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "hte/core/clock.hpp"
#include "hte/core/time.hpp"
#include "hte/net/https_client.hpp"

namespace hte::net {

struct WebSocketConfig {
    std::string host;
    std::string port = "443";
    std::string target = "/";
    HttpHeaders handshake_headers{};
    /// When provided, defer subscription until this predicate returns
    /// true after a message callback (e.g. authentication confirmed).
    std::function<bool()> subscribe_when{};
    /// Text messages sent in order, once per connection.
    std::vector<std::string> subscribe_messages;
    /// No message received for this long => connection considered stale and
    /// dropped (then reconnected).
    std::chrono::milliseconds stale_timeout{std::chrono::seconds{5}};
    std::chrono::milliseconds handshake_timeout{std::chrono::seconds{10}};
    std::chrono::milliseconds initial_backoff{std::chrono::seconds{1}};
    std::chrono::milliseconds max_backoff{std::chrono::seconds{60}};
    /// A connection that stays up this long resets the backoff.
    std::chrono::milliseconds stable_after{std::chrono::seconds{30}};
    std::chrono::milliseconds tick_interval{std::chrono::seconds{1}};
    std::size_t max_message_bytes = 64U * 1024U * 1024U;
    std::uint64_t jitter_seed = 1;
};

struct WebSocketStats {
    std::uint64_t connect_attempts = 0;
    std::uint64_t connections = 0;  ///< Successful handshakes.
    std::uint64_t disconnects = 0;
    std::uint64_t messages = 0;
    std::uint64_t bytes = 0;
};

/// Callbacks run on the client's thread (the one calling run()).
struct WebSocketCallbacks {
    /// After the handshake and any immediate subscription writes.
    std::function<void()> on_connected;
    /// Each text/binary message; `receive_time` is taken right after the
    /// read completes. `message` is valid only during the call.
    std::function<void(std::string_view message, Timestamp receive_time)> on_message;
    /// After a connection ends (error, stale feed, requested reconnect).
    std::function<void(std::string_view reason)> on_disconnected;
    /// Every tick_interval, connected or not.
    std::function<void(Timestamp now)> on_tick;
};

/// TLS WebSocket client with automatic reconnection.
///
/// - TLS 1.2+, peer certificate verified against the system trust store,
///   SNI and hostname verification.
/// - Stale-feed detection: the connection is dropped if no message arrives
///   within stale_timeout (rely on venue heartbeats to keep it alive).
/// - Reconnect with exponential backoff (initial_backoff doubling up to
///   max_backoff) and random jitter in [50%, 100%] of the delay.
///
/// Single-threaded: run() drives everything; all callbacks run on that
/// thread. stop() and request_reconnect() must be called from callbacks
/// (i.e. on the same thread).
class WebSocketClient {
public:
    WebSocketClient(WebSocketConfig config, WebSocketCallbacks callbacks, const Clock& clock);
    ~WebSocketClient();
    WebSocketClient(const WebSocketClient&) = delete;
    WebSocketClient& operator=(const WebSocketClient&) = delete;

    /// Connects and processes messages until stop() is called.
    void run();
    /// Closes the connection and makes run() return.
    void stop();
    /// Drops the current connection; it is re-established after backoff.
    void request_reconnect(std::string reason);

    [[nodiscard]] const WebSocketStats& stats() const noexcept;
    [[nodiscard]] bool connected() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace hte::net
