#pragma once

#include <expected>
#include <istream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "hte/events/market_events.hpp"
#include "hte/market/instrument.hpp"

namespace hte::alpaca {

enum class Error : std::uint8_t {
    Configuration,
    Calendar,
    Closed,
    Malformed,
    Symbol,
    InvalidValue,
    Time,
    Protocol,
    Venue,
    Pagination
};
[[nodiscard]] std::string_view to_string(Error error) noexcept;
enum class Mode : std::uint8_t { Quotes, Bars, Stream };
struct Session {
    Timestamp open;
    Timestamp close;
};

/// One requested regular US session. An empty calendar means no trading.
[[nodiscard]] std::expected<std::string, Error> calendar_target(std::string_view market,
                                                                std::string_view date);
[[nodiscard]] std::expected<Session, Error> parse_calendar(std::string_view json,
                                                           std::string_view market,
                                                           std::string_view date);

struct Batch {
    std::vector<MarketEvent> events;
    std::optional<std::string> next_page;
};

/// Single-thread, single equity, one calendar session per instance. A malformed
/// page/frame permanently faults the feed. Discard it on transport loss.
class Feed {
public:
    [[nodiscard]] static std::expected<Feed, Error> create(
        Instrument instrument, Session session, Mode mode, Quantity round_lot,
        std::istream* historical_halts = nullptr);
    [[nodiscard]] std::string target() const;
    [[nodiscard]] std::string subscription() const;
    [[nodiscard]] std::expected<Batch, Error> page(std::string_view json);
    [[nodiscard]] std::expected<Batch, Error> message(std::string_view json, Timestamp receive);
    [[nodiscard]] bool authenticated() const noexcept;
    [[nodiscard]] bool subscribed() const noexcept;
    [[nodiscard]] InstrumentStatusEvent close_event() const noexcept;

private:
    enum class State : std::uint8_t { Initial, Connected, Authenticated, Ready, Finished, Failed };
    Feed(Instrument instrument, Session session, Mode mode, Quantity round_lot);
    [[nodiscard]] std::expected<void, Error> append(Batch& batch, const MarketEvent& event);
    [[nodiscard]] std::expected<void, Error> apply_halts(Batch& batch, Timestamp through);
    [[nodiscard]] std::expected<Batch, Error> parse(std::string_view json,
                                                    std::optional<Timestamp> receive);

    Instrument instrument_;
    Session session_;
    Mode mode_;
    Quantity round_lot_;
    State state_{State::Initial};
    bool halted_{};
    bool opened_{};
    std::optional<Timestamp> last_quote_;
    std::optional<Timestamp> last_bar_;
    std::optional<Timestamp> last_status_;
    std::optional<Timestamp> last_receive_;
    std::vector<InstrumentStatusEvent> schedule_;
    std::size_t next_status_{};
    std::string token_;
    std::vector<std::string> seen_tokens_;
};
}  // namespace hte::alpaca
