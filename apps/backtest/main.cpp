// Offline execution exercise. Alternates entry and exit attempts every five
// simulated seconds. No return forecasts, optimization or venue connection.
#include <iostream>
#include <string_view>

#include "hte/backtest/recording.hpp"
#include "hte/core/decimal.hpp"

int main(int argc, char** argv) {
    using namespace hte;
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

    const auto size = parse_fixed<Quantity>(argv[4]);
    if (!size) {
        std::cerr << "Invalid quantity\n";
        return 2;
    }
    const auto result = backtest::run_recording(argv[1], argv[2], feed, *size, argv[5]);
    if (!result) {
        std::cerr << backtest::to_string(result.error()) << '\n';
        return 1;
    }
    const auto cash = *Amount::from_units(10'000);
    std::cout << "symbol=" << argv[2] << " currency=" << result->currency << " feed=" << mode
              << " clip=" << to_string(*size) << " initial_cash=" << to_string(cash)
              << " fee_bps=5 slippage_ticks=1 latency_ms=5 queue_lots=1\n"
              << result->report.format();
}
