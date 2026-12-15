#include "hte/backtest/recording.hpp"
#include "hte/core/decimal.hpp"
#include "hte/data/log_event_source.hpp"

#include <nanobind/nanobind.h>
#include <nanobind/stl/filesystem.h>
#include <nanobind/stl/optional.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/string_view.h>
#include <nanobind/stl/vector.h>

namespace nb = nanobind;
namespace hte {
namespace {
using namespace nb::literals;

// Reject bool (a Python int subclass) and implicit numeric coercions at
// exact integer boundaries, including timestamps used to schedule orders.
std::int64_t exact_integer(nb::handle value) {
    if (!PyLong_CheckExact(value.ptr())) {
        throw nb::type_error("expected a Python integer");
    }
    std::int64_t result{};
    if (!nb::try_cast(value, result, false)) {
        throw nb::value_error("integer outside the int64 range");
    }
    return result;
}

// Python exceptions translate expected errors only at the language boundary.
template <class T>
void bind_fixed(nb::module_& module, const char* name) {
    nb::class_<T>(module, name)
        .def_static("parse",
                    [](std::string_view value) {
                        const auto parsed = parse_fixed<T>(value);
                        if (!parsed) {
                            throw nb::value_error(std::string{to_string(parsed.error())}.c_str());
                        }
                        return *parsed;
                    })
        .def_static("from_raw", [](nb::handle value) { return T::from_raw(exact_integer(value)); })
        .def_prop_ro("raw", &T::raw)
        .def("__str__", [](T value) { return to_string(value); })
        .def("__eq__", [](T a, T b) { return a == b; }, nb::is_operator());
}

nb::dict row(const MarketEvent& event, const Instrument& inst, std::uint64_t ordinal) {
    const auto& h = header_of(event);
    const auto& spec = inst.spec;
    nb::dict out;
    out["ordinal"] = ordinal;
    out["instrument_id"] = h.instrument.value();
    out["exchange_ns"] = to_unix_nanos(h.exchange_time);
    out["receive_ns"] = to_unix_nanos(h.receive_time);
    out["venue_sequence"] = h.venue_sequence;
    out["symbol"] = spec.symbol;
    out["venue"] = to_string(spec.venue);
    out["asset_class"] = to_string(spec.asset_class);
    out["base_asset"] = spec.base_asset;
    out["quote_asset"] = spec.quote_asset;
    out["session"] = to_string(spec.session);
    out["tick_raw"] = spec.tick_size.raw();
    out["lot_raw"] = spec.lot_size.raw();
    out["min_quantity_raw"] = spec.min_quantity.raw();
    out["min_notional_raw"] = spec.min_notional.raw();

    std::visit(
        [&](const auto& e) {
            using T = std::decay_t<decltype(e)>;
            if constexpr (std::is_same_v<T, TradeEvent>) {
                out["kind"] = "trade";
                out["price_raw"] = e.price.raw();
                out["quantity_raw"] = e.quantity.raw();
                out["aggressor"] = e.aggressor == AggressorSide::Buy    ? "buy"
                                   : e.aggressor == AggressorSide::Sell ? "sell"
                                                                        : "unknown";
            } else if constexpr (std::is_same_v<T, QuoteEvent>) {
                out["kind"] = "quote";
                out["bid_price_raw"] = e.bid_price.raw();
                out["bid_quantity_raw"] = e.bid_quantity.raw();
                out["ask_price_raw"] = e.ask_price.raw();
                out["ask_quantity_raw"] = e.ask_quantity.raw();
            } else if constexpr (std::is_same_v<T, BookLevelUpdate>) {
                out["kind"] = "book_level";
                out["price_raw"] = e.price.raw();
                out["quantity_raw"] = e.quantity.raw();
                out["side"] = to_string(e.side);
                out["update_kind"] = e.kind == BookUpdateKind::Snapshot ? "snapshot" : "delta";
            } else if constexpr (std::is_same_v<T, BookResetEvent>) {
                out["kind"] = "book_reset";
            } else if constexpr (std::is_same_v<T, BookSnapshotEndEvent>) {
                out["kind"] = "book_snapshot_end";
            } else if constexpr (std::is_same_v<T, BarEvent>) {
                out["kind"] = "bar";
                out["interval_ns"] = e.interval.count();
                out["open_raw"] = e.open.raw();
                out["high_raw"] = e.high.raw();
                out["low_raw"] = e.low.raw();
                out["close_raw"] = e.close.raw();
                out["volume_raw"] = e.volume.raw();
            } else {
                static_assert(std::is_same_v<T, InstrumentStatusEvent>);
                out["kind"] = "status";
                out["status"] = to_string(e.status);
            }
        },
        event);
    return out;
}

// A single Python caller owns this sequential cursor. Keep the GIL during
// conversion. A failed read cannot be retried to skip a corrupt batch.
class EventReader {
public:
    explicit EventReader(const std::filesystem::path& path) : source_{{path}} {}
    nb::list read_batch(std::size_t limit) {
        if (limit == 0 || failed_) {
            throw nb::value_error("invalid batch size or failed reader");
        }
        failed_ = true;
        nb::list result;
        for (std::size_t i = 0; i < limit; ++i) {
            const auto next = source_.next();
            if (!next) {
                if (source_.incomplete()) {
                    throw nb::value_error(source_.error().value_or("truncated input").c_str());
                }
                break;
            }
            const auto& h = header_of(next->event);
            const auto& definitions = source_.instruments();
            while (registry_.size() < definitions.size()) {
                const auto& inst = definitions[registry_.size()];
                if (registry_.add(inst.spec) != inst.id) {
                    throw nb::value_error("invalid instrument table");
                }
            }
            const auto* inst = registry_.find(h.instrument);
            if (!inst || h.receive_time != next->time || next->time < previous_) {
                throw nb::value_error("unknown instrument or inconsistent receive time");
            }
            if (const auto* bar = std::get_if<BarEvent>(&next->event)) {
                const auto end = checked_add(to_unix_nanos(h.exchange_time), bar->interval.count());
                if (bar->interval <= Duration::zero() || !end || *end > to_unix_nanos(next->time)) {
                    throw nb::value_error("bar received before interval completion");
                }
            }
            previous_ = next->time;
            result.append(row(next->event, *inst, ordinal_++));
        }
        failed_ = false;
        return result;
    }

private:
    LogEventSource source_;
    InstrumentRegistry registry_;
    Timestamp previous_{Timestamp::min()};
    std::uint64_t ordinal_{};
    bool failed_{};
};

nb::dict backtest_file(const std::filesystem::path& input, const std::string& symbol,
                       backtest::Feed feed, Quantity clip, const std::filesystem::path& journal,
                       const std::optional<std::vector<backtest::ScheduledOrder>>& orders) {
    const auto result = [&] {
        // The complete replay runs in C++ on the calling thread. All inputs
        // are owned C++ copies and no Python callbacks run inside the loop.
        nb::gil_scoped_release release;
        std::optional<std::span<const backtest::ScheduledOrder>> schedule;
        if (orders) {
            schedule.emplace(*orders);
        }
        return backtest::run_recording(input, symbol, feed, clip, journal, schedule);
    }();
    if (!result) {
        throw nb::value_error(std::string{backtest::to_string(result.error())}.c_str());
    }
    const auto& r = result->report;
    nb::dict out;
    out["currency"] = result->currency;
    out["unused_orders"] = result->unused_orders;
    out["observations"] = r.observations;
    out["submitted"] = r.submitted;
    out["rejected"] = r.rejected;
    out["fills"] = r.fills;
    out["expirations"] = r.expirations;
    out["last_mark_ns"] = to_unix_nanos(r.last_mark);
    out["bid"] = r.bid;
    out["position"] = r.position;
    out["cash"] = r.cash;
    out["realized"] = r.realized;
    out["unrealized"] = r.unrealized;
    out["fees"] = r.fees;
    out["net_pnl"] = r.net_pnl;
    out["turnover"] = r.turnover;
    out["exposure"] = r.exposure;
    out["peak_exposure"] = r.peak_exposure;
    out["max_drawdown"] = r.max_drawdown;
    out["sharpe"] = r.sharpe;
    out["sortino"] = r.sortino;
    out["buy_hold_pnl"] = r.buy_hold_pnl;
    out["text"] = r.format();
    return out;
}

NB_MODULE(_hte, m) {
    m.attr("SCALE") = kFixedPointScale;
    bind_fixed<Price>(m, "Price");
    bind_fixed<Quantity>(m, "Quantity");
    bind_fixed<Amount>(m, "Amount");
    nb::enum_<RoundingMode>(m, "RoundingMode")
        .value("DOWN", RoundingMode::Down)
        .value("UP", RoundingMode::Up)
        .value("HALF_EVEN", RoundingMode::HalfEven)
        .value("TOWARD_ZERO", RoundingMode::TowardZero);
    m.def("notional", [](Price price, Quantity size, RoundingMode mode) {
        const auto result = notional(price, size, mode);
        if (!result) {
            throw nb::value_error("notional overflow");
        }
        return *result;
    });
    nb::class_<EventReader>(m, "EventReader")
        .def(nb::init<const std::filesystem::path&>())
        .def("read_batch", &EventReader::read_batch, "limit"_a = 65536);
    nb::enum_<backtest::Feed>(m, "Feed")
        .value("BOOK", backtest::Feed::Book)
        .value("QUOTE", backtest::Feed::Quote)
        .value("BAR", backtest::Feed::Bar);
    nb::enum_<Side>(m, "Side").value("BUY", Side::Buy).value("SELL", Side::Sell);
    nb::class_<backtest::ScheduledOrder>(m, "ScheduledOrder")
        .def(nb::new_([](nb::handle available, Side side, Price limit, Quantity quantity) {
                 return backtest::ScheduledOrder{
                     timestamp_from_unix_nanos(exact_integer(available)), side, limit, quantity};
             }),
             "available_ns"_a, "side"_a, "limit"_a, "quantity"_a);
    m.def("backtest", &backtest_file, "path"_a, "symbol"_a, "feed"_a, "clip"_a, "journal"_a,
          "orders"_a = nb::none());
}
}  // namespace
}  // namespace hte
