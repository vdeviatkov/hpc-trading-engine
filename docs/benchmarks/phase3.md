# Phase 3: optimized matching engine

Compares `ReferenceMatchingEngine` (Phase 2: `std::map` + `std::list` +
`std::unordered_map`) with `PooledMatchingEngine` (Phase 3). Both produce
identical report streams and book states. This was verified by differential
tests over 10⁸ random operations on Linux; see
[roadmap Phase 3](../roadmap.md#phase-3-optimized-bookmatching-and-linux-benchmarks-).

Methodology and environment are in [../benchmarking.md](../benchmarking.md).
Unless noted, numbers are from the **reference machine**: Ryzen 9 9950X,
Ubuntu 24.04.5, GCC 13.3.0, `-O3`, pinned to CPU 2 with its SMT sibling idle,
boost on, and the median of 5 repetitions.

## 1. Profile of the reference engine (before)

`perf record`, mixed flow, Zen 5:

| Share | Symbol |
|---|---|
| 17.8% | `ReferenceMatchingEngine::rest` (map lookup, list and hash node insertion) |
| 14.8% | `ReferenceMatchingEngine::remove_resting` |
| 11.8% | `ReferenceMatchingEngine::submit` |
| 7.2% | `ReferenceMatchingEngine::match` |
| 5.9% | `ReferenceMatchingEngine::cancel` |
| **18.7%** | **allocator**: `_int_free` 6.5%, `malloc` 5.2%, `free` 3.9%, `operator new` 3.1% |
| 3.3% | `unordered_map` erase |

Counters: 220 cycles and 478 instructions per request, IPC 2.17, **3.5 branch
misses per request**, and about 2.2 L1D misses per request. The working set
fits in L2, so allocation and pointer-chasing control flow dominate, not
memory bandwidth.

## 2. Design of the pooled engine

| Cost in the reference engine | Pooled engine |
|---|---|
| Heap allocation per add (list node, hash node, map node) | Preallocated order and level pools with free lists. **Zero allocations** in submit, cancel and replace, verified by `hte_alloc_tests` |
| `std::list` FIFO per level | Intrusive doubly linked FIFO through 32-byte pool nodes (O(1) unlink) |
| Level quantity summed by walking the list | Running `total` per level, so best level, depth and FOK checks are O(levels) |
| `std::map` per side | Flat vector of `{key, level}` per side, sorted with the best price at the back (key = price for bids, −price for asks). Lookups scan the last 8 entries, then binary search |
| `std::unordered_map` (chained, rehashing) | Fixed-capacity open addressing with linear probing and backward-shift deletion (no tombstones, no rehash) |

The capacity rule is deterministic and checked before any state change: a
GTC order is rejected with `CapacityExceeded` if the pool is full, or if it
needs a new level on a full side.

## 3. Results: Zen 5 / Linux

### Throughput and hardware counters (mixed flow, 10⁶ requests per iteration)

| Engine | Throughput | ns/req | cycles/req | instr/req | IPC | branch miss/req | L1D miss/req |
|---|---|---|---|---|---|---|---|
| Reference | 25.1 M/s | 39.9 | 220 | 478 | 2.17 | 3.55 | 2.25 |
| **Pooled, 64K capacity** | **46.5 M/s** | **21.5** | **119** | **312** | **2.63** | **1.89** | **1.88** |
| Pooled, 1M capacity | 21.8 M/s | 45.8 | 250 | 312 | 1.25 | 1.88 | 2.05 |

**1.85× throughput** at the same final book state (160 resting orders, about 1k
during the run). There are 35% fewer instructions, 47% fewer branch misses and
higher IPC.

### Microbenchmarks (ns per request)

| Benchmark | Reference | Pooled 64K | Speedup |
|---|---|---|---|
| Add + cancel, 1 level per side | 44.8 | 21.0 | 2.1× |
| Add + cancel, 10 levels | 34.0 | 22.2 | 1.5× |
| Add + cancel, 100 levels | 38.2 | 23.9 | 1.6× |
| Add + cancel, 1000 levels | 40.9 | 26.5 | 1.5× |
| Rest at touch, then IOC fill | 47.2 | 30.3 | 1.6× |

### Per-request latency (mixed flow, 10⁶ requests, 3 runs)

Timer: serialized `rdtsc`, resolution about 10.02 ns, overhead 10–20 ns
included in the samples. Values are quantized to that resolution (see
benchmarking.md).

| Engine | p50 | p90 | p99 | p99.9 | p99.99 | max (3 runs) |
|---|---|---|---|---|---|---|
| Reference | 60 ns | 70 ns | 90 ns | 130 ns | 481–501 ns | 4.3–26.6 µs |
| **Pooled 64K** | **40 ns** | **50 ns** | **60–70 ns** | 120–130 ns | **351–401 ns** | 8.0–15.3 µs |

The max is OS noise on a core that isn't isolated and varies widely from run
to run. p99.9 is about the same for both engines and is likely dominated by
the same noise and timer quantization, not by the engine.

## 4. Measured design trade-offs

Each alternative was implemented temporarily and measured on the mixed flow
(cycles per request, median of 3), then reverted unless adopted.

| Experiment | Pooled 64K | Pooled 1M | Decision |
|---|---|---|---|
| Baseline: fmix64 hash, 8-entry back scan | 120 | 250 | Adopted |
| Identity hash (`id & mask`) | 123 | **124** | **Not adopted.** It fixes large-capacity locality for *sequential* ids, but probe chains are unbounded for strided ids (e.g. `strategy << 48 \| seq` patterns) |
| Pure binary search (no back scan) | 126 | 257 | Not adopted |
| 32-entry back scan | **114** | 250 | **Not adopted:** −5% on the 20-level mixed flow, but **+14% on deep books** (add + cancel at 1000 levels: 26.3 → 30.0 ns) |

### Capacity is a performance parameter

At 1M capacity the order index is 2M slots × 16 B = 32 MB. With a
mixing hash, the ~1k live orders are scattered across the whole table, so
index probes miss L2 and the dTLB. IPC halves (2.63 → 1.25) with the same
instruction count, and throughput drops below the reference engine. The
identity-hash experiment confirms that the cause is index locality.
**Size `max_orders` to the expected working set.** Larger capacities need a
locality-preserving index or huge pages (not yet evaluated).

On Apple M4 Max (secondary platform) the 1M penalty is much smaller, at
36.3 M/s versus 49.8 M/s for 64K. That's plausibly the larger L2 and 16 KB
pages, though not verified with counters.

## 5. Profile of the pooled engine (after)

`perf record`, mixed flow, Pooled 64K, Zen 5:

| Share | Symbol |
|---|---|
| 20.0% | `submit` (validation, dispatch) |
| **18.8%** | **`lower_bound` (level lookup in the sorted side vector)** |
| 13.5% | `match` |
| 12.2% | `remove_order` |
| 12.0% | `rest` |
| 10.8% | Benchmark loop (variant dispatch over requests) |
| 7.5% | `cancel` |

The allocator no longer appears. Level lookup is now the largest single cost.

## 6. Secondary platform: Apple M4 Max / macOS 26.3

Apple Clang 17, `-O3`, median of 3, not pinned. Latency timer resolution is
41.67 ns, so latency percentiles are omitted.

| Benchmark | Reference | Pooled 64K | Pooled 1M |
|---|---|---|---|
| Mixed flow throughput | 24.6 M/s | **49.8 M/s** (2.0×) | 36.3 M/s |
| Add + cancel, 1000 levels | 57.7 ns | 26.2 ns | — |
| Rest then fill | 61.4 ns | 24.8 ns | — |

## 7. Limitations and next steps

- **Level lookup** (19% of cycles) is the next target. A tick-indexed dense
  level array with a hierarchical bitmap for best-price search would make
  lookup O(1). It needs a bounded price window per instrument and is the
  natural next experiment.
- **Large-capacity locality:** evaluate huge pages (`madvise(MADV_HUGEPAGE)`)
  for the pools and index, and an index layout that keeps live orders compact.
- **Workload realism:** synthetic flow around a fixed mid. Re-measure on
  replayed Coinbase order flow once recording exists (Phase 4). The `L2Book`
  optimization is deferred until then for the same reason.
- **Noise:** results were taken with boost on and no isolated cores. Tighter
  tail measurements need `isolcpus`/`nohz_full` and boost off.
- **Cold-cache** and multi-instrument interleaving aren't measured yet.
