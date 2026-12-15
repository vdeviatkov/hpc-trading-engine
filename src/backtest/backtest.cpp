#include "hte/backtest/backtest.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <utility>

#include "hte/orderbook/l2_book.hpp"

namespace hte::backtest {
namespace {
using Result = std::expected<void, Error>;
using namespace std::chrono_literals;

// Only these immutable execution terms cross the latency boundary.
struct Outcome {
    OrderId id;
    Price price;
    Quantity quantity;
    Amount gross;
    Amount fee;
};

// No future tape prints are attributed to a resting order. At most the
// visible touch, less prior consumption and competing volume, can execute.
std::expected<Outcome, Error> decide(OrderId id, const oms::OrderIntent& intent,
                                     const QuoteEvent& quote, Quantity used,
                                     const InstrumentSpec& spec, const Config& config) {
    Outcome result{id, {}, {}, {}, {}};
    const bool buy = intent.side == Side::Buy;
    const auto size = buy ? quote.ask_quantity : quote.bid_quantity;
    const auto available = size - std::min(used, size);
    if (available <= config.queue_ahead) {
        return result;
    }
    const auto touch = buy ? quote.ask_price : quote.bid_price;
    const auto impact = spec.tick_size.checked_mul(config.slippage_ticks);
    if (!impact) {
        return std::unexpected(Error::Overflow);
    }
    const auto price = buy ? touch.checked_add(*impact) : touch.checked_sub(*impact);
    if (!price) {
        return std::unexpected(Error::Overflow);
    }
    if (buy ? *price > intent.price : *price < intent.price) {
        return result;
    }
    const auto executable =
        round_to_increment(available - config.queue_ahead, spec.lot_size, RoundingMode::Down);
    if (!executable) {
        return std::unexpected(Error::Overflow);
    }
    result.price = *price;
    result.quantity = std::min(intent.quantity, *executable);
    const auto gross =
        notional(*price, result.quantity, buy ? RoundingMode::Up : RoundingMode::Down);
    if (!gross) {
        return std::unexpected(Error::Overflow);
    }
    result.gross = *gross;
    // Gross already fits int64 after rescaling, so the raw product times
    // at most 10,000 bps fits int128. Round the exact fee up once.
    const auto value = static_cast<int128_t>(price->raw()) * result.quantity.raw();
    const auto fee =
        checked_div(value * config.fee_bps, int128_t{10000} * kFixedPointScale, RoundingMode::Up)
            .and_then(narrow_to_int64);
    if (!fee) {
        return std::unexpected(Error::Overflow);
    }
    result.fee = Amount::from_raw(*fee);
    return result;
}

// Event-time statistics. All financial values remain fixed point. Only
// dimensionless returns and their moments use floating point.
class Performance {
public:
    explicit Performance(Amount start) : initial_{start}, previous_{start}, peak_{start} {}

    Result mark(Report& r, const oms::Portfolio& portfolio, const Instrument& inst) {
        const auto& pos = portfolio.position(inst.id);
        const auto value = notional(r.bid, pos.quantity, RoundingMode::Down);
        const auto open = portfolio.unrealized_pnl(inst.id, r.bid);
        if (!value || !open) {
            return std::unexpected(Error::Overflow);
        }
        r.position = pos.quantity;
        r.cash = portfolio.cash(inst.spec.quote_asset);
        r.realized = pos.realized_pnl;
        r.unrealized = *open;
        r.fees = pos.fees;
        r.exposure = *value;
        r.peak_exposure = std::max(r.peak_exposure, *value);
        const auto equity = r.cash.checked_add(*value);
        if (!equity || equity->is_negative()) {
            return std::unexpected(Error::Overflow);
        }
        r.net_pnl = *equity - initial_;
        peak_ = std::max(peak_, *equity);
        r.max_drawdown = std::max(r.max_drawdown, peak_ - *equity);
        if (previous_.is_positive()) {
            const double change = (*equity - previous_).to_double() / previous_.to_double();
            const double delta = change - mean_;
            mean_ += delta / static_cast<double>(++count_);
            m2_ += delta * (change - mean_);
            if (change < 0) {
                downside_ += change * change;
            }
        }
        previous_ = *equity;
        return {};
    }

