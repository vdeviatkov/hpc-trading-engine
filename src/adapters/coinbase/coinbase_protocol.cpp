#include "hte/adapters/coinbase/coinbase_protocol.hpp"

#include <algorithm>

namespace hte::coinbase {

bool is_valid_product_id(std::string_view product_id) noexcept {
    if (product_id.size() < 3 || product_id.size() > 32) {
        return false;
    }
    return std::ranges::all_of(product_id, [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-';
    });
}

std::string make_subscribe_message(std::string_view channel,
                                   std::span<const std::string> product_ids) {
    std::string message = R"({"type":"subscribe","channel":")";
    message += channel;
    message += '"';
    if (!product_ids.empty()) {
        message += R"(,"product_ids":[)";
        for (std::size_t i = 0; i < product_ids.size(); ++i) {
            if (i > 0) {
                message += ',';
            }
            message += '"';
            message += product_ids[i];
            message += '"';
        }
        message += ']';
    }
    message += '}';
    return message;
}

}  // namespace hte::coinbase
