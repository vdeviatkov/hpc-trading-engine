// Matching engine benchmarks: reference vs pooled implementations on
// identical, portable workloads. See docs/benchmarking.md for methodology
// and docs/benchmarks/ for recorded results.

#include <benchmark/benchmark.h>

#include <algorithm>
#include <cstdint>
#include <variant>
#include <vector>

#include "hte/matching/pooled_matching_engine.hpp"
#include "hte/matching/reference_matching_engine.hpp"

#include "common/cycle_timer.hpp"
#include "common/perf_counters.hpp"
#include "common/workload.hpp"

namespace {

using namespace hte;
using bench::CancelRequest;
using bench::kLot;
using bench::kMidTicks;
using bench::kTick;

// -- Engine factories ---------------------------------------------------------

struct Reference {
    using Engine = ReferenceMatchingEngine;
    static Engine make() { return Engine{}; }
};

/// Pooled engine sized for `MaxOrders` resting orders. Capacity matters for
/// locality: the order index is 2 x MaxOrders x 16 bytes.
template <std::uint32_t MaxOrders>
struct Pooled {
    using Engine = PooledMatchingEngine;
    static Engine make() {
        return Engine{{.max_orders = MaxOrders, .max_levels_per_side = 1U << 12}};
    }
};

using Pooled64K = Pooled<1U << 16>;
using Pooled1M = Pooled<1U << 20>;

template <typename Factory>
typename Factory::Engine make_engine() {
    auto engine = Factory::make();
    (void)engine.add_instrument(bench::make_instrument(0));
    return engine;
}

/// Rests `levels` price levels per side with `orders_per_level` orders each.
template <typename Engine>
std::uint64_t prefill(Engine& engine, int levels, int orders_per_level, std::uint64_t first_id) {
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
                                       .type = OrderType::Limit,
                                       .time_in_force = TimeInForce::GoodTillCancel,
                                       .price = Price::from_raw(ticks * kTick),
                                       .quantity = Quantity::from_raw(10 * kLot)},
                              out);
                out.clear();
            }
        }
    }
    return id;
}

template <typename Engine>
void execute(Engine& engine, const bench::Request& request, std::vector<MatchEvent>& out) {
    if (const auto* order = std::get_if<NewOrder>(&request)) {
        engine.submit(*order, out);
    } else {
        engine.cancel(std::get<CancelRequest>(request).id, out);
    }
}

void set_counters(benchmark::State& state, const bench::CounterValues& c, double items) {
    if (c.cycles == 0 || items <= 0) {
        return;
    }
    state.counters["cycles/req"] = static_cast<double>(c.cycles) / items;
    state.counters["instr/req"] = static_cast<double>(c.instructions) / items;
    state.counters["IPC"] = static_cast<double>(c.instructions) / static_cast<double>(c.cycles);
    state.counters["br_miss/req"] = static_cast<double>(c.branch_misses) / items;
    state.counters["L1D_miss/req"] = static_cast<double>(c.l1d_misses) / items;
}

// -- Microbenchmarks ----------------------------------------------------------

/// Passive add followed by its cancel, on a book of the given depth.
template <typename Factory>
void BM_AddCancelPassive(benchmark::State& state) {
    auto engine = make_engine<Factory>();
    const auto levels = static_cast<int>(state.range(0));
    std::uint64_t id = prefill(engine, levels, 4, 1);
    std::vector<MatchEvent> out;
    out.reserve(16);
    const Price price = Price::from_raw((kMidTicks - levels / 2 - 1) * kTick);
    for (auto _ : state) {
        const OrderId order_id{id++};
        engine.submit(NewOrder{.id = order_id,
                               .instrument = InstrumentId{0},
                               .side = Side::Buy,
                               .type = OrderType::Limit,
                               .time_in_force = TimeInForce::GoodTillCancel,
                               .price = price,
                               .quantity = Quantity::from_raw(5 * kLot)},
                      out);
        engine.cancel(order_id, out);
        benchmark::DoNotOptimize(out.data());
        out.clear();
    }
    state.SetItemsProcessed(state.iterations() * 2);
}
BENCHMARK_TEMPLATE(BM_AddCancelPassive, Reference)->Arg(1)->Arg(10)->Arg(100)->Arg(1000);
BENCHMARK_TEMPLATE(BM_AddCancelPassive, Pooled64K)->Arg(1)->Arg(10)->Arg(100)->Arg(1000);

