// Generate a tiny input through the production codec. No venue access.
#include "hte/data/event_log.hpp"

namespace {
using namespace hte;
using namespace std::chrono_literals;

// Two continuous books. Only the suffix from t=80s changes between runs.
bool books(const std::filesystem::path& path, bool change_test) {
    auto writer = EventLogWriter::create(path, {kEventLogVersion, Timestamp{}, "study"});
    if (!writer) {
        return false;
    }
    constexpr auto lot = *Quantity::from_units(1);
    constexpr auto tick = Price::from_raw(10'000'000);
    const std::array ids{InstrumentId{0}, InstrumentId{1}};
    std::array<Price, 2> previous{};
    for (const auto id : ids) {
        const std::string name = id.value() == 0 ? "X" : "Y";
        if (!writer->write_instrument({}, {id,
                                           {name,
                                            Venue::Simulated,
                                            AssetClass::CryptoSpot,
                                            name,
                                            "USD",
                                            tick,
                                            lot,
                                            lot,
                                            {},
                                            SessionType::Continuous}})) {
            return false;
        }
    }
    for (int i = 0; i < 120; ++i) {
        const Timestamp t{std::chrono::seconds{i}};
        for (const auto id : ids) {
            auto& prev = previous[id.value()];
            const EventHeader h{id, t, t, 0};
            const auto write = [&](const MarketEvent& event) {
                return writer->write_event(t, event);
            };
            if (i == 0) {
                if (!write(BookResetEvent{h})) {
                    return false;
                }
            } else if (!write(BookLevelUpdate{h, prev, {}, Side::Buy, BookUpdateKind::Delta}) ||
                       !write(BookLevelUpdate{
                           h, prev + tick, {}, Side::Sell, BookUpdateKind::Delta})) {
                return false;
            }
            const int trend = id.value() == 0 ? i % 7 : i % 3;
            const auto bid = *Price::from_units(100) +
                             *tick.checked_mul(trend + (change_test && i >= 80 ? 100 : 0));
            const auto kind = i == 0 ? BookUpdateKind::Snapshot : BookUpdateKind::Delta;
            const auto depth = *Quantity::from_units(i % 2 == 0 ? 10 : 3);
            if (!write(BookLevelUpdate{h, bid, depth, Side::Buy, kind}) ||
                !write(
                    BookLevelUpdate{h, bid + tick, *Quantity::from_units(5), Side::Sell, kind}) ||
                (i == 0 && !write(BookSnapshotEndEvent{h}))) {
                return false;
            }
            prev = bid;
        }
    }
    return writer->close();
}
}  // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::string_view{argv[2]} != "early-bar") {
        return books(argv[1], std::string_view{argv[2]} == "changed") ? 0 : 1;
    }
    using namespace hte;
    using namespace std::chrono_literals;
    if (argc != 2 && argc != 3) {
        return 2;
    }
    constexpr InstrumentId id{0};
    constexpr auto lot = *Quantity::from_units(1);
    constexpr auto size = *Quantity::from_units(5);
    constexpr auto bid = *Price::from_units(99);
    constexpr auto ask = *Price::from_units(100);
    constexpr auto tick = Price::from_raw(10'000'000);
    const Instrument inst{id,
                          {"X",
                           Venue::Simulated,
                           AssetClass::Equity,
                           "X",
                           "USD",
                           tick,
                           lot,
                           lot,
                           {},
                           SessionType::ExchangeSessions}};
    const auto header = [&](Duration t) -> EventHeader {
        return {id, Timestamp{t - 1ns}, Timestamp{t}, UINT64_MAX};
    };
    auto writer = EventLogWriter::create(argv[1], {kEventLogVersion, Timestamp{}, "fixture"});
    if (!writer || !writer->write_instrument({}, inst) || !writer->write_raw({}, "ignored")) {
        return 1;
    }
    const std::vector<MarketEvent> events{
        InstrumentStatusEvent{header(1s), TradingStatus::Trading},
        BookResetEvent{header(2s)},
        BookLevelUpdate{header(2s), bid, size, Side::Buy, BookUpdateKind::Snapshot},
        BookLevelUpdate{header(2s), ask, size, Side::Sell, BookUpdateKind::Snapshot},
        BookSnapshotEndEvent{header(2s)},
        TradeEvent{header(3s), Price::from_raw(99'000'000'001), size, AggressorSide::Sell},
        QuoteEvent{header(4s), bid, size, ask, size},
        QuoteEvent{header(10s), bid, size, ask, size},
        BarEvent{{id, Timestamp{1s}, Timestamp{argc == 3 ? 60s : 61s}, 0},
                 1min,
                 bid,
                 ask,
                 bid,
                 ask,
                 size},
        InstrumentStatusEvent{header(62s), TradingStatus::Closed}};
    for (const auto& event : events) {
        if (!writer->write_event(header_of(event).receive_time, event)) {
            return 1;
        }
    }
    return writer->close() ? 0 : 1;
}
