#include "hte/paper/alpaca.hpp"

#include <cstdlib>
#include <format>

#include "hte/core/decimal.hpp"

#include "../adapters/alpaca/validation.hpp"

namespace hte::paper {
namespace {
using namespace std::chrono_literals;
using namespace oms;
using Failure = std::unexpected<PaperError>;
using Result = std::expected<Receipt, PaperError>;
using Element = simdjson::dom::element;
constexpr InstrumentId instrument{0};
constexpr auto one = Quantity::from_raw(kFixedPointScale);
constexpr auto max_age = 2s;

bool parse(simdjson::dom::parser& parser, const net::HttpResponse& response, Element& root) {
    return response.status == 200 && !parser.parse(response.body).get(root) &&
           alpaca::detail::unique_keys(root);
}

std::string_view field(Element row, std::string_view key) {
    std::string_view value;
    if (row[key].get_string().get(value))
        return {};
    return value;
}

bool disabled(Element row, std::string_view key) {
    bool value{};
    return !row[key].get_bool().get(value) && !value;
}

bool uuid(std::string_view value) {
    if (value.size() != 36)
        return false;
    for (std::size_t i = 0; i < value.size(); ++i) {
        const auto c = value[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (c != '-')
                return false;
        } else if (!(('0' <= c && c <= '9') || ('a' <= c && c <= 'f') || ('A' <= c && c <= 'F')))
            return false;
    }
    return true;
}

struct Account {
    std::string id;
    Amount cash, power, equity, previous;
};

std::optional<Account> account(const net::HttpResponse& response) {
    simdjson::dom::parser parser;
    Element row;
    if (!parse(parser, response, row) || !uuid(field(row, "id")) ||
        field(row, "status") != "ACTIVE" || field(row, "currency") != "USD" ||
        !disabled(row, "account_blocked") || !disabled(row, "trading_blocked") ||
        !disabled(row, "trade_suspended_by_user"))
        return {};
    const auto cash = parse_fixed<Amount>(field(row, "cash"));
    const auto power = parse_fixed<Amount>(field(row, "buying_power"));
    const auto equity = parse_fixed<Amount>(field(row, "equity"));
    const auto previous = parse_fixed<Amount>(field(row, "last_equity"));
    if (!cash || cash->is_negative() || !power || power->is_negative() || !equity ||
        !equity->is_positive() || !previous || !previous->is_positive())
        return {};
    return Account{std::string{field(row, "id")}, *cash, *power, *equity, *previous};
}

bool empty_list(const net::HttpResponse& response) {
    simdjson::dom::parser parser;
    Element root;
    simdjson::dom::array rows;
    return parse(parser, response, root) && !root.get_array().get(rows) && rows.size() == 0;
}

bool positions_match(const net::HttpResponse& response, std::string_view symbol,
                     const Position& pos) {
    if (pos.quantity.is_zero())
        return empty_list(response);
    simdjson::dom::parser parser;
    Element root;
    simdjson::dom::array rows;
    if (!parse(parser, response, root) || root.get_array().get(rows) || rows.size() != 1)
        return false;
    const auto row = *rows.begin();
    return field(row, "symbol") == symbol && field(row, "asset_class") == "us_equity" &&
           field(row, "side") == "long" &&
           parse_fixed<Quantity>(field(row, "qty")) == pos.quantity &&
           parse_fixed<Amount>(field(row, "cost_basis")) == pos.cost_basis;
}

struct Snapshot {
    std::string uuid;
    Timestamp submitted, updated;
    OrderState state;
    Price fill{};
    Timestamp filled_at{};
};

std::optional<Snapshot> snapshot(const net::HttpResponse& response, const Purchase& request,
                                 std::string_view client) {
    simdjson::dom::parser parser;
    Element row;
    if (!parse(parser, response, row) || !uuid(field(row, "id")) ||
        field(row, "client_order_id") != client || field(row, "symbol") != request.spec.symbol ||
        field(row, "asset_class") != "us_equity" || field(row, "type") != "limit" ||
        field(row, "side") != "buy" || field(row, "time_in_force") != "gtc" ||
        !disabled(row, "extended_hours") ||
        parse_fixed<Price>(field(row, "limit_price")) != request.limit ||
        parse_fixed<Quantity>(field(row, "qty")) != one)
        return {};
    const auto submitted = alpaca::detail::timestamp(field(row, "submitted_at"));
    const auto updated = alpaca::detail::timestamp(field(row, "updated_at"));
    const auto filled = parse_fixed<Quantity>(field(row, "filled_qty"));
    if (!submitted || *submitted < request.session.open || *submitted >= request.session.close ||
        !updated || *updated < *submitted || !filled)
        return {};
    Snapshot result{std::string{field(row, "id")}, *submitted, *updated, OrderState::Open};
    const auto status = field(row, "status");
    if (status == "filled") {
        const auto price = parse_fixed<Price>(field(row, "filled_avg_price"));
        const auto time = alpaca::detail::timestamp(field(row, "filled_at"));
        if (*filled != one || !price || !is_valid_price(request.spec, *price) ||
            *price > request.limit || !time || *time < *submitted || *time > *updated ||
            *time >= request.session.close)
            return {};
        result.state = OrderState::Filled;
        result.fill = *price;
        result.filled_at = *time;
    } else if (status == "partially_filled" && filled->is_positive() && *filled < one) {
        // An identified working remainder can be canceled. Never turn its
        // cumulative average into an individual execution.
        result.state = OrderState::PartiallyFilled;
    } else {
        Element average, time;
        if (!filled->is_zero() || row["filled_avg_price"].get(average) || !average.is_null() ||
            row["filled_at"].get(time) || !time.is_null())
            return {};
        if (status == "rejected")
            result.state = OrderState::Rejected;
        else if (status == "canceled" || status == "expired")
            result.state = OrderState::Canceled;
        else if (status == "pending_cancel")
            result.state = OrderState::PendingCancel;
        else if (status != "new" && status != "accepted" && status != "pending_new")
            return {};
    }
    return result;
}
}  // namespace

std::string_view to_string(PaperError error) noexcept {
    switch (error) {
        case PaperError::Configuration:
            return "invalid configuration";
        case PaperError::Account:
            return "untrusted account or insufficient loss budget";
        case PaperError::Market:
            return "unavailable or stale market";
        case PaperError::Risk:
            return "risk rejected";
        case PaperError::Interrupted:
            return "stopped before dispatch";
        case PaperError::Journal:
            return "journal unavailable";
        case PaperError::Unresolved:
            return "unresolved order - inspect paper account before any further action";
        case PaperError::Mismatch:
            return "account mismatch - inspect paper account before any further action";
    }
    return "unknown";
}

// One stack-owned session. Only this gateway can bind paper execution to
// the manager. REST snapshots have no session sequence. The counter orders
// locally derived reports and the journal binds the local handle to a UUID.
class AlpacaGateway final : public oms::ExecutionGateway {
public:
    AlpacaGateway(const Purchase& request, const Clock& clock, Transport& transport,
                  const StopRequested& stop)
        : request_{request}, clock_{clock}, transport_{transport}, stop_{stop} {}