/// Rest one order at the touch, then fully fill it with an IOC aggressor.
template <typename Factory>
void BM_RestThenFill(benchmark::State& state) {
    auto engine = make_engine<Factory>();
    std::uint64_t id = prefill(engine, 20, 4, 1);
    std::vector<MatchEvent> out;
    out.reserve(16);
    const Price touch = Price::from_raw(kMidTicks * kTick);
    for (auto _ : state) {
        engine.submit(NewOrder{.id = OrderId{id++},
                               .instrument = InstrumentId{0},
                               .side = Side::Sell,
                               .type = OrderType::Limit,
                               .time_in_force = TimeInForce::GoodTillCancel,
                               .price = touch,
                               .quantity = Quantity::from_raw(5 * kLot)},
                      out);
        engine.submit(NewOrder{.id = OrderId{id++},
                               .instrument = InstrumentId{0},
                               .side = Side::Buy,
                               .type = OrderType::Limit,
                               .time_in_force = TimeInForce::ImmediateOrCancel,
                               .price = touch,
                               .quantity = Quantity::from_raw(5 * kLot)},
                      out);
        benchmark::DoNotOptimize(out.data());
        out.clear();
    }
    state.SetItemsProcessed(state.iterations() * 2);
}
BENCHMARK_TEMPLATE(BM_RestThenFill, Reference);
BENCHMARK_TEMPLATE(BM_RestThenFill, Pooled64K);

// -- Mixed flow ---------------------------------------------------------------

const std::vector<bench::Request>& mixed_flow() {
    static const auto requests = bench::make_mixed_flow({});
    return requests;
}

/// Sustained throughput on the mixed synthetic flow (10^6 requests per
/// iteration, fresh engine each iteration). Hardware counters, when
/// available, cover only the timed request loop.
template <typename Factory>
void BM_MixedFlowThroughput(benchmark::State& state) {
    const auto& requests = mixed_flow();
    std::vector<MatchEvent> out;
    out.reserve(256);
    bench::PerfCounters counters;
    bench::CounterValues total;
    std::size_t final_resting = 0;
    for (auto _ : state) {
        state.PauseTiming();
        auto engine = make_engine<Factory>();
        state.ResumeTiming();
        counters.start();
        for (const auto& request : requests) {
            execute(engine, request, out);
            out.clear();
        }
        const bench::CounterValues c = counters.stop();
        total.cycles += c.cycles;
        total.instructions += c.instructions;
        total.branch_misses += c.branch_misses;
        total.l1d_misses += c.l1d_misses;
        // Read back the engine size instead of DoNotOptimize-ing a local:
        // GCC 13 + benchmark 1.9.4 corrupted a value passed to DoNotOptimize.
        final_resting = engine.resting_order_count();
    }
    const auto items =
        static_cast<double>(state.iterations()) * static_cast<double>(requests.size());
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(requests.size()));
    state.counters["final_resting"] = static_cast<double>(final_resting);
    set_counters(state, total, items);
}
BENCHMARK_TEMPLATE(BM_MixedFlowThroughput, Reference)->Unit(benchmark::kMillisecond);
BENCHMARK_TEMPLATE(BM_MixedFlowThroughput, Pooled64K)->Unit(benchmark::kMillisecond);
BENCHMARK_TEMPLATE(BM_MixedFlowThroughput, Pooled1M)->Unit(benchmark::kMillisecond);

/// Per-request latency distribution on the mixed flow. Each request is timed
/// individually (see common/cycle_timer.hpp); timer overhead is reported
/// separately and included in the samples.
template <typename Factory>
void BM_MixedFlowLatency(benchmark::State& state) {
    const auto& requests = mixed_flow();
    std::vector<std::uint64_t> samples(requests.size());
    std::vector<MatchEvent> out;
    out.reserve(256);
    for (auto _ : state) {
        auto engine = make_engine<Factory>();
        for (std::size_t i = 0; i < requests.size(); ++i) {
            const std::uint64_t start = bench::timer_start();
            execute(engine, requests[i], out);
            const std::uint64_t stop = bench::timer_stop();
            samples[i] = stop - start;
            out.clear();
        }
    }
    std::ranges::sort(samples);
    const double scale = bench::ns_per_tick();
    const auto percentile = [&](double p) {
        const auto index = static_cast<std::size_t>(p * static_cast<double>(samples.size() - 1));
        return static_cast<double>(samples[index]) * scale;
    };
    state.counters["p50_ns"] = percentile(0.50);
    state.counters["p90_ns"] = percentile(0.90);
    state.counters["p99_ns"] = percentile(0.99);
    state.counters["p99.9_ns"] = percentile(0.999);
    state.counters["p99.99_ns"] = percentile(0.9999);
    state.counters["max_ns"] = static_cast<double>(samples.back()) * scale;
    state.counters["timer_overhead_ns"] = bench::timer_overhead_ns();
    state.SetLabel(bench::kTimerName);
}
BENCHMARK_TEMPLATE(BM_MixedFlowLatency, Reference)->Iterations(1)->Unit(benchmark::kMillisecond);
BENCHMARK_TEMPLATE(BM_MixedFlowLatency, Pooled64K)->Iterations(1)->Unit(benchmark::kMillisecond);

}  // namespace
