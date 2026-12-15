#pragma once

#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

#include "hte/events/event_loop.hpp"
#include "hte/oms/order_manager.hpp"

namespace hte::backtest {

enum class Feed : std::uint8_t { Book, Quote, Bar };

struct Config {
    InstrumentId instrument;
    Feed feed{Feed::Book};
    Amount initial_cash;
    oms::AdmissionLimits limits;
    Duration report_latency{};
    std::uint32_t fee_bps{};
    std::uint32_t slippage_ticks{};
    Quantity queue_ahead;  // competing volume with priority at the touch
    // Earlier observations prime the strategy only. No submissions or marks.
    Timestamp measure_from{Timestamp::min()};
    InstrumentId reference{};  // optional read-only continuous L2 instrument
};

struct View {
    Timestamp now;
    QuoteEvent quote;
    oms::Position position;
    Amount cash;
    std::optional<QuoteEvent> reference{};
    bool warming_up{};
    bool discontinuity{};  // reset or unavailable market since the prior view
};

/// Called once per actionable observation on the replay thread. The only
/// order path is the returned intent, checked by the session's private OMS.
using Strategy = std::function<std::optional<oms::OrderIntent>(const View&)>;

enum class Error : std::uint8_t {
    InvalidConfig,
    InvalidTime,
    InvalidMarket,
    IncompleteInput,
    NoMarket,
    Journal,
    Execution,
    Overflow
};

[[nodiscard]] std::string_view to_string(Error error) noexcept;

struct Report {
    std::uint64_t observations{};
    std::uint64_t submitted{};
    std::uint64_t rejected{};
    std::uint64_t fills{};
    std::uint64_t expirations{};
    Timestamp last_mark{};
    Price bid;
    Quantity position;
    Amount cash;
    Amount realized;
    Amount unrealized;
    Amount fees;
    Amount net_pnl;
    Amount turnover;
    Amount exposure;
    Amount peak_exposure;
    Amount max_drawdown;
    std::optional<double> sharpe;
    std::optional<double> sortino;
    std::optional<Amount> buy_hold_pnl;
    [[nodiscard]] std::string format() const;
};

/// Single-instrument, single UTC day, offline replay. Owns all mutable
/// session state for the duration of the call. The journal must be new.
/// File-backed sources must flag any data loss through incomplete().
[[nodiscard]] std::expected<Report, Error> run(EventSource& source,
                                               const InstrumentRegistry& registry,
                                               const Config& config,
                                               const std::filesystem::path& journal,
                                               const Strategy& strategy);

}  // namespace hte::backtest
