#include "hte/oms/portfolio.hpp"

#include "hte/core/checked.hpp"

namespace hte::oms {

std::string_view to_string(PortfolioError error) noexcept {
    switch (error) {
        case PortfolioError::UnknownInstrument:
            return "unknown instrument";
        case PortfolioError::InvalidFill:
            return "invalid fill";
        case PortfolioError::InvalidMark:
            return "invalid mark";
        case PortfolioError::Overflow:
            return "arithmetic overflow";
    }
    return "unknown";
}

Portfolio::Portfolio(const InstrumentRegistry& registry)
    : registry_{registry}, positions_(registry.size()) {}

void Portfolio::set_cash(std::string_view currency, Amount amount) {
    cash_.insert_or_assign(std::string{currency}, amount);
}

Amount Portfolio::cash(std::string_view currency) const {
    const auto it = cash_.find(currency);
    return it == cash_.end() ? Amount::zero() : it->second;
}

const Position& Portfolio::position(InstrumentId instrument) const {
    return instrument.value() < positions_.size() ? positions_[instrument.value()] : empty_;
}

std::expected<void, PortfolioError> Portfolio::apply_fill(InstrumentId instrument, Side side,
                                                          Price price, Quantity quantity,
                                                          Amount fee) {
    const Instrument* inst = registry_.find(instrument);
    if (inst == nullptr || instrument.value() >= positions_.size()) {
        return std::unexpected(PortfolioError::UnknownInstrument);
    }
    if ((side != Side::Buy && side != Side::Sell) || !quantity.is_positive() ||
        !price.is_positive() || fee.is_negative()) {
        return std::unexpected(PortfolioError::InvalidFill);
    }
    Position& pos = positions_[instrument.value()];
    const std::int64_t q = pos.quantity.raw();
    const std::int64_t t = side == Side::Buy ? quantity.raw() : -quantity.raw();

    // Cash: debit purchases rounded up, credit sales rounded down (both are
    // "round toward +infinity" of the signed notional).
    const auto cash_notional = notional(price, Quantity::from_raw(t), RoundingMode::Up);
    if (!cash_notional) {
        return std::unexpected(PortfolioError::Overflow);
    }
    const auto& quote = inst->spec.quote_asset;
    const auto cash_after = cash(quote).checked_sub(*cash_notional).and_then([&](Amount a) {
        return a.checked_sub(fee);
    });
    if (!cash_after) {
        return std::unexpected(PortfolioError::Overflow);
    }

    Position next = pos;
    auto& turnover = side == Side::Buy ? next.bought : next.sold;
    const auto total = turnover.checked_add(quantity);
    const auto fees = pos.fees.checked_add(fee);
    const auto net = checked_add(q, t);
    if (!total || !fees || !net) {
        return std::unexpected(PortfolioError::Overflow);
    }
    turnover = *total;
    next.fees = *fees;
    next.quantity = Quantity::from_raw(*net);

    // Allocate the actual rounded cash flow between closed and open units.
    // This preserves cash + basis == realized - fees, even for sub-nano
    // notionals and reversals. Gross turnover bounds |q| by INT64_MAX.
    if (q == 0 || (q > 0) == (t > 0)) {
        const auto basis = pos.cost_basis.checked_add(*cash_notional);
        if (!basis) {
            return std::unexpected(PortfolioError::Overflow);
        }
        next.cost_basis = *basis;
    } else {
        if (*net == 0) {
            next.cost_basis = Amount::zero();
        } else if ((*net > 0) == (q > 0)) {
            // Prorate the remaining basis, leaving rounding dust for the final close.
            const auto scaled = static_cast<int128_t>(pos.cost_basis.raw()) * *net;
            const auto basis = checked_div(scaled, static_cast<int128_t>(q), RoundingMode::HalfEven)
                                   .and_then(narrow_to_int64);
            if (!basis) {
                return std::unexpected(PortfolioError::Overflow);
            }
            next.cost_basis = Amount::from_raw(*basis);
        } else {
            const auto opened = notional(price, next.quantity, RoundingMode::Up);
            if (!opened) {
                return std::unexpected(PortfolioError::Overflow);
            }
            next.cost_basis = *opened;
        }
        const auto realized =
            narrow_to_int64(static_cast<int128_t>(pos.realized_pnl.raw()) + next.cost_basis.raw() -
                            pos.cost_basis.raw() - cash_notional->raw());
        if (!realized) {
            return std::unexpected(PortfolioError::Overflow);
        }
        next.realized_pnl = Amount::from_raw(*realized);
    }
    cash_.insert_or_assign(quote, *cash_after);
    pos = next;
    return {};
}

std::expected<Amount, PortfolioError> Portfolio::unrealized_pnl(InstrumentId instrument,
                                                                Price mark) const {
    if (instrument.value() >= positions_.size()) {
        return std::unexpected(PortfolioError::UnknownInstrument);
    }
    if (!mark.is_positive()) {
        return std::unexpected(PortfolioError::InvalidMark);
    }
    const Position& pos = position(instrument);
    const auto value = notional(mark, pos.quantity, RoundingMode::Down);
    if (!value) {
        return std::unexpected(PortfolioError::Overflow);
    }
    return value->checked_sub(pos.cost_basis).transform_error([](ArithmeticError) {
        return PortfolioError::Overflow;
    });
}

}  // namespace hte::oms