    void finish(Report& r) const {
        if (count_ > 1 && m2_ > 0) {
            r.sharpe = mean_ / std::sqrt(m2_ / static_cast<double>(count_ - 1));
        }
        if (count_ > 1 && downside_ > 0) {
            r.sortino = mean_ / std::sqrt(downside_ / static_cast<double>(count_));
        }
    }

private:
    Amount initial_;
    Amount previous_;
    Amount peak_;
    std::uint64_t count_{};
    double mean_{};
    double m2_{};
    double downside_{};
};

// One ReplayLoop owns this session and dispatches every callback serially.
class Session final : public EventHandler {
public:
    Session(const InstrumentRegistry& registry, const Instrument& inst, const Config& config,
            const std::filesystem::path& path, const Strategy& strategy, const Clock& clock)
        : registry_{registry},
          inst_{inst},
          cfg_{config},
          path_{path},
          strategy_{strategy},
          clock_{clock},
          book_{inst.id},
          reference_{config.reference},
          performance_{cfg_.initial_cash},
          trading_{inst.spec.session == SessionType::Continuous} {}

    void on_market_event(const MarketEvent& event, EventContext& context) override {
        if (const auto result = consume(event, context); !result) {
            error_ = result.error();
            context.stop();
        }
    }

    void on_timer(const TimerEvent& timer, EventContext& context) override {
        Result result;
        if (timer.timer_id == book_timer_) {
            book_timer_ = 0;
            if (book_.is_tradable() && book_.best_bid() && book_.best_ask()) {
                const auto bid = *book_.best_bid();
                const auto ask = *book_.best_ask();
                result = observe({last_header_, bid.price, bid.quantity, ask.price, ask.quantity},
                                 context);
            } else {
                manager_->invalidate(inst_.id);
                discontinuity_ = true;
            }
        } else {
            auto node = pending_.extract(timer.timer_id);
            result = settle(node.mapped());
        }
        if (!result) {
            error_ = result.error();
            context.stop();
        }
    }

