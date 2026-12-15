#include "hte/adapters/alpaca/market_data.hpp"

#include <algorithm>
#include <chrono>
#include <format>
#include <sstream>
#include <utility>

#include "hte/core/decimal.hpp"

#include <simdjson.h>

namespace hte::alpaca {
namespace {
using namespace std::chrono_literals;
namespace json = simdjson::ondemand;
using Failure = std::unexpected<Error>;

// On-demand field lookups alone can skip syntax errors in unused fields
// and select one of two conflicting keys. Validate the whole envelope first.
// No numeric value from this pass is used for normalization.
bool unique_keys(simdjson::dom::element value, unsigned depth = 0) {
    if (depth > 16) {
        return false;
    }
    if (value.is_object()) {
        std::vector<std::string_view> names;
        for (auto field : value.get_object()) {
            if (std::ranges::find(names, field.key) != names.end() ||
                !unique_keys(field.value, depth + 1)) {
                return false;
            }
            names.push_back(field.key);
        }
    } else if (value.is_array()) {
        for (auto item : value.get_array()) {
            if (!unique_keys(item, depth + 1)) {
                return false;
            }
        }
    }
    return true;
}

bool valid_envelope(const simdjson::padded_string& input) {
    simdjson::dom::parser parser;
    simdjson::dom::element root;
    return !parser.parse(input).get(root) && unique_keys(root);
}

std::optional<Timestamp> timestamp(std::string_view value) {
    // Restrict the external input before conversion to signed epoch nanoseconds.
    if (value.size() < 20 || value.substr(0, 4) < "1970" || value.substr(0, 4) > "2199") {
        return {};
    }
    const auto parsed = parse_rfc3339(value);
    return parsed ? std::optional{*parsed} : std::nullopt;
}

bool valid_day(std::string_view date) {
    return date.size() == 10 && timestamp(std::string{date} + "T00:00:00Z").has_value();
}

bool valid_symbol(std::string_view symbol) {
    return !symbol.empty() && symbol.front() >= 'A' && symbol.front() <= 'Z' &&
           std::ranges::all_of(symbol, [](char c) {
               return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-';
           });
}

std::string encode(std::string_view token) {
    std::string result;
    for (char ch : token) {
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
            ch == '-' || ch == '.' || ch == '_' || ch == '~') {
            result.push_back(ch);
        } else {
            result += std::format("%{:02X}", static_cast<unsigned char>(ch));
        }
    }
    return result;
}

std::string_view string_field(json::object& row, std::string_view key) {
    std::string_view text;
    if (row[key].get_string().get(text)) {
        return {};
    }
    return text;
}

// Never materialize a venue decimal as binary floating point.
std::optional<Price> price_field(json::object& row, std::string_view key) {
    std::string_view text;
    if (row[key].raw_json_token().get(text)) {
        return {};
    }
    text = text.substr(0, text.find_last_not_of(" \t\n\r") + 1);
    if (text.empty() || text.front() < '0' || text.front() > '9' ||
        (text.size() > 1 && text[0] == '0' && text[1] >= '0' && text[1] <= '9')) {
        return {};
    }
    auto result = parse_fixed<Price>(text);
    return result ? std::optional{*result} : std::nullopt;
}

std::optional<Quantity> size_field(json::object& row, std::string_view key, Quantity unit) {
    std::int64_t size{};
    if (row[key].get_int64().get(size) || size < 0 || (key != "v" && size > UINT32_MAX)) {
        return {};
    }
    const auto scaled = unit.checked_mul(size);
    return scaled ? std::optional{*scaled} : std::nullopt;
}

std::expected<MarketEvent, Error> decode(json::object& row, InstrumentId id, std::string_view type,
                                         std::optional<Timestamp> receive, Quantity round_lot) {
    const auto time = timestamp(string_field(row, "t"));
    if (!time || (receive && *time > *receive)) {
        return Failure{Error::Time};
    }
    EventHeader h{id, *time, receive.value_or(*time), 0};
    if (type == "s") {
        const auto tape = string_field(row, "z");
        const auto code = string_field(row, "sc");
        if (code.empty() || tape.empty()) {
            return Failure{Error::Malformed};
        }
        // CTA indications and imbalance notices do not change the trading state.
        if ((tape == "A" || tape == "B") && code.size() == 1 &&
            std::string_view{"56789ACD"}.contains(code)) {
            return InstrumentStatusEvent{h, TradingStatus::Unknown};
        }
        // Only explicit trading resumptions lift a halt. Quotation resumption,
        // regulatory pauses and unrecognized codes keep the instrument blocked.
        const bool resume = ((tape == "A" || tape == "B") && code == "3") ||
                            ((tape == "C" || tape == "O") && code == "T");
        return InstrumentStatusEvent{h, resume ? TradingStatus::Trading : TradingStatus::Halted};
    }
    constexpr auto share = Quantity::from_raw(kFixedPointScale);
    if (type == "q") {
        // The REST contract changed on 2025-11-03. The WebSocket schema
        // specifies round lots separately, independent of the order increment.
        constexpr Timestamp shares_from{std::chrono::sys_days{std::chrono::year{2025} / 11 / 3}};
        const auto unit = receive || *time < shares_from ? round_lot : share;
        const auto bid = price_field(row, "bp");
        const auto ask = price_field(row, "ap");
        const auto bs = size_field(row, "bs", unit);
        const auto as = size_field(row, "as", unit);
        if (!bid || !ask || !bs || !as || bid->is_zero() != bs->is_zero() ||
            ask->is_zero() != as->is_zero()) {
            return Failure{Error::InvalidValue};
        }
        return QuoteEvent{h, *bid, *bs, *ask, *as};
    }
    if (type != "b") {
        return Failure{Error::Protocol};
    }
    const auto o = price_field(row, "o");
    const auto high = price_field(row, "h");
    const auto low = price_field(row, "l");
    const auto close = price_field(row, "c");
    const auto volume = size_field(row, "v", share);
    if (!o || !high || !low || !close || !volume || !low->is_positive() ||
        *low > std::min(*o, *close) || *high < std::max(*o, *close)) {
        return Failure{Error::InvalidValue};
    }
    const auto end = *time + 1min;
    if (std::chrono::floor<std::chrono::minutes>(*time) != *time || (receive && *receive < end)) {
        return Failure{Error::Time};
    }
    h.receive_time = receive.value_or(end);
    return BarEvent{h, 1min, *o, *high, *low, *close, *volume};
}

bool subscribed_to(json::object& row, std::string_view key, std::string_view symbol) {
    json::array values;
    if (row[key].get_array().get(values)) {
        return false;
    }
    bool matched = false;
    for (auto item : values) {
        std::string_view value;
        if (matched || item.get_string().get(value) || value != symbol) {
            return false;
        }
        matched = true;
    }
    return matched;
}
}  // namespace

