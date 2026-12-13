#pragma once

#include <expected>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "hte/core/fixed_point.hpp"
#include "hte/core/side.hpp"
#include "hte/market/instrument_registry.hpp"

namespace hte::oms {

/// Position in one instrument under the average-cost method.
struct Position {
    Quantity quantity;    ///< Signed: > 0 long, < 0 short.
    Amount cost_basis;    ///< Signed cost of the open quantity (quote currency).
    Amount realized_pnl;  ///< Realized on closing trades, before fees.
    Amount fees;          ///< Total fees paid.
    Quantity bought;      ///< Gross quantity bought (turnover statistics).
    Quantity sold;
};

enum class PortfolioError : std::uint8_t {
    UnknownInstrument,
    InvalidFill,  ///< Non-positive quantity or price, or negative fee.
    InvalidMark,
    Overflow,
};

[[nodiscard]] std::string_view to_string(PortfolioError error) noexcept;

/// Cash per currency and positions per instrument, updated from fills.
///
/// Accounting rules:
/// - Positions use average cost. Increasing a position adds the trade
///   notional to the cost basis. Reducing it realizes
///   (trade price - average cost) x closed quantity (sign-adjusted for
///   shorts) and removes the closed share of the cost basis (half-even).
///   Crossing through zero closes the old position and opens a new one at
///   the trade price.
/// - Cash moves in the instrument's quote currency:
///   cash -= signed notional + fee. Notional is rounded so the account is
///   never credited more than it is owed: purchases round the debit up,
///   sales round the credit down.
/// - Spot base-asset holdings (e.g. BTC) are represented by the position;
///   there is no separate base-currency cash balance.
///
/// Thread-safety: none (owned by the engine thread).
class Portfolio {
public:
    explicit Portfolio(const InstrumentRegistry& registry);

    void set_cash(std::string_view currency, Amount amount);
    [[nodiscard]] Amount cash(std::string_view currency) const;
    [[nodiscard]] const std::map<std::string, Amount, std::less<>>& cash_balances() const noexcept {
        return cash_;
    }

    [[nodiscard]] const Position& position(InstrumentId instrument) const;

    [[nodiscard]] std::expected<void, PortfolioError> apply_fill(InstrumentId instrument, Side side,
                                                                 Price price, Quantity quantity,
                                                                 Amount fee);

    /// Mark-to-market P&L of the open position at `mark`.
    [[nodiscard]] std::expected<Amount, PortfolioError> unrealized_pnl(InstrumentId instrument,
                                                                       Price mark) const;

    [[nodiscard]] const InstrumentRegistry& registry() const noexcept { return registry_; }

private:
    const InstrumentRegistry& registry_;
    std::vector<Position> positions_;  // indexed by InstrumentId value
    std::map<std::string, Amount, std::less<>> cash_;
    Position empty_{};
};

}  // namespace hte::oms
