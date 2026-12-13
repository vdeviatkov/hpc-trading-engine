#include "hte/oms/risk.hpp"

#include <algorithm>

#include "hte/core/checked.hpp"

namespace hte::oms {

std::string_view to_string(RiskReject reason) noexcept {
    switch (reason) {
        case RiskReject::KillSwitch:
            return "kill switch engaged";
        case RiskReject::UnknownInstrument:
            return "unknown instrument";
        case RiskReject::InvalidOrder:
            return "invalid price or quantity for instrument";
        case RiskReject::MaxOrderQuantity:
            return "max order quantity";
        case RiskReject::MaxOrderNotional:
            return "max order notional";
        case RiskReject::NoReferencePrice:
            return "no reference price";
        case RiskReject::StaleMarketData:
            return "stale market data";
        case RiskReject::PriceDeviation:
            return "price deviates from reference";
        case RiskReject::InstrumentExposure:
            return "max instrument exposure";
        case RiskReject::TotalExposure:
            return "max total exposure";
        case RiskReject::InsufficientCash:
            return "insufficient cash";
        case RiskReject::InsufficientPosition:
            return "insufficient position";
        case RiskReject::RateLimit:
            return "order rate limit";
        case RiskReject::DuplicateOrder:
            return "duplicate order";
        case RiskReject::DailyLossLimit:
            return "daily loss limit";
    }
    return "unknown";
}

void ReferencePrices::update(InstrumentId instrument, Price price, Timestamp time) {
    if (instrument.value() >= entries_.size()) {
        entries_.resize(static_cast<std::size_t>(instrument.value()) + 1);
    }
    entries_[instrument.value()] = Entry{.price = price, .time = time};
}

std::optional<ReferencePrices::Entry> ReferencePrices::get(InstrumentId instrument) const noexcept {
    if (instrument.value() >= entries_.size()) {
        return std::nullopt;
    }
    return entries_[instrument.value()];
}

RiskEngine::RiskEngine(RiskLimits limits, const InstrumentRegistry& registry,
                       const ReferencePrices& prices)
    : limits_{limits}, registry_{registry}, prices_{prices} {}

namespace {

/// price x (1 +/- bps/10000), rounded against the order (pessimistic).
std::expected<Price, RiskReject> adjust_bps(Price price, std::int64_t bps, RoundingMode mode) {
    const int128_t scaled = static_cast<int128_t>(price.raw()) * (10'000 + bps);
    const auto value = checked_div(scaled, int128_t{10'000}, mode).and_then(narrow_to_int64);
    if (!value) {
        return std::unexpected(RiskReject::MaxOrderNotional);
    }
    return Price::from_raw(*value);
}

Quantity get_or_zero(const std::map<std::uint32_t, Quantity>& m, std::uint32_t key) {
    const auto it = m.find(key);
    return it == m.end() ? Quantity::zero() : it->second;
}

}  // namespace

std::expected<Amount, RiskReject> RiskEngine::total_pnl(const Portfolio& portfolio) const {
    Amount total = Amount::zero();
    for (const Instrument& instrument : registry_.instruments()) {
        const Position& pos = portfolio.position(instrument.id);
        Amount pnl = pos.realized_pnl - pos.fees;
        if (!pos.quantity.is_zero()) {
            const auto ref = prices_.get(instrument.id);
            if (!ref) {
                return std::unexpected(RiskReject::NoReferencePrice);  // cannot value: fail closed
            }
            const auto unrealized = portfolio.unrealized_pnl(instrument.id, ref->price);
            if (!unrealized) {
                return std::unexpected(RiskReject::DailyLossLimit);
            }
            pnl += *unrealized;
        }
        total += pnl;
    }
    return total;
}

void RiskEngine::start_trading_day(const Portfolio& portfolio) {
    if (const auto pnl = total_pnl(portfolio)) {
        pnl_baseline_ = *pnl;
    }
}

std::expected<Amount, RiskReject> RiskEngine::daily_pnl(const Portfolio& portfolio) const {
    return total_pnl(portfolio).transform([this](Amount pnl) { return pnl - pnl_baseline_; });
}

std::expected<void, RiskReject> RiskEngine::check(const OrderIntent& intent,
                                                  const Portfolio& portfolio,
                                                  const OpenExposure& open, Timestamp now) {
    if (kill_switch_engaged()) {
        return std::unexpected(RiskReject::KillSwitch);
    }
    const Instrument* instrument = registry_.find(intent.instrument);
    if (instrument == nullptr) {
        return std::unexpected(RiskReject::UnknownInstrument);
    }
    const bool is_market = intent.type == OrderType::Market;
    if (!is_valid_order_quantity(instrument->spec, intent.quantity) ||
        (!is_market && !is_valid_price(instrument->spec, intent.price))) {
        return std::unexpected(RiskReject::InvalidOrder);
    }
    if (intent.quantity > limits_.max_order_quantity) {
        return std::unexpected(RiskReject::MaxOrderQuantity);
    }

    // Reference price: required and fresh.
    const auto ref = prices_.get(intent.instrument);
    if (!ref) {
        return std::unexpected(RiskReject::NoReferencePrice);
    }
    if (now - ref->time > limits_.max_market_data_age) {
        return std::unexpected(RiskReject::StaleMarketData);
    }

    // Price band (fat-finger protection) and the pessimistic valuation price.
    const auto bps = static_cast<std::int64_t>(limits_.max_price_deviation_bps);
    const bool buy = intent.side == Side::Buy;
    const auto upper = adjust_bps(ref->price, bps, RoundingMode::Up);
    const auto lower = adjust_bps(ref->price, -bps, RoundingMode::Down);
    if (!upper || !lower) {
        return std::unexpected(upper ? lower.error() : upper.error());
    }
    Price valuation = intent.price;
    if (is_market) {
        valuation = buy ? *upper : *lower;
    } else if (intent.price > *upper || intent.price < *lower) {
        return std::unexpected(RiskReject::PriceDeviation);
    }
    const auto order_notional = notional(valuation, intent.quantity, RoundingMode::Up);
    if (!order_notional) {
        return std::unexpected(RiskReject::MaxOrderNotional);
    }
    if (*order_notional > limits_.max_order_notional) {
        return std::unexpected(RiskReject::MaxOrderNotional);
    }

    // Exposure: worst case of all working orders on one side filling.
    const std::uint32_t key = intent.instrument.value();
    const Quantity position = portfolio.position(intent.instrument).quantity;
    Quantity open_buy = get_or_zero(open.buy_quantity, key);
    Quantity open_sell = get_or_zero(open.sell_quantity, key);
    (buy ? open_buy : open_sell) += intent.quantity;
    const Quantity long_case = position + open_buy;
    const Quantity short_case = position - open_sell;
    const Quantity worst = std::max(long_case.is_negative() ? -long_case : long_case,
                                    short_case.is_negative() ? -short_case : short_case);
    const auto exposure = notional(ref->price, worst, RoundingMode::Up);
    if (!exposure || *exposure > limits_.max_instrument_exposure) {
        return std::unexpected(RiskReject::InstrumentExposure);
    }
    const std::string& quote = instrument->spec.quote_asset;
    Amount total = *exposure;
    for (const Instrument& other : registry_.instruments()) {
        if (other.id == intent.instrument || other.spec.quote_asset != quote) {
            continue;
        }
        const Quantity p = portfolio.position(other.id).quantity;
        const Quantity ob = get_or_zero(open.buy_quantity, other.id.value());
        const Quantity os = get_or_zero(open.sell_quantity, other.id.value());
        const Quantity l = p + ob;
        const Quantity s = p - os;
        const Quantity w = std::max(l.is_negative() ? -l : l, s.is_negative() ? -s : s);
        if (w.is_zero()) {
            continue;
        }
        const auto other_ref = prices_.get(other.id);
        if (!other_ref) {
            return std::unexpected(RiskReject::NoReferencePrice);
        }
        const auto e = notional(other_ref->price, w, RoundingMode::Up);
        const auto sum = e ? total.checked_add(*e) : std::unexpected(ArithmeticError::Overflow);
        if (!sum) {
            return std::unexpected(RiskReject::TotalExposure);
        }
        total = *sum;
    }
    if (total > limits_.max_total_exposure) {
        return std::unexpected(RiskReject::TotalExposure);
    }

    // Spot: cash for buys (including other working buys), holdings for sells.
    if (buy) {
        const auto reserved = open.buy_notional.find(quote);
        const Amount committed =
            *order_notional +
            (reserved == open.buy_notional.end() ? Amount::zero() : reserved->second);
        if (committed > portfolio.cash(quote)) {
            return std::unexpected(RiskReject::InsufficientCash);
        }
    } else if (position - open_sell < Quantity::zero()) {
        return std::unexpected(RiskReject::InsufficientPosition);
    }

    // Rate limit over the last second.
    while (!recent_sends_.empty() && now - recent_sends_.front() >= std::chrono::seconds{1}) {
        recent_sends_.pop_front();
    }
    if (recent_sends_.size() >= limits_.max_orders_per_second) {
        return std::unexpected(RiskReject::RateLimit);
    }
    // Duplicate detection: identical order within the window.
    while (!recent_orders_.empty() &&
           now - recent_orders_.front().time > limits_.duplicate_window) {
        recent_orders_.pop_front();
    }
    const bool duplicate = std::ranges::any_of(recent_orders_, [&](const Sent& s) {
        return s.intent.instrument == intent.instrument && s.intent.side == intent.side &&
               s.intent.type == intent.type && s.intent.price == intent.price &&
               s.intent.quantity == intent.quantity;
    });
    if (duplicate) {
        return std::unexpected(RiskReject::DuplicateOrder);
    }

    // Daily loss: breaching it engages the kill switch (fail closed).
    const auto pnl = daily_pnl(portfolio);
    if (!pnl) {
        return std::unexpected(pnl.error());
    }
    if (*pnl < -limits_.max_daily_loss) {
        engage_kill_switch("daily loss limit breached");
        return std::unexpected(RiskReject::DailyLossLimit);
    }
    return {};
}

void RiskEngine::on_order_sent(const OrderIntent& intent, Timestamp now) {
    recent_sends_.push_back(now);
    recent_orders_.push_back(Sent{.intent = intent, .time = now});
}

void RiskEngine::engage_kill_switch(std::string reason) {
    if (!kill_reason_) {
        kill_reason_ = std::move(reason);
    }
}

void RiskEngine::release_kill_switch() {
    kill_reason_.reset();
}

}  // namespace hte::oms