std::string_view to_string(Error error) noexcept {
    switch (error) {
        case Error::Configuration:
            return "invalid reference data or configuration";
        case Error::Calendar:
            return "untrusted market calendar";
        case Error::Closed:
            return "no core session on requested date";
        case Error::Malformed:
            return "malformed response";
        case Error::Symbol:
            return "unexpected symbol";
        case Error::InvalidValue:
            return "invalid market value";
        case Error::Time:
            return "invalid or regressing timestamp";
        case Error::Protocol:
            return "unexpected protocol state";
        case Error::Venue:
            return "venue rejected request";
        case Error::Pagination:
            return "invalid or repeated page token";
    }
    return "unknown";
}

std::expected<std::string, Error> calendar_target(std::string_view market, std::string_view date) {
    if ((market != "NYSE" && market != "NASDAQ") || !valid_day(date)) {
        return Failure{Error::Configuration};
    }
    return std::format("/v3/calendar/{}?start={}&end={}&timezone=UTC", market, date, date);
}

std::expected<Session, Error> parse_calendar(std::string_view body, std::string_view market,
                                             std::string_view date) {
    if (!calendar_target(market, date)) {
        return Failure{Error::Configuration};
    }
    simdjson::dom::parser parser;
    simdjson::dom::element root;
    simdjson::dom::array days;
    std::string_view name;
    if (parser.parse(body.data(), body.size()).get(root) || !unique_keys(root) ||
        root["market"]["acronym"].get_string().get(name) || name != market ||
        root["calendar"].get_array().get(days) || days.size() > 1) {
        return Failure{Error::Calendar};
    }
    if (days.size() == 0) {
        return Failure{Error::Closed};
    }
    const auto day = *days.begin();
    std::string_view label, begin, end;
    if (day["date"].get_string().get(label) || label != date ||
        day["core_start"].get_string().get(begin) || day["core_end"].get_string().get(end)) {
        return Failure{Error::Calendar};
    }
    const auto open = timestamp(begin);
    const auto close = timestamp(end);
    if (!open || !close || *open >= *close || format_rfc3339(*open).substr(0, 10) != date ||
        format_rfc3339(*close).substr(0, 10) != date) {
        return Failure{Error::Calendar};
    }
    return Session{*open, *close};
}

Feed::Feed(Instrument instrument, Session session, Mode mode, Quantity lot)
    : instrument_{std::move(instrument)}, session_{session}, mode_{mode}, round_lot_{lot} {}

