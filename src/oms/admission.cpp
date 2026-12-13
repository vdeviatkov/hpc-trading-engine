#include <algorithm>
#include <chrono>

#include "hte/oms/order_manager.hpp"

namespace hte::oms {
namespace {
using Result = std::expected<void, OrderError>;

struct Reservation {
    int128_t exposure{};
    int128_t cash{};
    int128_t units{};
};

struct Balance {
    int128_t gross{};
    int128_t reserved{};
    int128_t pnl{};
};

Result validate_quote(const std::optional<QuoteEvent>& quote, Timestamp now, Duration max_age) {
    if (!quote || quote->header.receive_time > now) {
        return std::unexpected(OrderError::MarketUnavailable);
    }
    const auto age = checked_sub(to_unix_nanos(now), to_unix_nanos(quote->header.receive_time));
    if (!age || *age > max_age.count()) {
        return std::unexpected(OrderError::StaleQuote);
    }
    return {};
}

// Per-lot ceiling bounds even a fill split into the smallest legal lots.
Result reserve(Reservation& r, Side side, Price price, Quantity qty, Price ask, Quantity lot,
               Amount fee_per_lot) {
    const auto lots = qty.raw() / lot.raw();
    const auto cost = notional(price, lot, RoundingMode::Up);
    const auto gross = notional(std::max(price, ask), qty, RoundingMode::Up);
    if (!cost || !gross) {
        return std::unexpected(OrderError::Overflow);
    }
    const auto cash =
        (static_cast<int128_t>(fee_per_lot.raw()) + (side == Side::Buy ? cost->raw() : 0)) * lots;
    if (cash > INT64_MAX) {
        return std::unexpected(OrderError::Overflow);
    }
    r.cash = std::max(r.cash, cash);
    r.exposure = std::max<int128_t>(r.exposure, gross->raw());
    r.units = std::max<int128_t>(r.units, qty.raw());
    return {};
}
}  // namespace

void OrderManager::update_market(const QuoteEvent& quote, TradingStatus status) {
    const auto id = quote.header.instrument;
    const auto* inst = portfolio_.registry().find(id);
    if (!inst || id.value() >= quotes_.size()) {
        return;
    }
    auto& current = quotes_[id.value()];
    if (status != TradingStatus::Trading || !quote.has_bid() || !quote.has_ask() ||
        quote.is_crossed_or_locked() || !is_valid_price(inst->spec, quote.bid_price) ||
        !is_valid_price(inst->spec, quote.ask_price) || quote.header.receive_time > clock_.now() ||
        (current && current->header.receive_time > quote.header.receive_time)) {
        current.reset();
        return;
    }
    current = quote;
}

void OrderManager::invalidate(InstrumentId id) {
    if (id.value() < quotes_.size()) {
        quotes_[id.value()].reset();
    }
}

Result OrderManager::check(Timestamp now, const OrderIntent& intent, ClientOrderId replacing) {
    using namespace std::chrono;
    poll(now);
    if (fault_) {
        return std::unexpected(*fault_);
    }
    if (killed_) {
        return std::unexpected(OrderError::Killed);
    }
    if (!account_trusted_ || portfolio_.registry().size() != quotes_.size()) {
        return std::unexpected(OrderError::UntrustedAccount);
    }
    if (now < start_ || floor<days>(now) != floor<days>(start_)) {
        return std::unexpected(OrderError::SessionEnded);
    }
    if (has_report_gap() ||
        std::ranges::any_of(orders_, [](const auto& entry) { return entry.second.uncertain; })) {
        return std::unexpected(OrderError::Unreconciled);
    }
    const auto* inst = portfolio_.registry().find(intent.instrument);
    if (!inst) {
        return std::unexpected(OrderError::UnknownInstrument);
    }
    const auto& spec = inst->spec;
    if (intent.type != OrderType::Limit || intent.time_in_force != TimeInForce::GoodTillCancel ||
        (intent.side != Side::Buy && intent.side != Side::Sell)) {
        return std::unexpected(OrderError::UnsupportedOrder);
    }
    if (!is_valid_order_quantity(spec, intent.quantity)) {
        return std::unexpected(OrderError::InvalidQuantity);
    }
    if (!is_valid_price(spec, intent.price)) {
        return std::unexpected(OrderError::InvalidPrice);
    }
    if (intent.quantity > limits_.max_order_quantity) {
        return std::unexpected(OrderError::QuantityLimit);
    }
    const auto value = notional(intent.price, intent.quantity, RoundingMode::Up);
    if (!value) {
        return std::unexpected(OrderError::Overflow);
    }
    if (*value > limits_.max_order_notional) {
        return std::unexpected(OrderError::NotionalLimit);
    }
    if (*notional(intent.price, intent.quantity, RoundingMode::Down) < spec.min_notional) {
        return std::unexpected(OrderError::BelowMinimum);
    }
    const auto& quote = quotes_[inst->id.value()];
    if (auto valid = validate_quote(quote, now, limits_.max_quote_age); !valid) {
        return valid;
    }
    // Two-sided distance from the exact midpoint, no tick rounding.
    const auto mid2 = static_cast<int128_t>(quote->bid_price.raw()) + quote->ask_price.raw();
    const auto delta = 2 * static_cast<int128_t>(intent.price.raw()) - mid2;
    if ((delta < 0 ? -delta : delta) * 10'000 > mid2 * limits_.price_band_bps) {
        return std::unexpected(OrderError::PriceBand);
    }
    if (auto result = check_exposure(intent, replacing, now); !result) {
        return result;
    }
    while (!admissions_.empty() && now - admissions_.front() >= seconds{1}) {
        admissions_.pop_front();
    }
    if (admissions_.size() >= limits_.max_orders_per_second) {
        return std::unexpected(OrderError::RateLimit);
    }
    return {};
}

Result OrderManager::check_exposure(const OrderIntent& intent, ClientOrderId replacing,
                                    Timestamp now) const {
    std::map<std::string_view, Balance> balances;
    for (const auto& inst : portfolio_.registry().instruments()) {
        auto& balance = balances[inst.spec.quote_asset];
        const auto& pos = portfolio_.position(inst.id);
        balance.pnl += static_cast<int128_t>(pos.realized_pnl.raw()) - pos.fees.raw();
        const auto& quote = quotes_[inst.id.value()];
        if (!pos.quantity.is_zero()) {
            if (auto valid = validate_quote(quote, now, limits_.max_quote_age); !valid) {
                return valid;
            }
            const auto pnl = portfolio_.unrealized_pnl(inst.id, quote->bid_price);
            const auto gross = notional(quote->ask_price, pos.quantity, RoundingMode::Up);
            if (!pnl || !gross) {
                return std::unexpected(OrderError::Overflow);
            }
            balance.pnl += pnl->raw();
            balance.gross += gross->raw();
        }

        int128_t buys = pos.quantity.raw();
        int128_t sells = 0;
        const auto add = [&](const Reservation& r, Side side) {
            balance.gross += r.exposure;
            balance.reserved += r.cash;
            (side == Side::Buy ? buys : sells) += r.units;
        };
        const auto reserve_terms = [&](Reservation& r, Side side, Price price, Quantity qty) {
            return reserve(r, side, price, qty, quote->ask_price, inst.spec.lot_size,
                           limits_.max_fee_per_lot);
        };
        for (const auto& [id, order] : orders_) {
            if (is_terminal(order.phase) || order.original.instrument != inst.id) {
                continue;
            }
            if (auto valid = validate_quote(quote, now, limits_.max_quote_age); !valid) {
                return valid;
            }
            Reservation r;
            const auto side = order.original.side;
            if (auto result = reserve_terms(r, side, order.price, order.leaves); !result) {
                return result;
            }
            // A racing fill invalidates the venue's compare-and-set replace.
            // Reserve the larger of the two mutually exclusive outcomes.
            if (id == replacing || order.phase == OrderState::PendingReplace) {
                const auto price = id == replacing ? intent.price : order.replacement_price;
                const auto qty = id == replacing ? intent.quantity : order.replacement_leaves;
                if (auto result = reserve_terms(r, side, price, qty); !result) {
                    return result;
                }
            }
            add(r, side);
        }
        if (!replacing.is_valid() && inst.id == intent.instrument) {
            Reservation r;
            if (auto result = reserve_terms(r, intent.side, intent.price, intent.quantity);
                !result) {
                return result;
            }
            add(r, intent.side);
        }
        if (buys > limits_.max_position.raw()) {
            return std::unexpected(OrderError::PositionLimit);
        }
        if (sells > pos.quantity.raw()) {
            return std::unexpected(OrderError::InsufficientPosition);
        }
    }
    for (const auto& [currency, balance] : balances) {
        if (balance.pnl <= -limits_.max_daily_loss.raw()) {
            return std::unexpected(OrderError::DailyLoss);
        }
        if (balance.gross > limits_.max_gross_exposure.raw()) {
            return std::unexpected(OrderError::ExposureLimit);
        }
        if (balance.reserved > portfolio_.cash(currency).raw()) {
            return std::unexpected(OrderError::InsufficientCash);
        }
    }
    return {};
}
}  // namespace hte::oms
