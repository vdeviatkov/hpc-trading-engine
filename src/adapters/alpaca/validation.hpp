#pragma once
#include <algorithm>
#include <optional>
#include <vector>

#include "hte/core/time.hpp"

#include <simdjson.h>

namespace hte::alpaca::detail {
// On-demand field lookups alone can skip syntax errors in unused fields
// and select one of two conflicting keys. Validate the whole envelope first.
// No numeric value from this pass is used for normalization.
inline bool unique_keys(simdjson::dom::element value, unsigned depth = 0) {
    if (depth > 16) {
        return false;
    }
    if (value.is_object()) {
        std::vector<std::string_view> names;
        for (auto field : value.get_object()) {
            if (std::ranges::find(names, field.key) != names.end() ||
                !unique_keys(field.value, depth + 1)) {
                return false;
            }
            names.push_back(field.key);
        }
    } else if (value.is_array()) {
        for (auto item : value.get_array()) {
            if (!unique_keys(item, depth + 1)) {
                return false;
            }
        }
    }
    return true;
}

inline std::optional<Timestamp> timestamp(std::string_view value) {
    // Restrict the external input before conversion to signed epoch nanoseconds.
    if (value.size() < 20 || value.substr(0, 4) < "1970" || value.substr(0, 4) > "2199") {
        return {};
    }
    const auto parsed = parse_rfc3339(value);
    return parsed ? std::optional{*parsed} : std::nullopt;
}

inline bool valid_symbol(std::string_view symbol) {
    return !symbol.empty() && symbol.front() >= 'A' && symbol.front() <= 'Z' &&
           std::ranges::all_of(symbol, [](char c) {
               return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-';
           });
}

}  // namespace hte::alpaca::detail