    std::expected<Report, Error> finish() {
        if (error_) {
            return std::unexpected(*error_);
        }
        if (!report_.observations) {
            return std::unexpected(Error::NoMarket);
        }
        if (!pending_.empty() || manager_->fault() || manager_->has_report_gap()) {
            return std::unexpected(Error::Execution);
        }
        if (first_buy_) {
            const auto value = notional(report_.bid, first_buy_->quantity, RoundingMode::Down);
            if (!value) {
                return std::unexpected(Error::Overflow);
            }
            report_.buy_hold_pnl = *value - first_buy_->gross - first_buy_->fee;
        }
        performance_.finish(report_);
        return report_;
    }

private:
    Result consume(const MarketEvent& event, EventContext& context);
    Result update_reference(const MarketEvent& event);
    std::optional<QuoteEvent> reference_quote(Timestamp now) const;
    Result observe(const QuoteEvent& quote, EventContext& context);
    Result settle(const Outcome& result);
    const InstrumentRegistry& registry_;
    const Instrument& inst_;
    const Config cfg_;
    const std::filesystem::path& path_;
    const Strategy& strategy_;
    const Clock& clock_;
    L2Book book_;
    L2Book reference_;
    EventHeader reference_header_{};
    bool reference_trading_{true};
    bool discontinuity_{};
    Performance performance_;
    bool trading_;
    std::optional<oms::OrderManager> manager_;
    std::optional<Error> error_;
    Timestamp start_{};
    EventHeader last_header_{};
    std::uint64_t book_timer_{};
    std::map<std::uint64_t, Outcome> pending_;
    std::map<std::pair<Side, Price>, Quantity> consumed_;
    std::optional<Outcome> first_buy_;
    Report report_{};
};

// A secondary book supplies information only. It is read at the primary
// book timer, after all messages sharing that receive timestamp.
Result Session::update_reference(const MarketEvent& event) {
    if (const auto* status = std::get_if<InstrumentStatusEvent>(&event)) {
        reference_trading_ = status->status == TradingStatus::Trading;
        discontinuity_ = true;
        if (!reference_trading_) {
            reference_.invalidate();
        }
        return {};
    }
    if (const auto* reset = std::get_if<BookResetEvent>(&event)) {
        discontinuity_ = true;
        if (!reference_.apply(*reset)) {
            return std::unexpected(Error::InvalidMarket);
        }
    } else if (const auto* level = std::get_if<BookLevelUpdate>(&event)) {
        const auto* inst = registry_.find(cfg_.reference);
        if (!is_valid_price(inst->spec, level->price) || !reference_.apply(*level)) {
            return std::unexpected(Error::InvalidMarket);
        }
    } else if (const auto* end = std::get_if<BookSnapshotEndEvent>(&event)) {
        if (!reference_.apply(*end)) {
            return std::unexpected(Error::InvalidMarket);
        }
    } else {
        return {};
    }
    reference_header_ = header_of(event);
    return {};
}

std::optional<QuoteEvent> Session::reference_quote(Timestamp now) const {
    if (!reference_trading_ || !reference_.is_tradable()) {
        return {};
    }
    const auto bid = reference_.best_bid();
    const auto ask = reference_.best_ask();
    const auto age = checked_sub(to_unix_nanos(now), to_unix_nanos(reference_header_.receive_time));
    if (!bid || !ask || !age || *age < 0 || *age > cfg_.limits.max_quote_age.count()) {
        return {};
    }
    return QuoteEvent{reference_header_, bid->price, bid->quantity, ask->price, ask->quantity};
}

Result Session::consume(const MarketEvent& event, EventContext& context) {
    const auto& header = header_of(event);
    const auto now = context.now();
    if (header.receive_time != now) {
        return std::unexpected(Error::InvalidTime);
    }
    if (!registry_.find(header.instrument)) {
        return std::unexpected(Error::InvalidMarket);
    }
    if (header.instrument == cfg_.reference) {
        return update_reference(event);
    }
    if (header.instrument != inst_.id) {
        return {};
    }
    if (!manager_) {
        start_ = now;
        const std::map<std::string, Amount> cash{{inst_.spec.quote_asset, cfg_.initial_cash}};
        manager_.emplace(registry_, clock_, cfg_.limits, cash, path_);
        if (const auto fault = manager_->fault()) {
            return std::unexpected(*fault == oms::OrderError::Journal ? Error::Journal
                                                                      : Error::InvalidConfig);
        }
        manager_->set_account_trusted(true);
    }
    using std::chrono::days;
    using std::chrono::floor;
    if (floor<days>(now) != floor<days>(start_)) {
        return std::unexpected(Error::InvalidTime);
    }
    if (const auto* status = std::get_if<InstrumentStatusEvent>(&event)) {
        discontinuity_ = true;
        trading_ = status->status == TradingStatus::Trading;
        manager_->invalidate(inst_.id);
        return {};
    }
    if (const auto* reset = std::get_if<BookResetEvent>(&event)) {
        discontinuity_ = true;
        manager_->invalidate(inst_.id);
        consumed_.clear();
        if (!book_.apply(*reset)) {
            return std::unexpected(Error::InvalidMarket);
        }
        return {};
    }
    if (cfg_.feed == Feed::Quote) {
        if (const auto* quote = std::get_if<QuoteEvent>(&event)) {
            return observe(*quote, context);
        }
        return {};
    }
    if (cfg_.feed == Feed::Bar) {
        const auto* bar = std::get_if<BarEvent>(&event);
        if (!bar) {
            return {};
        }
        const auto end = checked_add(to_unix_nanos(header.exchange_time), bar->interval.count());
        if (bar->interval <= 0ns || !end || *end > to_unix_nanos(now)) {
            return std::unexpected(Error::InvalidTime);
        }
        if (!bar->low.is_positive() || bar->low > std::min(bar->open, bar->close) ||
            bar->high < std::max(bar->open, bar->close) || bar->volume.is_negative()) {
            return std::unexpected(Error::InvalidMarket);
        }
        const auto bid = bar->close.checked_sub(inst_.spec.tick_size);
        const auto ask = bar->close.checked_add(inst_.spec.tick_size);
        if (!bid || !ask) {
            return std::unexpected(Error::Overflow);
        }
        consumed_.clear();
        return observe({header, *bid, bar->volume, *ask, bar->volume}, context);
    }
    if (const auto* level = std::get_if<BookLevelUpdate>(&event)) {
        if (!is_valid_price(inst_.spec, level->price) || !book_.apply(*level)) {
            return std::unexpected(Error::InvalidMarket);
        }
        if (level->quantity.is_zero()) {
            consumed_.erase({level->side, level->price});
        }
        if (!book_.is_valid()) {
            return {};
        }
    } else if (const auto* end = std::get_if<BookSnapshotEndEvent>(&event)) {
        if (!book_.apply(*end)) {
            return std::unexpected(Error::InvalidMarket);
        }
    } else {
        return {};
    }
    // A single L2 message can contain many deltas. Batch all updates at
    // this receive time, before any event at the next nanosecond.
    last_header_ = header;
    if (!book_timer_) {
        if (now == Timestamp::max()) {
            return std::unexpected(Error::InvalidTime);
        }
        book_timer_ = context.schedule_after(1ns);
    }
    return {};
}

Result Session::observe(const QuoteEvent& quote, EventContext& context) {
    if (quote.bid_quantity.is_negative() || quote.ask_quantity.is_negative()) {
        return std::unexpected(Error::InvalidMarket);
    }
    if (!trading_ || !quote.has_bid() || !quote.has_ask() || quote.is_crossed_or_locked()) {
        discontinuity_ = true;
        manager_->invalidate(inst_.id);
        return {};
    }
    if (!is_valid_price(inst_.spec, quote.bid_price) ||
        !is_valid_price(inst_.spec, quote.ask_price)) {
        return std::unexpected(Error::InvalidMarket);
    }
    const auto reference = reference_quote(context.now());
    const bool reset = std::exchange(discontinuity_, false);
    if (quote.header.receive_time < cfg_.measure_from) {
        (void)strategy_({context.now(), quote, {}, cfg_.initial_cash, reference, true, reset});
        return {};
    }
    manager_->update_market(quote, TradingStatus::Trading);
    ++report_.observations;
    report_.bid = quote.bid_price;
    report_.last_mark = quote.header.receive_time;
    if (auto result = performance_.mark(report_, manager_->portfolio(), inst_); !result) {
        return result;
    }
    const auto intent = strategy_({context.now(), quote, manager_->portfolio().position(inst_.id),
                                   report_.cash, reference, false, reset});
    if (!intent) {
        return {};
    }
    if (intent->instrument != inst_.id) {
        return std::unexpected(Error::InvalidConfig);
    }
    const auto id = manager_->submit(*intent);
    if (!id) {
        if (manager_->fault()) {
            return std::unexpected(Error::Journal);
        }
        ++report_.rejected;
        return {};
    }
    ++report_.submitted;
    auto& venue = manager_->simulator();
    if (!venue.process_next() || manager_->fault()) {
        return std::unexpected(Error::Execution);
    }
    const auto touch = intent->side == Side::Buy ? quote.ask_price : quote.bid_price;
    auto& used = consumed_[{opposite(intent->side), touch}];
    auto outcome = decide(*id, *intent, quote, used, inst_.spec, cfg_);
    if (!outcome) {
        return std::unexpected(outcome.error());
    }
    used += outcome->quantity;  // bounded by displayed quantity
    if (cfg_.report_latency == 0ns) {
        return settle(*outcome);
    }
    const auto due = checked_add(to_unix_nanos(context.now()), cfg_.report_latency.count());
    if (!due) {
        return std::unexpected(Error::InvalidTime);
    }
    pending_.emplace(context.schedule_at(timestamp_from_unix_nanos(*due)), *outcome);
    return {};
}

Result Session::settle(const Outcome& result) {
    auto& venue = manager_->simulator();
    const auto* order = manager_->find(result.id);
    if (result.quantity.is_positive()) {
        const auto turnover = report_.turnover.checked_add(result.gross);
        if (!turnover) {
            return std::unexpected(Error::Overflow);
        }
        if (!venue.fill(result.id, result.price, result.quantity, result.fee, oms::Delivery::Normal,
                        oms::Liquidity::Taker) ||
            manager_->fault()) {
            return std::unexpected(Error::Execution);
        }
        ++report_.fills;
        report_.turnover = *turnover;
        if (!first_buy_ && order->original.side == Side::Buy) {
            first_buy_ = result;
        }
    }
    if (order->leaves.is_positive()) {
        if (!venue.expire(result.id) || manager_->fault()) {
            return std::unexpected(Error::Execution);
        }
        ++report_.expirations;
    }
    if (result.quantity.is_positive()) {
        return performance_.mark(report_, manager_->portfolio(), inst_);
    }
    return {};
}
}  // namespace

std::expected<Report, Error> run(EventSource& source, const InstrumentRegistry& registry,
                                 const Config& config, const std::filesystem::path& journal,
                                 const Strategy& strategy) {
    const auto* inst = registry.find(config.instrument);
    if (config.reference.is_valid()) {
        const auto* ref = registry.find(config.reference);
        if (!inst || !ref || ref == inst || config.feed != Feed::Book ||
            ref->spec.session != SessionType::Continuous ||
            ref->spec.quote_asset != inst->spec.quote_asset) {
            return std::unexpected(Error::InvalidConfig);
        }
    }
    if (!inst || !strategy || !config.initial_cash.is_positive() || config.report_latency < 0ns ||
        config.fee_bps > 10000 || config.queue_ahead.is_negative() ||
        !is_multiple_of(config.queue_ahead, inst->spec.lot_size) || config.feed > Feed::Bar) {
        return std::unexpected(Error::InvalidConfig);
    }
    SimulatedClock clock{Timestamp::min()};
    Session session{registry, *inst, config, journal, strategy, clock};
    ReplayLoop loop{clock, session};
    // Only one-shot timers exist. Drain the last observation and all frozen
    // reports even when no further market event follows submission.
    const auto stats = loop.run(source, Timestamp::max());
    if (source.incomplete()) {
        return std::unexpected(Error::IncompleteInput);
    }
    if (stats.clock_regressions != 0) {
        return std::unexpected(Error::InvalidTime);
    }
    return session.finish();
}
}  // namespace hte::backtest
