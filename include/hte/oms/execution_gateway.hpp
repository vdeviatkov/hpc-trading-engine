#pragma once

#include <functional>
#include <utility>

#include "hte/oms/types.hpp"

namespace hte::oms {

class OrderManager;

/// Access token for gateway requests. Only OrderManager can construct it,
/// so code that bypasses the OMS (and with it pre-trade risk) to call a
/// gateway directly does not compile.
class GatewayKey {
    friend class OrderManager;
    GatewayKey() = default;
    GatewayKey(const GatewayKey&) = delete;
};

/// Connection to a venue (simulated, paper or live). Requests are
/// asynchronous: returning from submit() means only that the request was
/// handed to the transport, not that the venue accepted it. Outcomes arrive
/// later as ExecutionReports through the report sink.
class ExecutionGateway {
public:
    using ReportSink = std::function<void(const ExecutionReport&)>;

    ExecutionGateway() = default;
    ExecutionGateway(const ExecutionGateway&) = delete;
    ExecutionGateway& operator=(const ExecutionGateway&) = delete;
    ExecutionGateway(ExecutionGateway&&) = delete;
    ExecutionGateway& operator=(ExecutionGateway&&) = delete;
    virtual ~ExecutionGateway() = default;

private:
    friend class OrderManager;
    /// Set once by the OrderManager that owns the connection.
    void set_report_sink(ReportSink sink) { sink_ = std::move(sink); }

    virtual void submit(GatewayKey key, ClientOrderId id, const OrderIntent& intent) = 0;
    virtual void cancel(GatewayKey key, ClientOrderId id) = 0;
    /// New limit price and new remaining (leaves) quantity.
    virtual void replace(GatewayKey key, ClientOrderId id, Price price, Quantity leaves,
                         Quantity expected_filled) = 0;
    /// Asks the venue for the order's current status (answered by ReportStatus).
    virtual void request_status(GatewayKey key, ClientOrderId id, std::uint64_t after,
                                std::uint64_t query_id) = 0;

protected:
    void emit(const ExecutionReport& report) const {
        if (sink_) {
            sink_(report);
        }
    }

private:
    ReportSink sink_;
};

}  // namespace hte::oms