    Result run(const QuoteSource& quote);

private:
    using Method = Transport::Method;
    net::HttpResponse read(const std::string& target) {
        return transport_.send(Method::Read, target, {});
    }
    std::uint64_t last_execution() const noexcept override { return sequence_; }
    void submit(GatewayKey, ClientOrderId id, const OrderIntent& intent) override;
    void cancel(GatewayKey, ClientOrderId) override;
    void replace(GatewayKey, ClientOrderId, Price, Quantity, Quantity) override { std::abort(); }
    void request_status(GatewayKey, ClientOrderId id, std::uint64_t, std::uint64_t query) override;
    bool fresh(Timestamp now) const;
    void acknowledge(ClientOrderId id, const Snapshot& order);

    const Purchase request_;
    const Clock& clock_;
    Transport& transport_;
    const StopRequested& stop_;
    Timestamp start_{}, market_time_{};
    std::string client_;
    std::optional<Snapshot> last_snapshot_;
    std::string venue_;
    std::uint64_t sequence_{};
    bool sent_{}, cancel_sent_{};
    OrderManager* manager_{};
};

bool AlpacaGateway::fresh(Timestamp now) const {
    const auto elapsed = checked_sub(to_unix_nanos(now), to_unix_nanos(start_));
    const auto age = checked_sub(to_unix_nanos(now), to_unix_nanos(market_time_));
    return elapsed && *elapsed >= 0 && Duration{*elapsed} <= 30s && now < request_.session.close &&
           market_time_ >= request_.session.open && age && *age >= 0 && Duration{*age} <= max_age;
}

Result AlpacaGateway::run(const QuoteSource& quote) {
    const auto& spec = request_.spec;
    InstrumentRegistry registry;
    const auto loss = request_.max_daily_loss;
    if (registry.add(spec) != instrument || spec.venue != Venue::Alpaca ||
        spec.asset_class != AssetClass::Equity || spec.session != SessionType::ExchangeSessions ||
        spec.quote_asset != "USD" || !alpaca::detail::valid_symbol(spec.symbol) ||
        !is_valid_order_quantity(spec, one) || !is_valid_price(spec, request_.limit) ||
        !loss.is_positive() || loss > *Amount::from_units(500) || !quote || !stop_)
        return Failure{PaperError::Configuration};
    start_ = clock_.now();
    if (stop_())
        return Failure{PaperError::Interrupted};
    if (start_ < request_.session.open || start_ >= request_.session.close)
        return Failure{PaperError::Market};
    const auto before = account(read("/v2/account"));
    const auto cost = notional(request_.limit, one, RoundingMode::Up);
    // No credit for intraday gains. Reserve even a total loss of the share.
    if (!before || !cost || before->cash != before->equity || before->power < *cost ||
        before->cash < *cost || *cost > loss ||
        before->equity.raw() - before->previous.raw() < cost->raw() - loss.raw() ||
        !empty_list(read("/v2/orders?status=open")) || !empty_list(read("/v2/positions")))
        return Failure{PaperError::Account};
    const AdmissionLimits limits{one, loss,    one, *Amount::from_units(500), loss, {}, 100,
                                 1,   max_age, 5s};
    OrderManager manager{registry, clock_, limits, {{"USD", before->cash}}, request_.journal, this};
    manager_ = &manager;
    client_ = std::format("hte-{}-1", to_unix_nanos(start_));
    if (!manager.record(clock_.now(), "paper-client " + client_))
        return Failure{PaperError::Journal};
    if (stop_())
        return Failure{PaperError::Interrupted};
    const auto mark = quote();
    if (stop_())
        return Failure{PaperError::Interrupted};
    if (!mark || mark->header.instrument != instrument ||
        mark->header.exchange_time > mark->header.receive_time ||
        mark->header.receive_time < start_)
        return Failure{PaperError::Market};
    market_time_ = mark->header.exchange_time;
    if (!fresh(clock_.now()))
        return Failure{PaperError::Market};
    manager.set_account_trusted(true);
    manager.update_market(*mark, TradingStatus::Trading);
    const auto id = manager.submit({instrument, Side::Buy, OrderType::Limit,
                                    TimeInForce::GoodTillCancel, request_.limit, one});
    if (!id)
        return Failure{manager.fault() ? PaperError::Journal : PaperError::Risk};
    manager.kill();
    if (!sent_)
        return Failure{stop_() ? PaperError::Interrupted : PaperError::Market};
    const auto* order = manager.find(*id);
    // Only read retries. Never infer absence from a 404 or cancellation from a 204.
    for (int i = 0; i < 4 && !is_terminal(order->state()); ++i) {
        if (!manager.reconcile(*id))
            break;
    }
    if (manager.fault() || manager.has_report_gap() || !is_terminal(order->state()))
        return Failure{PaperError::Unresolved};
    const auto& position = manager.portfolio().position(instrument);
    const auto after = account(read("/v2/account"));
    if (!after || before->id != after->id || before->previous != after->previous ||
        after->cash != manager.portfolio().cash("USD") ||
        (position.quantity.is_zero() && after->equity != after->cash) ||
        !positions_match(read("/v2/positions"), spec.symbol, position) ||
        !empty_list(read("/v2/orders?status=open")))
        return Failure{PaperError::Mismatch};
    const auto change = after->equity - after->previous;
    if (!manager.record(clock_.now(), std::format("paper-reconciled {} {} {}", after->cash.raw(),
                                                  position.quantity.raw(), change.raw())))
        return Failure{PaperError::Unresolved};
    return Receipt{order->state(), after->cash, position.quantity, change};
}

void AlpacaGateway::acknowledge(ClientOrderId id, const Snapshot& order) {
    if (!venue_.empty())
        return;
    venue_ = order.uuid;
    if (!manager_->record(clock_.now(), "paper-venue " + venue_))
        return;
    emit({ReportAck{id, ++sequence_, id.value()}, order.submitted, clock_.now()});
}

void AlpacaGateway::submit(GatewayKey, ClientOrderId id, const OrderIntent& intent) {
    const auto body = std::format(
        R"({{"symbol":"{}","qty":"1","side":"buy","type":"limit","time_in_force":"gtc","extended_hours":false,"limit_price":"{}","client_order_id":"{}"}})",
        request_.spec.symbol, hte::to_string(intent.price), client_);
    if (sent_ || stop_() || !fresh(clock_.now()))
        return;
    const auto allow_write = [this] {
        if (sent_ || stop_() || !fresh(clock_.now()))
            return false;
        sent_ = true;
        return true;
    };
    last_snapshot_ = snapshot(transport_.send(Method::Submit, "/v2/orders", body, allow_write),
                              request_, client_);
    if (sent_ && last_snapshot_ && last_snapshot_->submitted >= start_ &&
        (last_snapshot_->state == OrderState::Open ||
         last_snapshot_->state == OrderState::PartiallyFilled))
        acknowledge(id, *last_snapshot_);
}

void AlpacaGateway::cancel(GatewayKey, ClientOrderId) {
    if (venue_.empty() || cancel_sent_)
        return;
    cancel_sent_ = true;
    (void)transport_.send(Method::Cancel, "/v2/orders/" + venue_, {});
}

void AlpacaGateway::request_status(GatewayKey, ClientOrderId id, std::uint64_t,
                                   std::uint64_t query) {
    const auto order = snapshot(read("/v2/orders:by_client_order_id?client_order_id=" + client_),
                                request_, client_);
    if (!order || order->submitted < start_ || (!venue_.empty() && venue_ != order->uuid))
        return;
    if (last_snapshot_ &&
        (last_snapshot_->uuid != order->uuid || last_snapshot_->submitted != order->submitted ||
         last_snapshot_->updated > order->updated ||
         (is_terminal(last_snapshot_->state) &&
          (last_snapshot_->state != order->state || last_snapshot_->fill != order->fill ||
           last_snapshot_->filled_at != order->filled_at))))
        return;
    const auto state = order->state;
    if (last_snapshot_ &&
        (last_snapshot_->state == OrderState::PartiallyFilled ||
         (last_snapshot_->state == OrderState::PendingCancel && state == OrderState::Open)))
        return;
    // Pin identity and time even when the first usable reply comes from
    // lookup. A partial execution requires manual accounting review.
    last_snapshot_ = order;
    if (state == OrderState::PendingCancel || state == OrderState::PartiallyFilled)
        return;
    if (state == OrderState::Rejected) {
        if (!venue_.empty() || !manager_->record(clock_.now(), "paper-venue " + order->uuid))
            return;
        emit({ReportReject{id, ++sequence_, RejectReason::VenueRejected}, order->updated,
              clock_.now()});
    } else {
        acknowledge(id, *order);
        if (state == OrderState::Filled) {
            emit({ReportFill{id, ++sequence_, order->fill, one, {}, Liquidity::Unknown},
                  order->filled_at, clock_.now()});
        } else if (state == OrderState::Canceled) {
            emit({ReportCanceled{id, ++sequence_, one, CancelReason::VenueCanceled}, order->updated,
                  clock_.now()});
        }
    }
    // A working snapshot after DELETE cannot prove the cancellation failed.
    // Keep the pending request uncertain and continue read-only polling.
    if (state == OrderState::Open && cancel_sent_)
        return;
    emit({ReportStatus{id, ++sequence_,
                       is_terminal(state) ? VenueOrderStatus::Done : VenueOrderStatus::Working,
                       state == OrderState::Filled ? one : Quantity{},
                       state == OrderState::Open ? one : Quantity{}, request_.limit, query},
          order->updated, clock_.now()});
}

std::expected<Receipt, PaperError> buy_once(const Purchase& request, const Clock& clock,
                                            Transport& transport, const QuoteSource& quote,
                                            const StopRequested& stop) {
    return AlpacaGateway{request, clock, transport, stop}.run(quote);
}
}  // namespace hte::paper
