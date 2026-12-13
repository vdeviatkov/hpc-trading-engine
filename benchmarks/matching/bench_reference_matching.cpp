// Baseline benchmarks for the reference matching engine (Phase 2).
//
// Reference point for Phase 3 optimizations, not a performance claim.
// See docs/benchmarks/phase2-baseline.md for methodology and results.

#include <benchmark/benchmark.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <variant>
#include <vector>

#include "hte/matching/reference_matching_engine.hpp"

#include "common/workload.hpp"

namespace {

using namespace hte;
using bench::CancelRequest;
using bench::kLot;
using bench::kMidTicks;
using bench::kTick;

ReferenceMatchingEngine make_engine() {
    ReferenceMatchingEngine engine;
    (void)engine.add_instrument(bench::make_instrument(0));
    return engine;
}

/// Rests `levels` price levels per side with `orders_per_level` orders each.
std::uint64_t prefill(ReferenceMatchingEngine& engine, int levels, int orders_per_level,
                      std::uint64_t first_id) {
    std::vector<MatchEvent> out;
    std::uint64_t id = first_id;
    for (int level = 1; level <= levels; ++level) {
        for (int n = 0; n < orders_per_level; ++n) {
            for (const Side side : {Side::Buy, Side::Sell}) {
                const std::int64_t ticks =
                    side == Side::Buy ? kMidTicks - level : kMidTicks + level;
                engine.submit(NewOrder{.id = OrderId{id++},
                                       .instrument = InstrumentId{0},
                                       .side = side,
                                       .price = Price::from_raw(ticks * kTick),
                                       .quantity = Quantity::from_raw(10 * kLot)},
                              out);
                out.clear();
            }
        }
    }
    return id;
}

void execute(ReferenceMatchingEngine& engine, const bench::Request& request,
             std::vector<MatchEvent>& out) {
    if (const auto* order = std::get_if<NewOrder>(&request)) {
        engine.submit(*order, out);
    } else {
        engine.cancel(std::get<CancelRequest>(request).id, out);
    }
}

/// Passive add followed by its cancel, on a book of the given depth.
void BM_AddCancelPassive(benchmark::State& state) {
    auto engine = make_engine();
    const auto levels = static_cast<int>(state.range(0));
    std::uint64_t id = prefill(engine, levels, 4, 1);
    std::vector<MatchEvent> out;
    out.reserve(16);
    for (auto _ : state) {
        const OrderId order_id{id++};
        engine.submit(NewOrder{.id = order_id,
                               .instrument = InstrumentId{0},
                               .side = Side::Buy,
                               .price = Price::from_raw((kMidTicks - levels / 2 - 1) * kTick),
                               .quantity = Quantity::from_raw(5 * kLot)},
                      out);
        engine.cancel(order_id, out);
        benchmark::DoNotOptimize(out.data());
        out.clear();
    }
    state.SetItemsProcessed(state.iterations() * 2);
}
BENCHMARK(BM_AddCancelPassive)->Arg(1)->Arg(10)->Arg(100)->Arg(1000);

/// Rest one order at the touch, then fully fill it with an IOC aggressor.
void BM_RestThenFill(benchmark::State& state) {
    auto engine = make_engine();
    std::uint64_t id = prefill(engine, 20, 4, 1);
    std::vector<MatchEvent> out;
    out.reserve(16);
    const Price touch = Price::from_raw(kMidTicks * kTick);
    for (auto _ : state) {
        engine.submit(NewOrder{.id = OrderId{id++},
                               .instrument = InstrumentId{0},
                               .side = Side::Sell,
                               .price = touch,
                               .quantity = Quantity::from_raw(5 * kLot)},
                      out);
        engine.submit(NewOrder{.id = OrderId{id++},
                               .instrument = InstrumentId{0},
                               .side = Side::Buy,
                               .time_in_force = TimeInForce::ImmediateOrCancel,
                               .price = touch,
                               .quantity = Quantity::from_raw(5 * kLot)},
                      out);
        benchmark::DoNotOptimize(out.data());
        out.clear();
    }
    state.SetItemsProcessed(state.iterations() * 2);
}
BENCHMARK(BM_RestThenFill);

/// Sustained throughput on the mixed synthetic flow.
void BM_MixedFlowThroughput(benchmark::State& state) {
    const auto requests = bench::make_mixed_flow({});
    std::vector<MatchEvent> out;
    out.reserve(256);
    std::size_t resting = 0;
    for (auto _ : state) {
        state.PauseTiming();
        auto engine = make_engine();
        state.ResumeTiming();
        for (const auto& request : requests) {
            execute(engine, request, out);
            out.clear();
        }
        resting = engine.resting_order_count();
        benchmark::DoNotOptimize(resting);
    }
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(requests.size()));
    state.counters["final_resting_orders"] = static_cast<double>(resting);
}
BENCHMARK(BM_MixedFlowThroughput)->Unit(benchmark::kMillisecond);

/// Per-request latency distribution on the mixed flow.
///
/// Each request is timed individually with steady_clock. Clock resolution
/// and read overhead are included and platform-dependent (Apple Silicon:
/// 24 MHz counter = 41.67 ns ticks, so small values are quantized).
void BM_MixedFlowLatency(benchmark::State& state) {
    const auto requests = bench::make_mixed_flow({});
    std::vector<std::int64_t> samples(requests.size());
    std::vector<MatchEvent> out;
    out.reserve(256);
    for (auto _ : state) {
        auto engine = make_engine();
        for (std::size_t i = 0; i < requests.size(); ++i) {
            const auto start = std::chrono::steady_clock::now();
            execute(engine, requests[i], out);
            const auto stop = std::chrono::steady_clock::now();
            samples[i] = std::chrono::duration_cast<std::chrono::nanoseconds>(stop - start).count();
            out.clear();
        }
    }
    std::ranges::sort(samples);
    const auto percentile = [&samples](double p) {
        const auto index = static_cast<std::size_t>(p * static_cast<double>(samples.size() - 1));
        return static_cast<double>(samples[index]);
    };
    state.counters["p50_ns"] = percentile(0.50);
    state.counters["p90_ns"] = percentile(0.90);
    state.counters["p99_ns"] = percentile(0.99);
    state.counters["p99.9_ns"] = percentile(0.999);
    state.counters["max_ns"] = static_cast<double>(samples.back());
}
BENCHMARK(BM_MixedFlowLatency)->Iterations(1)->Unit(benchmark::kMillisecond);

}  // namespace
