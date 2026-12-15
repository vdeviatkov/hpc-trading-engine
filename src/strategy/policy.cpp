#include "hte/strategy/policy.hpp"

#include <algorithm>
#include <cmath>

namespace hte::strategy {
namespace {
using namespace std::chrono_literals;

// Indicator inputs only. Every limit below is derived from exact ticks.
double midpoint(const QuoteEvent& quote) {
    return (quote.bid_price.to_double() + quote.ask_price.to_double()) / 2.0;
}
}  // namespace

std::string_view to_string(Family family) noexcept {
    switch (family) {
        case Family::Crossover:
            return "crossover";
        case Family::Momentum:
            return "momentum";
        case Family::MeanReversion:
            return "mean_reversion";
        case Family::Pairs:
            return "pairs";
        case Family::Breakout:
            return "breakout";
        case Family::Imbalance:
            return "imbalance";
        case Family::MarketMaking:
            return "market_making";
    }
    return "unknown";
}

int parameter(Family family, Setting setting) noexcept {
    const bool first = setting == Setting::First;
    if (family == Family::Imbalance) {
        return first ? 10 : 30;
    }
    if (family == Family::MarketMaking) {
        return first ? 1 : 2;
    }
    return first ? 8 : 24;
}

Policy::Policy(Family family, Setting setting, Price tick, Quantity clip)
    : family_{family}, parameter_{parameter(family, setting)}, tick_{tick}, clip_{clip} {}

std::optional<Policy::Signal> Policy::signal(const backtest::View& view) {
    if (family_ == Family::MarketMaking) {
        return Signal::Hold;
    }
    if (family_ == Family::Imbalance) {
        const int128_t bid = view.quote.bid_quantity.raw();
        const int128_t ask = view.quote.ask_quantity.raw();
        const auto threshold = (bid + ask) * parameter_;
        const auto difference = (bid - ask) * 100;
        if (difference > threshold) {
            return Signal::Enter;
        }
        return difference < -threshold ? Signal::Exit : Signal::Hold;
    }

    double current = midpoint(view.quote);
    if (family_ == Family::Pairs) {
        if (!view.reference) {
            history_.clear();
            return std::nullopt;
        }
        current = std::log(current / midpoint(*view.reference));
    }
    const auto n = static_cast<std::size_t>(parameter_);
    if (history_.size() < n) {
        history_.push_back(current);
        return std::nullopt;
    }
    // Center on the oldest sample to keep flat windows exactly flat.
    // Crossover uses the window ending now. Momentum and the bands
    // compare against the previous n observations, excluding the new one.
    const double oldest = history_.front();
    const double change = current - oldest;
    double sum = 0.0;
    for (const double sample : history_) {
        sum += sample - oldest;
    }
    const double mean = sum / static_cast<double>(n);
    double squares = 0.0;
    for (const double sample : history_) {
        const auto delta = sample - oldest - mean;
        squares += delta * delta;
    }
    history_.pop_front();
    history_.push_back(current);
    if (family_ == Family::Momentum) {
        if (change == 0) {
            return Signal::Hold;
        }
        return change > 0 ? Signal::Enter : Signal::Exit;
    }
    if (family_ == Family::Crossover) {
        const double slow = sum + change;
        double fast = 0.0;
        for (std::size_t i = n - n / 4; i < n; ++i) {
            fast += history_[i] - oldest;
        }
        if (fast * 4 == slow) {
            return Signal::Hold;
        }
        return fast * 4 > slow ? Signal::Enter : Signal::Exit;
    }
    const double sigma = std::sqrt(squares / static_cast<double>(n));
    const double distance = change - mean;
    if (family_ == Family::Breakout) {
        if (distance > 2 * sigma) {
            return Signal::Enter;
        }
        return distance <= 0 ? Signal::Exit : Signal::Hold;
    }
    if (distance < -sigma) {
        return Signal::Enter;
    }
    return distance >= 0 ? Signal::Exit : Signal::Hold;
}

std::optional<oms::OrderIntent> Policy::order(const backtest::View& view, Side side, Quantity size,
                                              Price base, int offset) {
    const auto price = tick_.checked_mul(offset).and_then(
        [&](Price adjustment) { return base.checked_add(adjustment); });
    if (!price) {
        overflow_ = true;
        return {};
    }
    if (!price->is_positive()) {
        return {};
    }
    last_intent_ = view.now;
    return oms::OrderIntent{view.quote.header.instrument, side,   OrderType::Limit,
                            TimeInForce::GoodTillCancel,  *price, size};
}

std::optional<oms::OrderIntent> Policy::make_market(const backtest::View& view) {
    // Start flat. One risk-checked taker attempt funds subsequent offers.
    // The simulation never infers passive fills from later trades.
    if (!seed_attempted_) {
        seed_attempted_ = true;
        return order(view, Side::Buy, clip_, view.quote.ask_price, 1);
    }
    const auto held = view.position.quantity;
    const bool offer = held.is_positive() && (offer_next_ || held > clip_);
    const int skew = held >= clip_ ? 1 : 0;
    // Shift both quotes down with inventory. The bid stays at/below the
    // current bid and the offer at/above the ask.
    const auto touch = offer ? view.quote.ask_price : view.quote.bid_price;
    const int ticks = offer ? parameter_ - skew : -parameter_ - skew;
    const auto intent = order(view, offer ? Side::Sell : Side::Buy,
                              offer ? std::min(held, clip_) : clip_, touch, ticks);
    if (intent) {
        ++(offer ? activity_.passive_asks : activity_.passive_bids);
        offer_next_ = !offer;
    }
    return intent;
}

std::optional<oms::OrderIntent> Policy::operator()(const backtest::View& view) {
    if (overflow_) {
        return {};
    }
    if (view.discontinuity || (previous_ && view.now - *previous_ > 2s)) {
        history_.clear();
    }
    previous_ = view.now;
    const auto decision = signal(view);
    if (view.warming_up) {
        ++activity_.warmup;
        return {};
    }
    if (!decision) {
        return {};
    }
    ++activity_.ready;
    if (last_intent_ && view.now - *last_intent_ < 500ms) {
        return {};
    }
    if (family_ == Family::MarketMaking) {
        return make_market(view);
    }
    const auto held = view.position.quantity;
    if (*decision == Signal::Enter && held.is_zero()) {
        return order(view, Side::Buy, clip_, view.quote.ask_price, 1);
    }
    if (*decision == Signal::Exit && held.is_positive()) {
        return order(view, Side::Sell, held, view.quote.bid_price, -1);
    }
    return {};
}
}  // namespace hte::strategy
