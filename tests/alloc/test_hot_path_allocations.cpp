// Verifies that PooledMatchingEngine's request handling performs no heap
// allocation once constructed. Global operator new/delete are replaced to
// count allocations, so this lives in its own test executable.
//
// Not built under sanitizers (they interpose the allocator themselves).

#include <gtest/gtest.h>

#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <new>
#include <variant>
#include <vector>

#include "hte/core/random.hpp"
#include "hte/matching/pooled_matching_engine.hpp"
#include "hte/matching/reference_matching_engine.hpp"

namespace {
std::atomic<std::size_t> g_allocations{0};
}  // namespace

void* operator new(std::size_t size) {
    g_allocations.fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(size == 0 ? 1 : size)) {
        return p;
    }
    throw std::bad_alloc{};
}
void* operator new[](std::size_t size) {
    return ::operator new(size);
}
void operator delete(void* p) noexcept {
    std::free(p);
}
void operator delete[](void* p) noexcept {
    std::free(p);
}
void operator delete(void* p, std::size_t) noexcept {
    std::free(p);
}
void operator delete[](void* p, std::size_t) noexcept {
    std::free(p);
}

namespace hte {
namespace {

constexpr std::int64_t kTick = 10'000'000;
constexpr std::int64_t kLot = 1'000'000;
constexpr std::int64_t kMid = 10'000;

Instrument make_instrument() {
    return Instrument{.id = InstrumentId{0},
                      .spec = InstrumentSpec{.symbol = "ALLOC",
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

/// Runs a mixed add / aggressive / cancel / replace flow and returns the
/// number of heap allocations performed during request handling only.
template <typename Engine>
std::size_t allocations_during_flow(Engine& engine, int operations) {
    Rng rng{77};
    std::vector<MatchEvent> out;
    out.reserve(4096);
    std::vector<OrderId> live;
    live.reserve(static_cast<std::size_t>(operations));
    std::uint64_t next_id = 1;

    // Requests are generated before the counted region.
    struct Op {
        int kind;
        NewOrder order;
        std::size_t victim;
    };
    std::vector<Op> ops;
    ops.reserve(static_cast<std::size_t>(operations));
    for (int i = 0; i < operations; ++i) {
        const int roll = uniform_int(rng, 0, 99);
        const Side side = uniform_int(rng, 0, 1) == 0 ? Side::Buy : Side::Sell;
        const int sign = side == Side::Buy ? -1 : 1;
        const bool aggressive = roll >= 45 && roll < 55;
        const std::int64_t offset =
            aggressive ? -sign * uniform_int(rng, 0, 2) : sign * uniform_int(rng, 1, 20);
        ops.push_back(
            Op{.kind = roll < 55 ? 0 : (roll < 90 ? 1 : 2),
               .order = NewOrder{.id = OrderId{next_id++},
                                 .instrument = InstrumentId{0},
                                 .side = side,
                                 .type = OrderType::Limit,
                                 .time_in_force = aggressive ? TimeInForce::ImmediateOrCancel
                                                             : TimeInForce::GoodTillCancel,
                                 .price = Price::from_raw((kMid + offset) * kTick),
                                 .quantity = Quantity::from_raw(uniform_int(rng, 1, 100) * kLot)},
               .victim = static_cast<std::size_t>(uniform_int(rng, 0, 1 << 30))});
    }

    const std::size_t before = g_allocations.load();
    for (const Op& op : ops) {
        out.clear();
        if (op.kind == 0 || live.empty()) {
            engine.submit(op.order, out);
            if (op.order.time_in_force == TimeInForce::GoodTillCancel) {
                live.push_back(op.order.id);  // within reserved capacity
            }
        } else {
            const std::size_t index = op.victim % live.size();
            const OrderId victim = live[index];
            if (op.kind == 1) {
                engine.cancel(victim, out);
                live[index] = live.back();
                live.pop_back();
            } else {
                engine.replace(
                    ReplaceOrder{
                        .id = victim, .price = op.order.price, .quantity = op.order.quantity},
                    out);
            }
        }
    }
    return g_allocations.load() - before;
}

TEST(HotPathAllocations, PooledEngineDoesNotAllocate) {
    PooledMatchingEngine engine{{.max_orders = 1U << 18, .max_levels_per_side = 1U << 10}};
    ASSERT_TRUE(engine.add_instrument(make_instrument()));
    EXPECT_EQ(allocations_during_flow(engine, 500'000), 0U);
    EXPECT_FALSE(engine.find_invariant_violation().has_value());
}

TEST(HotPathAllocations, CounterDetectsReferenceEngineAllocations) {
    // Sanity check of the harness itself: the node-based reference engine
    // must show allocations, otherwise the counter is not wired up.
    ReferenceMatchingEngine engine;
    ASSERT_TRUE(engine.add_instrument(make_instrument()));
    EXPECT_GT(allocations_during_flow(engine, 10'000), 1'000U);
}

}  // namespace
}  // namespace hte
