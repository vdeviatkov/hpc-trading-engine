#pragma once

// Synthetic, seeded order-flow workloads shared by matching benchmarks.
// Requests are generated up front so generation cost is excluded from
// measurements. Uses hte::uniform_int so a seed yields the *same* workload on
// every platform (std distributions are implementation-defined).

#include <cstdint>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "hte/core/random.hpp"
#include "hte/market/instrument.hpp"
#include "hte/matching/orders.hpp"

namespace hte::bench {

constexpr std::int64_t kTick = 10'000'000;  // 0.01
constexpr std::int64_t kLot = 1'000'000;    // 0.001
constexpr std::int64_t kMidTicks = 10'000;  // 100.00

inline Instrument make_instrument(std::uint32_t id) {
    return Instrument{.id = InstrumentId{id},
                      .spec = InstrumentSpec{.symbol = "BENCH" + std::to_string(id),
                                             .venue = Venue::Simulated,
                                             .asset_class = AssetClass::CryptoSpot,
                                             .base_asset = "BASE",
                                             .quote_asset = "USD",
                                             .tick_size = Price::from_raw(kTick),
                                             .lot_size = Quantity::from_raw(kLot),
                                             .min_quantity = Quantity::from_raw(kLot),
                                             .min_notional = Amount::zero(),
                                             .session = SessionType::Continuous}};
}

struct CancelRequest {
    OrderId id;
};

using Request = std::variant<NewOrder, CancelRequest>;

/// Mixed flow on one instrument around a fixed mid:
/// - `add_pct`% passive GTC limits 1..`levels` ticks from mid on their own side
/// - `aggressive_pct`% IOC limits crossing up to 2 ticks through mid
/// - the rest: cancels of a random previously issued order (some will
///   already be filled, exercising the reject path).
struct MixedFlowConfig {
    std::uint64_t seed = 12345;
    std::size_t count = 1'000'000;
    int levels = 20;
    int add_pct = 45;
    int aggressive_pct = 10;
    std::uint64_t first_id = 1;
};

inline std::vector<Request> make_mixed_flow(const MixedFlowConfig& config) {
    Rng rng{config.seed};
    const auto pick = [&rng](int lo, int hi) { return uniform_int(rng, lo, hi); };

    std::vector<Request> requests;
    requests.reserve(config.count);
    std::vector<OrderId> issued;
    issued.reserve(config.count);
    std::uint64_t next_id = config.first_id;

    for (std::size_t i = 0; i < config.count; ++i) {
        const int roll = pick(0, 99);
        if (roll < config.add_pct + config.aggressive_pct || issued.empty()) {
            const bool aggressive = roll >= config.add_pct;
            const Side side = pick(0, 1) == 0 ? Side::Buy : Side::Sell;
            const int sign = side == Side::Buy ? -1 : 1;
            const std::int64_t offset =
                aggressive ? -sign * pick(0, 2) : sign * pick(1, config.levels);
            const OrderId id{next_id++};
            requests.emplace_back(NewOrder{.id = id,
                                           .instrument = InstrumentId{0},
                                           .side = side,
                                           .type = OrderType::Limit,
                                           .time_in_force = aggressive
                                                                ? TimeInForce::ImmediateOrCancel
                                                                : TimeInForce::GoodTillCancel,
                                           .price = Price::from_raw((kMidTicks + offset) * kTick),
                                           .quantity = Quantity::from_raw(pick(1, 100) * kLot)});
            if (!aggressive) {
                issued.push_back(id);
            }
        } else {
            const auto index =
                static_cast<std::size_t>(pick(0, static_cast<int>(issued.size()) - 1));
            requests.emplace_back(CancelRequest{issued[index]});
            std::swap(issued[index], issued.back());
            issued.pop_back();
        }
    }
    return requests;
}

}  // namespace hte::bench
