#pragma once

#include <chrono>
#include <expected>
#include <string>

namespace hte::net {

struct HttpResponse {
    unsigned status = 0;
    std::string body;
};

/// Blocking HTTPS GET (TLS 1.2+, verified peer, SNI). For reference-data
/// requests at startup, not for latency-sensitive paths.
[[nodiscard]] std::expected<HttpResponse, std::string> https_get(
    const std::string& host, const std::string& port, const std::string& target,
    std::chrono::milliseconds timeout = std::chrono::seconds{10});

}  // namespace hte::net
