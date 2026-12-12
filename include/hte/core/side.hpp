#pragma once

#include <cstdint>
#include <string_view>

namespace hte {

enum class Side : std::uint8_t {
    Buy,
    Sell,
};

[[nodiscard]] constexpr Side opposite(Side side) noexcept {
    return side == Side::Buy ? Side::Sell : Side::Buy;
}

[[nodiscard]] constexpr std::string_view to_string(Side side) noexcept {
    return side == Side::Buy ? "buy" : "sell";
}

}  // namespace hte
