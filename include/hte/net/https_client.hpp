#pragma once

#include <chrono>
#include <expected>
#include <string>
#include <utility>
#include <vector>

namespace hte::net {

/// Never add request headers to diagnostic output.
using HttpHeaders = std::vector<std::pair<std::string, std::string>>;

struct HttpResponse {
    unsigned status = 0;
    std::string body;
};

/// Blocking HTTPS GET (TLS 1.2+, verified peer, SNI). For reference-data
/// requests at startup, not for latency-sensitive paths.
[[nodiscard]] std::expected<HttpResponse, std::string> https_get(
    const std::string& host, const std::string& port, const std::string& target,
    std::chrono::milliseconds timeout = std::chrono::seconds{10}, const HttpHeaders& headers = {});

}  // namespace hte::net
