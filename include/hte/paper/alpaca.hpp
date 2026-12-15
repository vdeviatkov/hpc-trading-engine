#pragma once

#include "hte/adapters/alpaca/market_data.hpp"
#include "hte/net/https_client.hpp"
#include "hte/oms/order_manager.hpp"

namespace hte::paper {

/// The production implementation is final, private and fixed to the paper
/// origin. Only the OMS-bound gateway can invoke the transport.
class Transport {
public:
    virtual ~Transport() = default;

protected:
    enum class Method { Read, Submit, Cancel };

private:
    friend class AlpacaGateway;
    virtual net::HttpResponse send(Method method, const std::string& target,
                                   const std::string& body,
                                   const std::function<bool()>& allow_write = {}) = 0;
};

struct Purchase {
    InstrumentSpec spec;
    alpaca::Session session;
    Price limit;
    Amount max_daily_loss;
    std::filesystem::path journal;
};

enum class PaperError {
    Configuration,
    Account,
    Market,
    Risk,
    Interrupted,
    Journal,
    Unresolved,
    Mismatch
};
[[nodiscard]] std::string_view to_string(PaperError error) noexcept;

struct Receipt {
    oms::OrderState state;
    Amount cash;
    Quantity position;
    Amount daily_change;
};

/// Single callback thread. Obtain a fresh regular-session quote after
/// preflight. Once handed off, always finish reconciliation even on SIGINT.
using QuoteSource = std::function<std::optional<QuoteEvent>()>;
using StopRequested = std::function<bool()>;
[[nodiscard]] std::expected<Receipt, PaperError> buy_once(const Purchase& request,
                                                          const Clock& clock, Transport& transport,
                                                          const QuoteSource& quote,
                                                          const StopRequested& stop);

}  // namespace hte::paper
