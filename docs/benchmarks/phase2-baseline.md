# Phase 2 baseline: reference L2 book and matching engine

> **Superseded for cross-platform comparison.** The workload here was
> generated with `std::uniform_int_distribution`, whose output differs between
> libc++ and libstdc++, so these macOS numbers used a different order flow
> than later Linux runs. Phase 3 switched to the portable
> `hte::uniform_int`. For current reference-engine numbers on identical
> workloads, see [phase3.md](phase3.md).

**Purpose:** a reference point for the Phase 3 optimizations. These numbers
come from the deliberately simple `std::map` / `std::list` implementations.
They are **not** a performance claim.

## Environment

| | |
|---|---|
| Machine | Apple M4 Max (MacBook Pro), on AC power |
| OS | macOS 26.3.1 |
| Compiler | Apple Clang 17.0.0 (clang-1700.4.4.1) |
| Build | `release` preset: `-O3 -DNDEBUG`, no `-mcpu=native`, libc++ |
| Harness | Google Benchmark 1.9.4, median of 5 repetitions |
| Isolation | None: no core pinning or frequency control (not available on macOS) |

**Not yet measured:** Linux on Zen 5 with hardware counters. Phase 3 makes
that the primary platform (see roadmap).

Reproduce with:

```bash
cmake --preset release && cmake --build --preset release
./build/release/benchmarks/hte_benchmarks \
  --benchmark_filter='L2|AddCancel|RestThen|MixedFlow' \
  --benchmark_repetitions=5 --benchmark_report_aggregates_only=true
```

## L2 market-data book (`L2Book`)

| Benchmark | Median | Notes |
|---|---|---|
| `BM_L2ApplyDelta/10` | 16.7 ns | 10 levels per side |
| `BM_L2ApplyDelta/100` | 24.3 ns | 100 levels per side |
| `BM_L2ApplyDelta/1000` | 29.1 ns | 1000 levels per side |
| `BM_L2BestBidAsk` | 1.2 ns | Both sides |
| `BM_L2Depth10` | 7.1 ns | Copy the top 10 bid levels |

The delta workload is concentrated near the touch (geometric distance,
p = 0.3). About 20% of deltas remove a level; the rest update or re-add one.
Cost grows with depth because of `std::map`'s O(log n) lookups and node
allocation on re-add.

## Matching engine (`ReferenceMatchingEngine`)

| Benchmark | Median | Notes |
|---|---|---|
| `BM_AddCancelPassive/1` | 44.5 ns per request | Add then cancel; book prefilled with 1 level per side × 4 orders |
| `BM_AddCancelPassive/10` | 43.2 ns per request | 10 levels |
| `BM_AddCancelPassive/100` | 50.0 ns per request | 100 levels |
| `BM_AddCancelPassive/1000` | 59.1 ns per request | 1000 levels |
| `BM_RestThenFill` | 61.7 ns per request | Rest at the touch, then fully fill it with an IOC |
| `BM_MixedFlowThroughput` | **23.6 M requests/s** (42.4 ms per 10⁶) | Mixed flow, see below |

### Latency distribution (mixed flow, 10⁶ requests)

| p50 | p90 | p99 | p99.9 | max |
|---|---|---|---|---|
| 42 ns | 83 ns | 84 ns | 125 ns | 14.3 µs |

**Measurement caveat:** each request is timed individually with
`std::chrono::steady_clock`. On Apple Silicon this clock ticks at 24 MHz
(41.67 ns resolution), so values below about 100 ns are quantized to multiples
of about 42 ns. Clock-read overhead is included. These percentiles mainly
bound the tail. Phase 3 will use a cycle counter on Linux x86 for fine
resolution.

**Mixed-flow workload** (`benchmarks/common/workload.hpp`, seed 12345):
- One instrument, mid 100.00, tick 0.01, lot 0.001
- 45% passive GTC limit orders, 1–20 ticks from mid on their own side
- 10% aggressive IOC limits, 0–2 ticks through mid
- 45% cancels of random previously issued orders. Some of those orders have
  already been filled, which exercises the reject path.
- The book stays roughly stationary, ending at about 1.2k resting orders.

## Observations to investigate in Phase 3

- **Allocation on every add.** Each resting order allocates a `std::list`
  node, a hash-index node and, for a new price, a `std::map` node. Preallocated
  pools should remove all of these allocations.
- **Tail outliers (max 14 µs)** are consistent with allocator slow paths and
  `unordered_map` rehashing. In an earlier unbalanced run (book grew to 183k
  orders) the max was about 0.8 ms. These need confirming with a profiler
  before acting on them.
- **Level aggregation is O(orders in level).** `best_bid` and `depth` walk the
  list to sum quantities. An optimized engine should maintain per-level totals.
- **Depth sensitivity:** add+cancel cost rises 33% from 10 to 1000 levels
  (O(log n) map). Dense tick-indexed arrays or bitmaps should flatten this.
