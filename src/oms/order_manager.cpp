#include "hte/oms/order_manager.hpp"

#include <format>
#include <utility>

namespace hte::oms {
namespace {
using State = OrderState;
using Result = std::expected<void, OrderError>;

bool valid_limits(const AdmissionLimits& limits) noexcept {
    return limits.max_order_quantity.is_positive() && limits.max_order_notional.is_positive() &&
           limits.max_position.is_positive() && limits.max_gross_exposure.is_positive() &&
           limits.max_daily_loss.is_positive() && !limits.max_fee_per_lot.is_negative() &&
           limits.price_band_bps > 0 && limits.price_band_bps <= 10'000 &&
           limits.max_orders_per_second > 0 && limits.max_quote_age > Duration::zero() &&
           limits.request_timeout > Duration::zero();
}

std::string describe(const ReportAck& r) {
    return std::format("ack {}", r.venue_order_id);
}
std::string describe(const ReportReject& r) {
    return std::format("reject {}", to_string(r.reason));
}
std::string describe(const ReportFill& r) {
    return std::format("fill {} {} {} {}", r.price.raw(), r.quantity.raw(), r.fee.raw(),
                       std::to_underlying(r.liquidity));
}
std::string describe(const ReportCanceled& r) {
    return std::format("canceled {} {}", r.canceled_quantity.raw(), to_string(r.reason));
}
std::string describe(const ReportCancelReject& r) {
    return std::format("cancel-reject {}", to_string(r.reason));
}
std::string describe(const ReportReplaced& r) {
    return std::format("replaced {} {}", r.price.raw(), r.leaves.raw());
}
std::string describe(const ReportReplaceReject& r) {
    return std::format("replace-reject {}", to_string(r.reason));
}
std::string describe(const ReportStatus& r) {
    return std::format("status {} {} {} {} {}", std::to_underlying(r.status), r.cum_filled.raw(),
                       r.leaves.raw(), r.price.raw(), r.query_id);
}
}  // namespace

std::string_view to_string(OrderState state) noexcept {
    switch (state) {
        case State::PendingNew:
            return "pending-new";
        case State::Open:
            return "open";
        case State::PartiallyFilled:
            return "partially-filled";
        case State::PendingCancel:
            return "pending-cancel";
        case State::PendingReplace:
            return "pending-replace";
        case State::Unknown:
            return "unknown";
        case State::Filled:
            return "filled";
        case State::Canceled:
            return "canceled";
        case State::Rejected:
            return "rejected";
    }
    return "invalid";
}

OrderManager::OrderManager(const InstrumentRegistry& registry, const Clock& clock,
                           AdmissionLimits limits,
                           const std::map<std::string, Amount>& initial_cash,
                           const std::filesystem::path& journal)
    : OrderManager(registry, clock, limits, initial_cash, journal, nullptr) {}

OrderManager::OrderManager(const InstrumentRegistry& registry, const Clock& clock,
                           AdmissionLimits limits,
                           const std::map<std::string, Amount>& initial_cash,
                           const std::filesystem::path& journal, ExecutionGateway* paper)
    : clock_{clock},
      limits_{limits},
      start_{clock.now()},
      portfolio_{registry},
      simulator_{clock, registry, limits.max_fee_per_lot},
      gateway_{paper ? *paper : simulator_},
      quotes_(registry.size()) {
    if (!valid_limits(limits)) {
        fault_ = OrderError::InvalidLimits;
        return;
    }
    for (const auto& [currency, cash] : initial_cash) {
        if (currency.empty() || cash.is_negative()) {
            fault_ = OrderError::UntrustedAccount;
            return;
        }
        portfolio_.set_cash(currency, cash);
    }
    auto writer = EventLogWriter::create(journal, {kEventLogVersion, start_, "hte-oms-v1"});
    if (!writer) {
        fault_ = OrderError::Journal;
        return;
    }
    journal_.emplace(std::move(*writer));
    for (const auto& inst : registry.instruments()) {
        if (!journal_->write_instrument(start_, inst)) {
            fault_ = OrderError::Journal;
            return;
        }
    }
    for (const auto& [currency, cash] : initial_cash) {
        if (!journal_->write_raw(start_, std::format("cash {} {}", cash.raw(), currency))) {
            fault_ = OrderError::Journal;
            return;
        }
    }
    if (!journal_->sync()) {
        fault_ = OrderError::Journal;
        return;
    }
    gateway_.set_report_sink([this](const ExecutionReport& report) { receive(report); });
}

bool OrderManager::record(Timestamp time, std::string_view text) {
    if (fault_) {
        return false;
    }
    if (!journal_->write_raw(time, text) || !journal_->sync()) {
        fault_ = OrderError::Journal;
        return false;
    }
    return true;
}

const ManagedOrder* OrderManager::find(ClientOrderId id) const noexcept {
    const auto it = orders_.find(id);
    return it == orders_.end() ? nullptr : &it->second;
}

void OrderManager::kill() {
    killed_ = true;
    if (!record(clock_.now(), "kill")) {
        return;
    }
    for (auto& entry : orders_) {
        cancel_on_kill(entry.second);
    }
}

void OrderManager::cancel_on_kill(ManagedOrder& order) {
    if (killed_ && !order.kill_cancel_sent && writable(order)) {
        order.kill_cancel_sent = true;
        (void)cancel(order.id);
    }
}

void OrderManager::poll(Timestamp now) {
    for (auto& [id, order] : orders_) {
        if (order.uncertain || is_terminal(order.phase) || writable(order)) {
            continue;
        }
        const auto elapsed = checked_sub(to_unix_nanos(now), to_unix_nanos(order.requested_at));
        if (!elapsed || *elapsed < 0 || *elapsed >= limits_.request_timeout.count()) {
            order.uncertain = true;
            if (!record(now, std::format("timeout {}", id.value()))) {
                return;
            }
        }
    }
}

bool OrderManager::writable(const ManagedOrder& order) const noexcept {
    return order.state() == State::Open || order.state() == State::PartiallyFilled;
}

std::expected<ClientOrderId, OrderError> OrderManager::submit(const OrderIntent& intent) {
    const auto now = clock_.now();
    if (auto risk = check(now, intent); !risk) {
        return std::unexpected(risk.error());
    }
    const ClientOrderId id{orders_.size() + 1};
    if (!id.is_valid()) {
        return std::unexpected(OrderError::Overflow);
    }
    if (!record(now,
                std::format("submit {} {} {} {} {}", id.value(), intent.instrument.value(),
                            to_string(intent.side), intent.price.raw(), intent.quantity.raw()))) {
        return std::unexpected(*fault_);
    }
    admissions_.push_back(now);
    orders_.emplace(
        id, ManagedOrder{id, intent, intent.price, intent.quantity, {}, 0, State::PendingNew, now});
    gateway_.submit(GatewayKey{}, id, intent);
    return id;
}

Result OrderManager::replace(ClientOrderId id, Price price, Quantity leaves) {
    if (&gateway_ != &simulator_)
        return std::unexpected(OrderError::UnsupportedOrder);
    const auto it = orders_.find(id);
    if (it == orders_.end()) {
        return std::unexpected(OrderError::UnknownOrder);
    }
    auto& order = it->second;
    if (!writable(order)) {
        return std::unexpected(OrderError::InvalidState);
    }
    auto intent = order.original;
    intent.price = price;
    intent.quantity = leaves;
    const auto now = clock_.now();
    if (auto risk = check(now, intent, id); !risk) {
        return risk;
    }
    if (!order.filled.checked_add(leaves)) {
        return std::unexpected(OrderError::Overflow);
    }
    if (!record(now, std::format("replace {} {} {} {}", id.value(), price.raw(), leaves.raw(),
                                 order.filled.raw()))) {
        return std::unexpected(*fault_);
    }
    admissions_.push_back(now);
    order.phase = State::PendingReplace;
    order.requested_at = now;
    order.replacement_price = price;
    order.replacement_leaves = leaves;
    gateway_.replace(GatewayKey{}, id, price, leaves, order.filled);
    return {};
}

Result OrderManager::cancel(ClientOrderId id) {
    const auto it = orders_.find(id);
    if (it == orders_.end()) {
        return std::unexpected(OrderError::UnknownOrder);
    }
    auto& order = it->second;
    if (!writable(order)) {
        return std::unexpected(OrderError::InvalidState);
    }
    // Risk-reducing cancels remain available under a kill, halt or stale feed.
    const auto now = clock_.now();
    if (!record(now, std::format("cancel {}", id.value()))) {
        return std::unexpected(*fault_);
    }
    order.phase = State::PendingCancel;
    order.requested_at = now;
    gateway_.cancel(GatewayKey{}, id);
    return {};
}

Result OrderManager::reconcile(ClientOrderId id) {
    const auto it = orders_.find(id);
    if (it == orders_.end()) {
        return std::unexpected(OrderError::UnknownOrder);
    }
    auto& order = it->second;
    if (is_terminal(order.state()) && !has_report_gap()) {
        return std::unexpected(OrderError::InvalidState);
    }
    if (order.query_id == UINT64_MAX) {
        return std::unexpected(OrderError::Overflow);
    }
    ++order.query_id;
    if (!record(clock_.now(),
                std::format("query {} {} {}", id.value(), last_exec_, order.query_id))) {
        return std::unexpected(*fault_);
    }
    order.uncertain = true;
    gateway_.request_status(GatewayKey{}, id, last_exec_, order.query_id);
    return {};
}

void OrderManager::receive(const ExecutionReport& report) {
    const auto seq = exec_id_of(report);
    if (fault_ || seq <= last_exec_) {
        return;
    }
    if (seq != last_exec_ + 1) {
        // Freeze admission until the missing prefix has been replayed.
        (void)record(report.receive_time, std::format("gap {} {}", last_exec_, seq));
        return;
    }
    const auto id = order_of(report);
    const auto payload = std::visit([](const auto& r) { return describe(r); }, report.body);
    if (!record(report.receive_time, std::format("report {} {} {} {}", seq, id.value(),
                                                 to_unix_nanos(report.exchange_time), payload))) {
        return;
    }
    const auto it = orders_.find(id);
    if (it == orders_.end() || !apply(it->second, report.body)) {
        if (!fault_) {
            fault_ = OrderError::InvalidReport;
        }
        return;
    }
    last_exec_ = seq;
    cancel_on_kill(it->second);
}

bool OrderManager::apply(ManagedOrder& order, const ReportBody& body) {
    auto& phase = order.phase;
    const auto working = [&] {
        return order.filled.is_zero() ? State::Open : State::PartiallyFilled;
    };
    if (const auto* status = std::get_if<ReportStatus>(&body)) {
        if (status->cum_filled != order.filled) {
            return false;
        }
        if (status->status == VenueOrderStatus::NotFound) {
            if (phase != State::PendingNew && phase != State::Rejected) {
                return false;
            }
            phase = State::Rejected;
            order.leaves = {};
        } else {
            if (status->price != order.price || status->leaves != order.leaves ||
                (status->status == VenueOrderStatus::Done) != is_terminal(phase)) {
                return false;
            }
            if (!is_terminal(phase)) {
                // FIFO status after a lost cancel/replace proves it never took effect.
                phase = working();
            }
        }
        // A replayed response must not unlock a newer outstanding query.
        order.uncertain = status->query_id != order.query_id;
        return true;
    }
    if (is_terminal(phase)) {
        // A full fill or expiry can win either race before the reject arrives.
        return std::holds_alternative<ReportCancelReject>(body) ||
               std::holds_alternative<ReportReplaceReject>(body);
    }
    if (const auto* ack = std::get_if<ReportAck>(&body)) {
        if (phase != State::PendingNew) {
            return false;
        }
        order.venue_order_id = ack->venue_order_id;
        phase = State::Open;
    } else if (std::holds_alternative<ReportReject>(body)) {
        if (phase != State::PendingNew) {
            return false;
        }
        order.leaves = {};
        phase = State::Rejected;
    } else if (const auto* fill = std::get_if<ReportFill>(&body)) {
        const auto& intent = order.original;
        const auto& spec = portfolio_.registry().find(intent.instrument)->spec;
        if (phase == State::PendingNew || fill->quantity > order.leaves ||
            !is_multiple_of(fill->quantity, spec.lot_size) || !is_valid_price(spec, fill->price) ||
            (intent.side == Side::Buy ? fill->price > order.price : fill->price < order.price)) {
            return false;
        }
        if (!portfolio_.apply_fill(intent.instrument, intent.side, fill->price, fill->quantity,
                                   fill->fee)) {
            fault_ = OrderError::Accounting;
            return false;
        }
        order.filled += fill->quantity;
        order.leaves -= fill->quantity;
        if (order.leaves.is_zero()) {
            phase = State::Filled;
        } else if (phase == State::Open) {
            phase = State::PartiallyFilled;
        }
    } else if (const auto* cancel = std::get_if<ReportCanceled>(&body)) {
        if (cancel->canceled_quantity != order.leaves ||
            (cancel->reason == CancelReason::Requested && phase != State::PendingCancel)) {
            return false;
        }
        order.leaves = {};
        phase = State::Canceled;
    } else if (std::holds_alternative<ReportCancelReject>(body)) {
        if (phase != State::PendingCancel) {
            return false;
        }
        phase = working();
    } else {
        if (phase != State::PendingReplace) {
            return false;
        }
        if (const auto* change = std::get_if<ReportReplaced>(&body)) {
            if (change->price != order.replacement_price ||
                change->leaves != order.replacement_leaves) {
                return false;
            }
            order.price = change->price;
            order.leaves = change->leaves;
        }
        phase = working();
    }
    return true;
}
}  // namespace hte::oms
