#pragma once

#include "hte/adapters/coinbase/coinbase_feed_handler.hpp"
#include "hte/adapters/coinbase/coinbase_products.hpp"
#include "hte/orderbook/l2_book.hpp"
#include "hte/strategy/policy.hpp"

namespace hte::paper {

enum class Stop {
    Running,
    Operator,
    Disconnect,
    Market,
    Stale,
    Clock,
    Loss,
    Execution,
    Configuration
};
[[nodiscard]] std::string_view to_string(Stop reason) noexcept;

struct Monitor {
    Stop state{Stop::Running};
    std::uint64_t observations{}, submitted{}, rejected{}, fills{}, reconciled{};
    Amount cash{}, pnl{};
    Quantity position{};
};

/// Single callback thread. The clock must outlive the session. Only a local
/// simulator can be reached. Stop is permanent, including after disconnect.
class Coinbase final {
public:
    Coinbase(const coinbase::Product& product, const Clock& clock, Quantity clip, Amount loss,
             const std::filesystem::path& journal);
    [[nodiscard]] const Monitor& monitor() const noexcept { return monitor_; }
    void message(std::string_view frame, Timestamp receive,
                 oms::Delivery fill_delivery = oms::Delivery::Normal);
    void tick();
    void stop(Stop reason = Stop::Operator);

private:
    void apply(const MarketEvent& event);
    bool mark(Price bid);
    bool execute(const oms::OrderIntent& intent, const QuoteEvent& quote, oms::Delivery delivery);
    const Clock& clock_;
    Timestamp start_, previous_;
    InstrumentRegistry registry_;
    std::optional<coinbase::FeedHandler> feed_;
    L2Book book_{InstrumentId{0}};
    strategy::Policy policy_;
    std::optional<backtest::Config> config_;
    std::optional<oms::OrderManager> manager_;
    std::map<std::pair<Side, Price>, Quantity> consumed_;
    Monitor monitor_;
    bool changed_{};
};

}  // namespace hte::paper
