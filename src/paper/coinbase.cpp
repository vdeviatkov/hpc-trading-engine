#include "hte/paper/coinbase.hpp"

#include "hte/backtest/recording.hpp"

#include "../backtest/execution.hpp"

namespace hte::paper {
using namespace std::chrono_literals;
namespace {
constexpr InstrumentId instrument{0};
}

std::string_view to_string(Stop reason) noexcept {
    switch (reason) {
        case Stop::Running:
            return "running";
        case Stop::Operator:
            return "stopped";
        case Stop::Disconnect:
            return "disconnect";
        case Stop::Market:
            return "invalid-market";
        case Stop::Stale:
            return "stale";
        case Stop::Clock:
            return "clock-or-day-change";
        case Stop::Loss:
            return "daily-loss";
        case Stop::Execution:
            return "execution-fault";
        case Stop::Configuration:
            return "configuration";
    }
    return "unknown";
}

Coinbase::Coinbase(const coinbase::Product& product, const Clock& clock, Quantity clip, Amount loss,
                   const std::filesystem::path& journal)
    : clock_{clock},
      start_{clock.now()},
      previous_{start_},
      policy_{strategy::Family::Imbalance, strategy::Setting::First, product.spec.tick_size, clip} {
    const auto& spec = product.spec;
    if (spec.venue != Venue::Coinbase || spec.asset_class != AssetClass::CryptoSpot ||
        spec.session != SessionType::Continuous || product.trading_disabled ||
        product.is_disabled || product.cancel_only || product.post_only || product.auction_mode ||
        !loss.is_positive() || registry_.add(spec) != instrument) {
        stop(Stop::Configuration);
        return;
    }
    auto cfg = backtest::exercise_config(*registry_.find(instrument), backtest::Feed::Book, clip);
    if (!cfg || loss > cfg->limits.max_daily_loss) {
        stop(Stop::Configuration);
        return;
    }
    feed_.emplace(registry_, [this](const MarketEvent& event) { apply(event); });
    config_ = *cfg;
    config_->limits.max_daily_loss = loss;
    config_->report_latency = 0ns;
    monitor_.cash = cfg->initial_cash;
    manager_.emplace(registry_, clock_, config_->limits,
                     std::map<std::string, Amount>{{spec.quote_asset, cfg->initial_cash}}, journal);
    if (manager_->fault()) {
        stop(Stop::Execution);
        return;
    }
    manager_->set_account_trusted(true);
}

void Coinbase::stop(Stop reason) {
    if (monitor_.state != Stop::Running || reason == Stop::Running)
        return;
    monitor_.state = reason;
    book_.invalidate();
    if (manager_) {
        manager_->invalidate(instrument);
        manager_->kill();
        if (manager_->fault())
            monitor_.state = Stop::Execution;
    }
}

void Coinbase::tick() {
    if (monitor_.state != Stop::Running)
        return;
    const auto now = clock_.now();
    using namespace std::chrono;
    if (now < previous_ || floor<days>(now) != floor<days>(start_))
        return stop(Stop::Clock);
    previous_ = now;
    if (book_.is_valid() ? now - book_.last_receive_time() > config_->limits.max_quote_age
                         : now - start_ > 15s)
        stop(Stop::Stale);
}

void Coinbase::apply(const MarketEvent& event) {
    if (monitor_.state != Stop::Running)
        return;
    if (const auto* reset = std::get_if<BookResetEvent>(&event)) {
        if (book_.state() != BookState::AwaitingSnapshot || !book_.apply(*reset))
            stop(Stop::Market);
    } else if (const auto* level = std::get_if<BookLevelUpdate>(&event)) {
        if (!is_valid_price(registry_.find(instrument)->spec, level->price) || !book_.apply(*level))
            return stop(Stop::Market);
        if (level->quantity.is_zero())
            consumed_.erase({level->side, level->price});
    } else if (const auto* end = std::get_if<BookSnapshotEndEvent>(&event)) {
        if (!book_.apply(*end))
            stop(Stop::Market);
    } else
        return stop(Stop::Market);
    changed_ = true;
}

bool Coinbase::mark(Price bid) {
    const auto& portfolio = manager_->portfolio();
    monitor_.position = portfolio.position(instrument).quantity;
    monitor_.cash = portfolio.cash(registry_.find(instrument)->spec.quote_asset);
    const auto value = notional(bid, monitor_.position, RoundingMode::Down);
    if (!value)
        return false;
    const auto pnl = narrow_to_int64(static_cast<int128_t>(monitor_.cash.raw()) + value->raw() -
                                     config_->initial_cash.raw());
    if (!pnl)
        return false;
    monitor_.pnl = Amount::from_raw(*pnl);
    if (*pnl <= -config_->limits.max_daily_loss.raw())
        stop(Stop::Loss);
    return true;
}

bool Coinbase::execute(const oms::OrderIntent& intent, const QuoteEvent& quote,
                       oms::Delivery delivery) {
    const auto id = manager_->submit(intent);
    if (!id) {
        ++monitor_.rejected;
        if (id.error() == oms::OrderError::DailyLoss)
            stop(Stop::Loss);
        return id.error() == oms::OrderError::RateLimit ||
               id.error() == oms::OrderError::PriceBand ||
               id.error() == oms::OrderError::BelowMinimum ||
               id.error() == oms::OrderError::DailyLoss;
    }
    ++monitor_.submitted;
    auto& venue = manager_->simulator();
    if (!venue.process_next() || manager_->fault())
        return false;
    const auto touch = intent.side == Side::Buy ? quote.ask_price : quote.bid_price;
    auto& used = consumed_[{opposite(intent.side), touch}];
    const auto outcome = backtest::detail::decide(*id, intent, quote, used,
                                                  registry_.find(instrument)->spec, *config_);
    if (!outcome)
        return false;
    if (outcome->quantity.is_positive()) {
        if (!venue.fill(*id, outcome->price, outcome->quantity, outcome->fee, delivery,
                        oms::Liquidity::Taker))
            return false;
        used += outcome->quantity;
        ++monitor_.fills;
    }
    if (outcome->quantity < intent.quantity && !venue.expire(*id))
        return false;
    if (manager_->has_report_gap()) {
        if (!manager_->reconcile(*id) || !venue.process_next())
            return false;
        ++monitor_.reconciled;
    }
    return !manager_->fault() && !manager_->has_report_gap() &&
           is_terminal(manager_->find(*id)->state());
}

void Coinbase::message(std::string_view frame, Timestamp receive, oms::Delivery delivery) {
    tick();
    if (monitor_.state != Stop::Running)
        return;
    if (receive < start_ || receive > previous_ ||
        (book_.is_valid() && receive < book_.last_receive_time()))
        return stop(Stop::Clock);
    changed_ = false;
    const auto result = feed_->on_message(frame, receive);
    const auto& stats = feed_->stats();
    if (result == coinbase::FeedStatus::SequenceGap ||
        result == coinbase::FeedStatus::ProtocolError || stats.unknown_products ||
        stats.updates_before_snapshot || stats.unsequenced_l2)
        return stop(Stop::Market);
    // Only act once the entire message has parsed and the book is consistent.
    if (!changed_ || monitor_.state != Stop::Running)
        return;
    const auto bid = book_.best_bid();
    const auto ask = book_.best_ask();
    if (!feed_->is_synchronized(instrument) || !book_.is_tradable() || !bid || !ask)
        return stop(Stop::Market);
    const auto age =
        checked_sub(to_unix_nanos(previous_), to_unix_nanos(stats.last_l2_message_time));
    if (!age || *age < 0 || *age > config_->limits.max_quote_age.count() ||
        previous_ - receive > config_->limits.max_quote_age)
        return stop(Stop::Stale);
    const QuoteEvent quote{{instrument, stats.last_l2_message_time, receive},
                           bid->price,
                           bid->quantity,
                           ask->price,
                           ask->quantity};
    manager_->update_market(quote, TradingStatus::Trading);
    ++monitor_.observations;
    if (!mark(bid->price))
        return stop(Stop::Execution);
    if (monitor_.state != Stop::Running)
        return;
    const auto intent =
        policy_({previous_, quote, manager_->portfolio().position(instrument), monitor_.cash});
    if (policy_.overflow() || (intent && (!execute(*intent, quote, delivery) || !mark(bid->price))))
        stop(Stop::Execution);
}

}  // namespace hte::paper
