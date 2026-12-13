#pragma once

#include <cstdint>
#include <deque>
#include <expected>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "hte/core/time.hpp"
#include "hte/market/instrument_registry.hpp"
#include "hte/oms/portfolio.hpp"
#include "hte/oms/types.hpp"

namespace hte::oms {

/// Latest reference price per instrument (e.g. book mid or last trade) and
/// the time it was observed. Fed by the engine thread from market data.
class ReferencePrices {
public:
    void update(InstrumentId instrument, Price price, Timestamp time);
    struct Entry {
        Price price;
        Timestamp time;
    };
    [[nodiscard]] std::optional<Entry> get(InstrumentId instrument) const noexcept;

private:
    std::vector<std::optional<Entry>> entries_;
};

/// Pre-trade limits. A zero/empty limit is *not* "unlimited": construct
/// limits explicitly; the defaults are conservative placeholders.
struct RiskLimits {
    Quantity max_order_quantity = Quantity::from_units(1).value();
    Amount max_order_notional = Amount::from_units(1'000).value();
    Amount max_instrument_exposure = Amount::from_units(5'000).value();
    Amount max_total_exposure = Amount::from_units(10'000).value();  ///< Per quote currency
    std::uint32_t max_price_deviation_bps = 200;                     ///< 2%
    Amount max_daily_loss = Amount::from_units(500).value();
    std::uint32_t max_orders_per_second = 10;
    Duration duplicate_window = std::chrono::milliseconds{500};
    Duration max_market_data_age = std::chrono::seconds{5};
};

enum class RiskReject : std::uint8_t {
    KillSwitch,
    UnknownInstrument,
    InvalidOrder,  ///< Price/quantity invalid for the instrument
    MaxOrderQuantity,
    MaxOrderNotional,
    NoReferencePrice,
    StaleMarketData,
    PriceDeviation,
    InstrumentExposure,
    TotalExposure,
    InsufficientCash,
    InsufficientPosition,  ///< Spot sells limited to the held quantity
    RateLimit,
    DuplicateOrder,
    DailyLossLimit,
};

[[nodiscard]] std::string_view to_string(RiskReject reason) noexcept;

/// Quantities and cash committed by working orders, per instrument and
/// quote currency. Computed by the OMS from its open orders.
struct OpenExposure {
    std::map<std::uint32_t, Quantity> buy_quantity;  ///< by InstrumentId value
    std::map<std::uint32_t, Quantity> sell_quantity;
    std::map<std::string, Amount, std::less<>>
        buy_notional;  ///< by quote currency (incl. fee allowance)
};

/// Pre-trade risk engine. Every order and replace sent by the OMS passes
/// check(); there is no other path to a gateway (see GatewayKey).
///
/// Fail-closed rules: unknown instruments, missing or stale reference
/// prices, and arithmetic overflow all reject. Market orders are valued at
/// the reference price moved against the order by the maximum allowed
/// deviation (a pessimistic fill estimate).
///
/// The kill switch blocks all new orders and replaces (cancels remain
/// allowed). It engages manually, or automatically when the daily loss
/// limit is breached; the OMS also engages it on integrity failures.
/// Thread-safety: none (engine thread).
class RiskEngine {
public:
    RiskEngine(RiskLimits limits, const InstrumentRegistry& registry,
               const ReferencePrices& prices);

    /// Checks a new order. `exclude` lets a replace be checked without
    /// counting the order being replaced in `open`.
    std::expected<void, RiskReject> check(const OrderIntent& intent, const Portfolio& portfolio,
                                          const OpenExposure& open, Timestamp now);

    /// Records an order actually sent (rate limit and duplicate detection).
    void on_order_sent(const OrderIntent& intent, Timestamp now);

    void engage_kill_switch(std::string reason);
    void release_kill_switch();
    [[nodiscard]] bool kill_switch_engaged() const noexcept { return kill_reason_.has_value(); }
    [[nodiscard]] const std::optional<std::string>& kill_switch_reason() const noexcept {
        return kill_reason_;
    }

    /// Starts a new trading day: current P&L becomes the loss baseline.
    void start_trading_day(const Portfolio& portfolio);
    /// Realized + unrealized - fees since start_trading_day(), per quote
    /// currency summed (instruments in other currencies are summed as-is).
    [[nodiscard]] std::expected<Amount, RiskReject> daily_pnl(const Portfolio& portfolio) const;

    [[nodiscard]] const RiskLimits& limits() const noexcept { return limits_; }

private:
    [[nodiscard]] std::expected<Amount, RiskReject> total_pnl(const Portfolio& portfolio) const;

    RiskLimits limits_;
    const InstrumentRegistry& registry_;
    const ReferencePrices& prices_;
    std::optional<std::string> kill_reason_;
    std::deque<Timestamp> recent_sends_;
    struct Sent {
        OrderIntent intent;
        Timestamp time;
    };
    std::deque<Sent> recent_orders_;
    Amount pnl_baseline_ = Amount::zero();
};

}  // namespace hte::oms
