#include "hte/backtest/recording.hpp"

#include <algorithm>

#include "hte/data/log_event_source.hpp"

namespace hte::backtest {

std::expected<Config, Error> exercise_config(const Instrument& inst, Feed feed, Quantity clip) {
    using namespace std::chrono_literals;
    if (!validate(inst.spec) || !is_valid_order_quantity(inst.spec, clip)) {
        return std::unexpected(Error::InvalidConfig);
    }
    const auto cash = *Amount::from_units(10'000);
    // Reserve up to 10 quote units of fees per requested clip, rounded up
    // per lot. The actual model charges 5 bps of each execution.
    const auto lots = clip.raw() / inst.spec.lot_size.raw();
    const auto fee_cap =
        Amount::from_raw(*checked_div(Amount::from_units(10)->raw(), lots, RoundingMode::Up));
    const oms::AdmissionLimits limits{
        clip, cash, clip, *Amount::from_units(20'000), *Amount::from_units(500), fee_cap, 500,
        2,    2s,   1s};
    return Config{inst.id, feed, cash, limits, 5ms, 5, 1, inst.spec.lot_size};
}

std::expected<RecordingResult, Error> run_recording(
    const std::filesystem::path& path, std::string_view symbol, Feed feed, Quantity clip,
    const std::filesystem::path& journal, std::optional<std::span<const ScheduledOrder>> orders) {
    using namespace std::chrono_literals;
    const std::vector<std::filesystem::path> files{path};
    InstrumentRegistry registry;
    InstrumentId selected;
    for (const auto& inst : LogEventSource::read_instruments(files)) {
        if (registry.add(inst.spec) != inst.id) {
            return std::unexpected(Error::InvalidConfig);
        }
        if (inst.spec.symbol == symbol) {
            if (selected.is_valid()) {
                return std::unexpected(Error::InvalidConfig);
            }
            selected = inst.id;
        }
    }
    const auto* inst = registry.find(selected);
    if (!inst) {
        return std::unexpected(Error::InvalidConfig);
    }
    if (orders && (!std::ranges::is_sorted(*orders, {}, &ScheduledOrder::available) ||
                   std::ranges::any_of(*orders, [](const ScheduledOrder& order) {
                       return order.side > Side::Sell;
                   }))) {
        return std::unexpected(Error::InvalidConfig);
    }
    std::size_t index = 0;
    const auto config = exercise_config(*inst, feed, clip);
    if (!config) {
        return std::unexpected(config.error());
    }
    std::optional<Timestamp> previous;
    auto strategy = [&](const backtest::View& view) -> std::optional<oms::OrderIntent> {
        if (orders) {
            // Equal receive times form one group. A decision based on any
            // member may first execute against a later observation.
            if (index == orders->size() ||
                (*orders)[index].available >= view.quote.header.receive_time) {
                return std::nullopt;
            }
            const auto& order = (*orders)[index++];
            return oms::OrderIntent{selected,         order.side,
                                    OrderType::Limit, TimeInForce::GoodTillCancel,
                                    order.limit,      order.quantity};
        }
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
                                *price,           buy ? clip : view.position.quantity};
    };
    LogEventSource source{files};
    auto report = run(source, registry, *config, journal, strategy);
    if (!report) {
        return std::unexpected(report.error());
    }
    return RecordingResult{*report, inst->spec.quote_asset, orders ? orders->size() - index : 0};
}
}  // namespace hte::backtest
