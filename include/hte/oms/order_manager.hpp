#pragma once

#include <deque>
#include <expected>
#include <filesystem>
#include <map>
#include <optional>
#include <vector>

#include "hte/data/event_log.hpp"
#include "hte/oms/portfolio.hpp"
#include "hte/oms/simulated_gateway.hpp"

namespace hte::paper {
class AlpacaGateway;
}

namespace hte::oms {

struct AdmissionLimits {
    Quantity max_order_quantity;
    Amount max_order_notional;
    Quantity max_position;
    Amount max_gross_exposure;  // per quote currency
    Amount max_daily_loss;      // per quote currency, net of fees
    Amount max_fee_per_lot;
    std::uint32_t price_band_bps{};
    std::size_t max_orders_per_second{};
    Duration max_quote_age{};
    Duration request_timeout{};
};

enum class OrderError : std::uint8_t {
    Journal,
    InvalidLimits,
    Killed,
    UntrustedAccount,
    Unreconciled,
    SessionEnded,
    UnknownInstrument,
    UnsupportedOrder,
    InvalidQuantity,
    InvalidPrice,
    BelowMinimum,
    MarketUnavailable,
    StaleQuote,
    PriceBand,
    QuantityLimit,
    NotionalLimit,
    PositionLimit,
    ExposureLimit,
    InsufficientCash,
    InsufficientPosition,
    DailyLoss,
    RateLimit,
    Overflow,
    UnknownOrder,
    InvalidState,
    InvalidReport,
    Accounting
};

struct ManagedOrder {
    ClientOrderId id;
    OrderIntent original;
    Price price;
    Quantity leaves;
    Quantity filled;
    std::uint64_t venue_order_id{};
    OrderState phase{OrderState::PendingNew};
    Timestamp requested_at{};
    Price replacement_price{};
    Quantity replacement_leaves{};
    bool uncertain{};
    std::uint64_t query_id{};
    bool kill_cancel_sent{};

    [[nodiscard]] OrderState state() const noexcept {
        return uncertain ? OrderState::Unknown : phase;
    }
};

/// Single engine thread, one UTC trading day, initially flat. Clock and
/// immutable registry must outlive the manager. Normally owns its simulator,
/// portfolio and journal. A fault is sticky for the entire session.
class OrderManager final {
public:
    OrderManager(const InstrumentRegistry& registry, const Clock& clock, AdmissionLimits limits,
                 const std::map<std::string, Amount>& initial_cash,
                 const std::filesystem::path& journal);
    [[nodiscard]] std::optional<OrderError> fault() const noexcept { return fault_; }
    [[nodiscard]] const ManagedOrder* find(ClientOrderId id) const noexcept;
    [[nodiscard]] const Portfolio& portfolio() const noexcept { return portfolio_; }
    [[nodiscard]] SimulatedGateway& simulator() noexcept { return simulator_; }

    /// Publish a trusted snapshot with current trading status, or invalidate
    /// it on a gap, halt, disconnect or session close.
    void update_market(const QuoteEvent& quote, TradingStatus status);
    void invalidate(InstrumentId id);
    void set_account_trusted(bool trusted) noexcept { account_trusted_ = trusted; }
    /// Latch admission off and request cancellation once per working order,
    /// including requests confirmed working later. Continue pumping reports.
    void kill();
    [[nodiscard]] bool has_report_gap() const noexcept {
        return last_exec_ != gateway_.last_execution();
    }
    /// Mark timed-out requests unknown. Also run at every risk check.
    void poll() { poll(clock_.now()); }

    [[nodiscard]] std::expected<ClientOrderId, OrderError> submit(const OrderIntent& intent);
    [[nodiscard]] std::expected<void, OrderError> replace(ClientOrderId id, Price price,
                                                          Quantity leaves);
    [[nodiscard]] std::expected<void, OrderError> cancel(ClientOrderId id);
    /// Query status with ordered execution replay. Never retransmits a mutation.
    [[nodiscard]] std::expected<void, OrderError> reconcile(ClientOrderId id);

private:
    // Only the single-order paper session can bind an external gateway.
    friend class hte::paper::AlpacaGateway;
    OrderManager(const InstrumentRegistry& registry, const Clock& clock, AdmissionLimits limits,
                 const std::map<std::string, Amount>& initial_cash,
                 const std::filesystem::path& journal, ExecutionGateway* paper);
    [[nodiscard]] std::expected<void, OrderError> check(Timestamp now, const OrderIntent& intent,
                                                        ClientOrderId replacing = {});
    [[nodiscard]] std::expected<void, OrderError> check_exposure(const OrderIntent& intent,
                                                                 ClientOrderId replacing,
                                                                 Timestamp now) const;
    [[nodiscard]] bool record(Timestamp time, std::string_view text);
    void poll(Timestamp now);
    void cancel_on_kill(ManagedOrder& order);
    void receive(const ExecutionReport& report);
    [[nodiscard]] bool apply(ManagedOrder& order, const ReportBody& body);
    [[nodiscard]] bool writable(const ManagedOrder& order) const noexcept;

    const Clock& clock_;
    const AdmissionLimits limits_;
    const Timestamp start_;
    Portfolio portfolio_;
    SimulatedGateway simulator_;
    ExecutionGateway& gateway_;
    std::optional<EventLogWriter> journal_;
    std::optional<OrderError> fault_;
    std::map<ClientOrderId, ManagedOrder> orders_;
    std::vector<std::optional<QuoteEvent>> quotes_;
    std::deque<Timestamp> admissions_;
    std::uint64_t last_exec_{};

    bool killed_{};
    bool account_trusted_{};
};
}  // namespace hte::oms
