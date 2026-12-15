#pragma once

#include <deque>
#include <expected>
#include <map>
#include <vector>

#include "hte/core/clock.hpp"
#include "hte/market/instrument_registry.hpp"
#include "hte/oms/execution_gateway.hpp"

namespace hte::oms {

enum class Delivery : std::uint8_t { Normal, Lost, Duplicate };
enum class RequestOutcome : std::uint8_t { Process, Reject, Lost };
enum class SimulationError : std::uint8_t { NoRequest, NotWorking, InvalidFill };

/// Single engine thread. FIFO venue with explicit execution inputs. No
/// transport, matching, implicit liquidity or credentials. Requests can
/// only enter through the owning manager. Fills may race queued commands.
class SimulatedGateway final : public ExecutionGateway {
public:
    [[nodiscard]] std::size_t pending() const noexcept { return requests_.size(); }
    [[nodiscard]] std::size_t accepted() const noexcept { return orders_.size(); }
    [[nodiscard]] std::expected<void, SimulationError> process_next(
        RequestOutcome outcome = RequestOutcome::Process, Delivery delivery = Delivery::Normal);
    [[nodiscard]] std::expected<void, SimulationError> fill(ClientOrderId id, Price price,
                                                            Quantity quantity, Amount fee = {},
                                                            Delivery delivery = Delivery::Normal,
                                                            Liquidity liquidity = Liquidity::Maker);
    [[nodiscard]] std::expected<void, SimulationError> expire(ClientOrderId id,
                                                              Delivery delivery = Delivery::Normal);

private:
    friend class OrderManager;
    SimulatedGateway(const Clock& clock, const InstrumentRegistry& registry, Amount fee_limit)
        : clock_{clock}, registry_{registry}, fee_limit_{fee_limit} {}

    struct Submit {
        OrderIntent intent;
    };
    struct Cancel {};
    struct Replace {
        Price price;
        Quantity leaves;
        Quantity expected_filled;
    };
    struct Query {
        std::uint64_t after;
        std::uint64_t query_id;
    };
    struct Request {
        ClientOrderId id;
        std::variant<Submit, Cancel, Replace, Query> body;
    };
    struct WorkingOrder {
        OrderIntent intent;
        Quantity filled;
        Quantity leaves;
    };

    void submit(GatewayKey, ClientOrderId id, const OrderIntent& intent) override;
    void cancel(GatewayKey, ClientOrderId id) override;
    void replace(GatewayKey, ClientOrderId id, Price price, Quantity leaves,
                 Quantity expected_filled) override;
    void request_status(GatewayKey, ClientOrderId id, std::uint64_t after,
                        std::uint64_t query_id) override;
    // Independent simulator heartbeat detects even a lost final report.
    [[nodiscard]] std::uint64_t last_execution() const noexcept override { return history_.size(); }
    void publish(ReportBody body, Delivery delivery);
    const Clock& clock_;
    const InstrumentRegistry& registry_;
    const Amount fee_limit_;
    std::deque<Request> requests_;
    std::map<ClientOrderId, WorkingOrder> orders_;
    std::vector<ExecutionReport> history_;
};
}  // namespace hte::oms
