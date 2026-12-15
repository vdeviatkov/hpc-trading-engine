#include "hte/net/alpaca_paper.hpp"

namespace hte::net {
HttpResponse AlpacaPaper::send(Method method, const std::string& target, const std::string& body,
                               const std::function<bool()>& allow_write) {
    if ((method == Method::Submit && (target != "/v2/orders" || body.empty() || !allow_write)) ||
        (method == Method::Cancel && !target.starts_with("/v2/orders/")))
        return {};
    return exchange(method, target, body, allow_write);
}
}  // namespace hte::net
