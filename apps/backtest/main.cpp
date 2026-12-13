// Offline execution exercise. Alternates entry and exit attempts every five
// simulated seconds. No return forecasts, optimization or venue connection.
#include <chrono>
#include <iostream>
#include <string_view>

#include "hte/backtest/backtest.hpp"
#include "hte/core/decimal.hpp"
#include "hte/data/log_event_source.hpp"

int main(int argc, char** argv) {
    using namespace hte;
    using namespace std::chrono_literals;
    if (argc != 6) {
        std::cerr << "Usage: hte_backtest FILE.hlog SYMBOL book|quote|bar QUANTITY NEW_JOURNAL\n";
        return 2;
    }
    const std::string_view mode = argv[3];
    backtest::Feed feed{};
    if (mode == "quote") {
        feed = backtest::Feed::Quote;
    } else if (mode == "bar") {
        feed = backtest::Feed::Bar;
    } else if (mode != "book") {
        std::cerr << "Unsupported feed\n";
        return 2;
    }

    const std::vector<std::filesystem::path> files{argv[1]};
    InstrumentRegistry registry;
    InstrumentId selected;
    for (const auto& inst : LogEventSource::read_instruments(files)) {
        if (registry.add(inst.spec) != inst.id) {
            std::cerr << "Invalid instrument table\n";
            return 1;
        }
        if (inst.spec.symbol == argv[2]) {
            if (selected.is_valid()) {
                std::cerr << "Ambiguous symbol\n";
                return 2;
            }
            selected = inst.id;
        }
    }
    const auto* inst = registry.find(selected);
    const auto size = parse_fixed<Quantity>(argv[4]);
    if (!inst || !size || !is_valid_order_quantity(inst->spec, *size)) {
        std::cerr << "Check input file, symbol, lot size and minimum quantity\n";
        return 2;
    }
    const auto cash = *Amount::from_units(10'000);
    // Reserve up to 10 quote units of fees per requested clip, rounded up
    // per lot. The actual model charges 5 bps of each execution.
    const auto lots = size->raw() / inst->spec.lot_size.raw();
    const auto fee_cap =
        Amount::from_raw(*checked_div(Amount::from_units(10)->raw(), lots, RoundingMode::Up));
    const oms::AdmissionLimits limits{
        *size, cash, *size, *Amount::from_units(20'000), *Amount::from_units(500), fee_cap, 500,
        2,     2s,   1s};
    const backtest::Config config{selected, feed, cash, limits, 5ms, 5, 1, inst->spec.lot_size};
    std::optional<Timestamp> previous;
    auto strategy = [&](const backtest::View& view) -> std::optional<oms::OrderIntent> {
        if (previous && view.now - *previous < 5s) {
            return std::nullopt;
        }
        previous = view.now;
        const bool buy = view.position.quantity.is_zero();
        const auto price = buy ? view.quote.ask_price.checked_add(inst->spec.tick_size)
                               : view.quote.bid_price.checked_sub(inst->spec.tick_size);
        if (!price || !price->is_positive()) {
            return std::nullopt;
        }
        return oms::OrderIntent{selected,         buy ? Side::Buy : Side::Sell,
                                OrderType::Limit, TimeInForce::GoodTillCancel,
                                *price,           buy ? *size : view.position.quantity};
    };
    LogEventSource source{files};
    const auto report = backtest::run(source, registry, config, argv[5], strategy);
    if (source.error() || source.truncated_files()) {
        std::cerr << source.error().value_or("Truncated recording") << '\n';
        return 1;
    }
    if (!report) {
        std::cerr << backtest::to_string(report.error()) << '\n';
        return 1;
    }
    std::cout << "symbol=" << inst->spec.symbol << " currency=" << inst->spec.quote_asset
              << " feed=" << mode << " clip=" << to_string(*size)
              << " initial_cash=" << to_string(cash)
              << " fee_bps=5 slippage_ticks=1 latency_ms=5 queue_lots=1\n"
              << report->format();
}