std::expected<Feed, Error> Feed::create(Instrument instrument, Session session, Mode mode,
                                        Quantity lot, std::istream* historical_halts) {
    const auto& spec = instrument.spec;
    if (!instrument.id.is_valid() || !validate(spec) || spec.venue != Venue::Alpaca ||
        spec.asset_class != AssetClass::Equity || spec.session != SessionType::ExchangeSessions ||
        spec.quote_asset != "USD" || !valid_symbol(spec.symbol) || !lot.is_positive() ||
        lot.raw() % kFixedPointScale != 0 || session.open >= session.close || mode > Mode::Stream ||
        std::chrono::floor<std::chrono::days>(session.open) !=
            std::chrono::floor<std::chrono::days>(session.close)) {
        return Failure{Error::Configuration};
    }
    Feed feed{std::move(instrument), session, mode, lot};
    if (!historical_halts) {
        return feed;
    }
    if (mode == Mode::Stream) {
        return Failure{Error::Configuration};
    }
    // Local input, one independently verified [halt, resume) per line.
    // Only inject these transitions as simulated receive time reaches them.
    auto previous = session.open;
    for (std::string line; std::getline(*historical_halts, line);) {
        std::istringstream fields{line};
        std::string symbol, begin, end, extra;
        if (!(fields >> symbol >> begin >> end) || fields >> extra ||
            symbol != feed.instrument_.spec.symbol) {
            return Failure{Error::Configuration};
        }
        const auto halt = timestamp(begin);
        const auto resume = timestamp(end);
        if (!halt || !resume || *halt < previous || *halt >= *resume || *resume > session.close) {
            return Failure{Error::Configuration};
        }
        const auto id = feed.instrument_.id;
        feed.schedule_.push_back({{id, *halt, *halt, 0}, TradingStatus::Halted});
        if (*resume < session.close) {
            feed.schedule_.push_back({{id, *resume, *resume, 0}, TradingStatus::Trading});
        }
        previous = *resume;
    }
    if (!historical_halts->eof() || historical_halts->bad() || feed.schedule_.empty()) {
        return Failure{Error::Configuration};
    }
    return feed;
}

std::string Feed::target() const {
    if (mode_ == Mode::Stream) {
        return "/v2/iex";
    }
    auto result =
        std::format("/v2/stocks/{}/{}?feed=iex&sort=asc&asof=-&start={}&end={}",
                    instrument_.spec.symbol, mode_ == Mode::Bars ? "bars" : "quotes",
                    encode(format_rfc3339(session_.open)), encode(format_rfc3339(session_.close)));
    if (mode_ == Mode::Bars) {
        result += "&timeframe=1Min&adjustment=raw";
    }
    if (!token_.empty()) {
        result += "&page_token=" + encode(token_);
    }
    return result;
}

std::string Feed::subscription() const {
    return std::format(
        R"({{"action":"subscribe","quotes":["{0}"],"bars":["{0}"],"statuses":["{0}"]}})",
        instrument_.spec.symbol);
}

bool Feed::authenticated() const noexcept {
    return state_ == State::Authenticated || subscribed();
}
bool Feed::subscribed() const noexcept {
    return state_ == State::Ready;
}
InstrumentStatusEvent Feed::close_event() const noexcept {
    return {{instrument_.id, session_.close, session_.close, 0}, TradingStatus::Closed};
}

std::expected<void, Error> Feed::apply_halts(Batch& batch, Timestamp through) {
    while (next_status_ < schedule_.size() &&
           schedule_[next_status_].header.receive_time <= through) {
        if (auto result = append(batch, schedule_[next_status_++]); !result) {
            return result;
        }
    }
    return {};
}

std::expected<void, Error> Feed::append(Batch& batch, const MarketEvent& event) {
    const auto& h = header_of(event);
    if (last_receive_ && h.receive_time < *last_receive_) {
        return Failure{Error::Time};
    }
    last_receive_ = h.receive_time;
    const bool core = h.receive_time >= session_.open && h.receive_time < session_.close;
    if (const auto* status = std::get_if<InstrumentStatusEvent>(&event)) {
        if (status->status == TradingStatus::Unknown) {
            return {};
        }
        if (last_status_ && h.exchange_time < *last_status_) {
            return Failure{Error::Time};
        }
        last_status_ = h.exchange_time;
        halted_ = status->status != TradingStatus::Trading;
        if (core) {
            batch.events.push_back(*status);
            opened_ = !halted_;
        }
        return {};
    }
    const bool bar = std::holds_alternative<BarEvent>(event);
    auto& last = bar ? last_bar_ : last_quote_;
    if (last && (h.exchange_time < *last || (bar && h.exchange_time == *last))) {
        return Failure{Error::Time};
    }
    last = h.exchange_time;
    // Both the observation and its availability must be in the regular
    // session. Never let a late pre-halt observation through after a resume.
    if (!core || halted_ || h.exchange_time < session_.open || h.exchange_time >= session_.close ||
        (last_status_ && h.exchange_time < *last_status_)) {
        return {};
    }
    if (!opened_) {
        batch.events.emplace_back(InstrumentStatusEvent{
            {h.instrument, session_.open, h.receive_time, 0}, TradingStatus::Trading});
        opened_ = true;
    }
    batch.events.push_back(event);
    return {};
}

