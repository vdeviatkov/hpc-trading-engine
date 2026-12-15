// Generate a tiny input through the production codec. No venue access.
#include "hte/data/event_log.hpp"

int main(int argc, char** argv) {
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
