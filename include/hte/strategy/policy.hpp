#pragma once

#include <deque>

#include "hte/backtest/backtest.hpp"

namespace hte::strategy {

enum class Family : std::uint8_t {
    Crossover,
    Momentum,
    MeanReversion,
    Pairs,
    Breakout,
    Imbalance,
    MarketMaking
};
enum class Setting : std::uint8_t { First, Second };

[[nodiscard]] std::string_view to_string(Family family) noexcept;
/// Lookback observations, imbalance percent or quote width in ticks.
[[nodiscard]] int parameter(Family family, Setting setting) noexcept;

struct Activity {
    std::uint64_t warmup{};
    std::uint64_t ready{};
    std::uint64_t passive_bids{};
    std::uint64_t passive_asks{};
};

/// One fresh instance per simulation, owned by its replay thread. The
/// callback only proposes intents. The OMS owns positions and admission.
class Policy {
public:
    Policy(Family family, Setting setting, Price tick, Quantity clip);
    [[nodiscard]] std::optional<oms::OrderIntent> operator()(const backtest::View& view);
    [[nodiscard]] Activity activity() const noexcept { return activity_; }
    [[nodiscard]] bool overflow() const noexcept { return overflow_; }

private:
    enum class Signal : std::uint8_t { Hold, Enter, Exit };
    std::optional<Signal> signal(const backtest::View& view);
    std::optional<oms::OrderIntent> make_market(const backtest::View& view);
    std::optional<oms::OrderIntent> order(const backtest::View& view, Side side, Quantity size,
                                          Price base, int offset);

    Family family_;
    int parameter_;
    Price tick_;
    Quantity clip_;
    std::deque<double> history_;
    std::optional<Timestamp> previous_;
    std::optional<Timestamp> last_intent_;
    Activity activity_;
    bool overflow_{};
    bool seed_attempted_{};
    bool offer_next_{true};
};
}  // namespace hte::strategy
