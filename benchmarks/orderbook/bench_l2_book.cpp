// Baseline benchmarks for the reference L2 market-data book (Phase 2).

#include <benchmark/benchmark.h>

#include <array>
#include <cstdint>
#include <random>
#include <vector>

#include "hte/orderbook/l2_book.hpp"

namespace {

using namespace hte;

constexpr std::int64_t kTick = 10'000'000;
constexpr std::int64_t kMidTicks = 10'000;
constexpr InstrumentId kInstrument{0};
constexpr EventHeader kHeader{
    .instrument = kInstrument, .exchange_time = {}, .receive_time = {}, .venue_sequence = 0};

L2Book make_book(int levels) {
    L2Book book{kInstrument};
    (void)book.apply(BookResetEvent{.header = kHeader});
    for (int level = 1; level <= levels; ++level) {
        for (const Side side : {Side::Buy, Side::Sell}) {
            const std::int64_t ticks = side == Side::Buy ? kMidTicks - level : kMidTicks + level;
            (void)book.apply(BookLevelUpdate{.header = kHeader,
                                             .price = Price::from_raw(ticks * kTick),
                                             .quantity = Quantity::from_raw(1'000'000'000),
                                             .side = side,
                                             .kind = BookUpdateKind::Snapshot});
        }
    }
    (void)book.apply(BookSnapshotEndEvent{.header = kHeader});
    return book;
}

/// Deltas concentrated near the touch (as in real feeds): updates of
/// existing levels, ~20% removals and re-adds, across `levels` levels per side.
std::vector<BookLevelUpdate> make_deltas(int levels, std::size_t count) {
    std::mt19937_64 rng{99};
    std::geometric_distribution<int> distance{0.3};  // mostly near the touch
    std::uniform_int_distribution<int> coin{0, 9};
    std::vector<BookLevelUpdate> deltas;
    deltas.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const Side side = coin(rng) < 5 ? Side::Buy : Side::Sell;
        const int level = 1 + (distance(rng) % levels);
        const std::int64_t ticks = side == Side::Buy ? kMidTicks - level : kMidTicks + level;
        const std::int64_t qty = coin(rng) < 2 ? 0 : (1 + coin(rng)) * 100'000'000;
        deltas.push_back(BookLevelUpdate{.header = kHeader,
                                         .price = Price::from_raw(ticks * kTick),
                                         .quantity = Quantity::from_raw(qty),
                                         .side = side,
                                         .kind = BookUpdateKind::Delta});
    }
    return deltas;
}

void BM_L2ApplyDelta(benchmark::State& state) {
    const auto levels = static_cast<int>(state.range(0));
    L2Book book = make_book(levels);
    const auto deltas = make_deltas(levels, 1 << 16);
    std::size_t i = 0;
    for (auto _ : state) {
        auto result = book.apply(deltas[i++ & ((1 << 16) - 1)]);
        benchmark::DoNotOptimize(result);
    }
    state.SetItemsProcessed(state.iterations());
}
BENCHMARK(BM_L2ApplyDelta)->Arg(10)->Arg(100)->Arg(1000);

void BM_L2BestBidAsk(benchmark::State& state) {
    const L2Book book = make_book(100);
    for (auto _ : state) {
        auto bid = book.best_bid();
        auto ask = book.best_ask();
        benchmark::DoNotOptimize(bid);
        benchmark::DoNotOptimize(ask);
    }
    state.SetItemsProcessed(state.iterations());
}
BENCHMARK(BM_L2BestBidAsk);

void BM_L2Depth10(benchmark::State& state) {
    const L2Book book = make_book(100);
    std::array<BookLevel, 10> out{};
    for (auto _ : state) {
        auto count = book.depth(Side::Buy, out);
        benchmark::DoNotOptimize(count);
        benchmark::DoNotOptimize(out.data());
    }
    state.SetItemsProcessed(state.iterations());
}
BENCHMARK(BM_L2Depth10);

}  // namespace
