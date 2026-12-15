#pragma once

#include "hte/paper/alpaca.hpp"

namespace hte::net {
/// Single-thread, fixed TLS origin. No public send operation or URL override.
class AlpacaPaper final : public paper::Transport {
public:
    AlpacaPaper(std::string key, std::string secret)
        : headers_{{"APCA-API-KEY-ID", std::move(key)},
                   {"APCA-API-SECRET-KEY", std::move(secret)}} {}

private:
    HttpResponse send(Method method, const std::string& target, const std::string& body,
                      const std::function<bool()>& allow_write) override;
    HttpResponse exchange(Method method, const std::string& target, const std::string& body,
                          const std::function<bool()>& allow_write);
    const std::string origin_{"paper-api.alpaca.markets"};
    HttpHeaders headers_;
};
}  // namespace hte::net
