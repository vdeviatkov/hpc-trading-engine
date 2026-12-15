#pragma once

#include <span>

#include "hte/backtest/backtest.hpp"

namespace hte::backtest {

/// An offline GTC limit intent. Available only after the given receive timestamp.
struct ScheduledOrder {
    Timestamp available;
    Side side;
    Price limit;
    Quantity quantity;
};

struct RecordingResult {
    Report report;
    std::string currency;
    std::size_t unused_orders{};
};

/// Shared offline risk, latency, liquidity and fee model for one clip.
[[nodiscard]] std::expected<Config, Error> exercise_config(const Instrument& inst, Feed feed,
                                                           Quantity clip);

/// Single-threaded CLI/Python execution exercise with the same risk and cost
/// assumptions. A missing schedule selects the alternating CLI exercise.
/// An explicitly empty schedule only observes the market.
[[nodiscard]] std::expected<RecordingResult, Error> run_recording(
    const std::filesystem::path& path, std::string_view symbol, Feed feed, Quantity clip,
    const std::filesystem::path& journal,
    std::optional<std::span<const ScheduledOrder>> orders = std::nullopt);
}  // namespace hte::backtest