std::expected<Batch, Error> Feed::page(std::string_view body) {
    if (mode_ == Mode::Stream || state_ != State::Initial) {
        return Failure{Error::Protocol};
    }
    auto result = parse(body, std::nullopt);
    if (!result) {
        state_ = State::Failed;
    }
    return result;
}

std::expected<Batch, Error> Feed::message(std::string_view body, Timestamp receive) {
    if (mode_ != Mode::Stream || state_ == State::Failed) {
        return Failure{Error::Protocol};
    }
    if (last_receive_ && receive < *last_receive_) {
        state_ = State::Failed;
        return Failure{Error::Time};
    }
    last_receive_ = receive;
    auto result = parse(body, receive);
    if (!result) {
        state_ = State::Failed;
    }
    return result;
}

std::expected<Batch, Error> Feed::parse(std::string_view body, std::optional<Timestamp> receive) {
    simdjson::padded_string input{body};
    json::parser parser;
    json::document document;
    if (!valid_envelope(input) || parser.iterate(input).get(document)) {
        return Failure{Error::Malformed};
    }
    json::object root;
    json::array rows;
    Batch batch;
    if (receive) {
        bool empty{};
        if (document.get_array().get(rows) || rows.is_empty().get(empty) || empty) {
            return Failure{Error::Malformed};
        }
    } else {
        if (document.get_object().get(root) ||
            string_field(root, "symbol") != instrument_.spec.symbol) {
            return Failure{Error::Symbol};
        }
        auto currency = root["currency"];
        if (currency.error() != simdjson::NO_SUCH_FIELD) {
            std::string_view unit;
            if (currency.get_string().get(unit) || unit != "USD") {
                return Failure{Error::InvalidValue};
            }
        }
        json::value token;
        bool done{};
        if (root["next_page_token"].get(token) || token.is_null().get(done)) {
            return Failure{Error::Pagination};
        }
        if (!done) {
            std::string_view value;
            if (token.get_string().get(value) || value.empty() ||
                std::ranges::find(seen_tokens_, value) != seen_tokens_.end()) {
                return Failure{Error::Pagination};
            }
            batch.next_page = std::string{value};
        }
        if (root[mode_ == Mode::Bars ? "bars" : "quotes"].get_array().get(rows)) {
            return Failure{Error::Malformed};
        }
    }
    for (auto item : rows) {
        json::object row;
        if (item.get_object().get(row)) {
            return Failure{Error::Malformed};
        }
        std::string_view type = mode_ == Mode::Bars ? "b" : "q";
        if (receive) {
            type = string_field(row, "T");
            if (type == "error") {
                return Failure{Error::Venue};
            }
            if (type == "success") {
                const auto msg = string_field(row, "msg");
                if (state_ == State::Initial && msg == "connected") {
                    state_ = State::Connected;
                } else if (state_ == State::Connected && msg == "authenticated") {
                    state_ = State::Authenticated;
                } else {
                    return Failure{Error::Protocol};
                }
                continue;
            }
            if (type == "subscription") {
                const auto& symbol = instrument_.spec.symbol;
                if (state_ != State::Authenticated || !subscribed_to(row, "quotes", symbol) ||
                    !subscribed_to(row, "bars", symbol) ||
                    !subscribed_to(row, "statuses", symbol)) {
                    return Failure{Error::Protocol};
                }
                state_ = State::Ready;
                continue;
            }
            if (!subscribed()) {
                return Failure{Error::Protocol};
            }
            if (string_field(row, "S") != instrument_.spec.symbol) {
                return Failure{Error::Symbol};
            }
        }
        auto decoded = decode(row, instrument_.id, type, receive, round_lot_);
        if (!decoded) {
            return Failure{decoded.error()};
        }
        if (auto result = apply_halts(batch, header_of(*decoded).receive_time); !result) {
            return Failure{result.error()};
        }
        if (auto result = append(batch, *decoded); !result) {
            return Failure{result.error()};
        }
    }
    if (!receive) {
        if (batch.next_page) {
            token_ = *batch.next_page;
            seen_tokens_.push_back(token_);
        } else {
            if (auto result = apply_halts(batch, session_.close); !result) {
                return Failure{result.error()};
            }
            state_ = State::Finished;
            batch.events.emplace_back(close_event());
        }
    }
    return batch;
}
}  // namespace hte::alpaca
