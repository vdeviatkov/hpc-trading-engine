#include <format>

#include "hte/backtest/backtest.hpp"
#include "hte/core/decimal.hpp"

namespace hte::backtest {

std::string_view to_string(Error error) noexcept {
    switch (error) {
        case Error::InvalidConfig:
            return "invalid configuration or unsupported instrument";
        case Error::InvalidTime:
            return "inconsistent receive time, incomplete bar or UTC day rollover";
        case Error::IncompleteInput:
            return "incomplete replay input";
        case Error::InvalidMarket:
            return "malformed market data";
        case Error::NoMarket:
            return "no actionable observations for the selected feed";
        case Error::Journal:
            return "cannot create or sync execution journal";
        case Error::Execution:
            return "simulation or accounting failure";
        case Error::Overflow:
            return "arithmetic overflow";
    }
    return "unknown error";
}

std::string Report::format() const {
    const auto ratio = [](std::optional<double> value) {
        return value ? std::format("{:.9f}", *value) : std::string{"n/a"};
    };
    return std::format(
        "observations={} submitted={} rejected={} fills={} expirations={}\n"
        "last_mark={} bid={} position={} cash={}\n"
        "realized={} unrealized={} fees={} net_pnl={} buy_hold_pnl={}\n"
        "turnover={} exposure={} peak_exposure={} max_drawdown={}\n"
        "sharpe={} sortino={}\n",
        observations, submitted, rejected, fills, expirations, format_rfc3339(last_mark),
        to_string(bid), to_string(position), to_string(cash), to_string(realized),
        to_string(unrealized), to_string(fees), to_string(net_pnl),
        buy_hold_pnl ? to_string(*buy_hold_pnl) : "n/a", to_string(turnover), to_string(exposure),
        to_string(peak_exposure), to_string(max_drawdown), ratio(sharpe), ratio(sortino));
}
}  // namespace hte::backtest
