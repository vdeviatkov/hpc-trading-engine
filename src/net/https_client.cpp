#include "hte/net/https_client.hpp"

#include <optional>

#include "tls.hpp"
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/ssl.hpp>

namespace hte::net {

namespace beast = boost::beast;
namespace http = boost::beast::http;
namespace asio = boost::asio;
using tcp = asio::ip::tcp;
using asio::use_awaitable;

namespace {

// Asynchronous operations are used even though the API is blocking:
// beast::tcp_stream timeouts apply only to asynchronous operations, so a
// synchronous implementation could hang forever on a stalled peer.
asio::awaitable<HttpResponse> get(asio::ssl::context& tls, std::string host, std::string port,
                                  std::string target, std::chrono::milliseconds timeout,
                                  const HttpHeaders& headers) {
    auto executor = co_await asio::this_coro::executor;
    tcp::resolver resolver{executor};
    beast::ssl_stream<beast::tcp_stream> stream{executor, tls};
    if (!detail::configure_client_stream(stream, host)) {
        throw std::runtime_error("failed to set TLS SNI host name");
    }
    auto& tcp_layer = beast::get_lowest_layer(stream);
    tcp_layer.expires_after(timeout);  // one deadline for the whole exchange
    const auto endpoints = co_await resolver.async_resolve(host, port, use_awaitable);
    co_await tcp_layer.async_connect(endpoints, use_awaitable);
    co_await stream.async_handshake(asio::ssl::stream_base::client, use_awaitable);

    http::request<http::empty_body> request{http::verb::get, target, 11};
    request.set(http::field::host, host);
    request.set(http::field::user_agent, "hpc-trading-engine/0.1");
    request.set(http::field::accept, "application/json");
    for (const auto& [name, value] : headers) {
        request.set(name, value);
    }
    co_await http::async_write(stream, request, use_awaitable);

    beast::flat_buffer buffer;
    http::response<http::string_body> response;
    co_await http::async_read(stream, buffer, response, use_awaitable);

    // Best-effort TLS shutdown; many servers close without close_notify.
    tcp_layer.expires_after(std::chrono::seconds{1});
    try {
        co_await stream.async_shutdown(use_awaitable);
    } catch (const boost::system::system_error&) {
    }
    co_return HttpResponse{.status = response.result_int(), .body = std::move(response.body())};
}

}  // namespace

std::expected<HttpResponse, std::string> https_get(const std::string& host, const std::string& port,
                                                   const std::string& target,
                                                   std::chrono::milliseconds timeout,
                                                   const HttpHeaders& headers) {
    try {
        asio::io_context io;
        auto tls = detail::make_client_tls_context();
        std::optional<HttpResponse> result;
        std::exception_ptr failure;
        asio::co_spawn(io, get(tls, host, port, target, timeout, headers),
                       [&](std::exception_ptr error, HttpResponse response) {
                           failure = error;
                           if (!error) {
                               result = std::move(response);
                           }
                       });
        io.run();
        if (failure) {
            std::rethrow_exception(failure);
        }
        return std::move(*result);
    } catch (const std::exception& e) {
        return std::unexpected("GET https://" + host + target + " failed: " + e.what());
    }
}

}  // namespace hte::net
