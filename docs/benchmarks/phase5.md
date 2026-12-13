# Phase 5: ITCH decoding and L3 book on a full trading day

A real-data workload: Nasdaq TotalView-ITCH 5.0 sample for **2019-01-30**,
368,366,634 messages, 11.25 GB uncompressed. See
[../adapters/nasdaq_itch.md](../adapters/nasdaq_itch.md) for the format and
data provenance, and [../benchmarking.md](../benchmarking.md) for
methodology.

**Environment:** Ryzen 9 9950X (Zen 5), Ubuntu 24.04.5, GCC 13.3, `release`
preset (`-O3`), pinned to CPU 2 (SMT sibling idle), boost on. The file is
memory-mapped and **resident in the page cache** (warm). Disk I/O is not
measured. Single thread. The measurement boundary is BinaryFILE framing,
decode and book maintenance in process. Results were reproducible to within
±0.5% across repeated runs.

## Correctness on the full day

| Check | Result |
|---|---|
| Decode errors (bad length / unknown type) | 0 / 0 |
| E/C/X/D/U referencing an order not on the book | 0 |
| Over-fills, duplicate references, invalid sides | 0 / 0 / 0 |
| Live orders at end of day | **0** (every add balanced) |
| Crossed books at 04:00, 09:29, 09:30:30, 12:00, 16:00:30, 19:00 | 0 at every checkpoint |
| End-of-run structural audit | all invariants hold |

The same results hold for every index variant below.

## Throughput (full day, no per-message timing)

| Mode | Time | Messages/s | ns/msg | cycles/msg | instr/msg |
|---|---|---|---|---|---|
| Decode only | 2.43 s | **151.8 M** | 6.6 | — | — |
| Decode + L3 book (paged index, default) | 18.3 s | **20.1 M** | **49.7** | 283 | 292 |

Decode-only throughput is 4.6 GB/s of ITCH input.

## Per-message latency (serialized `rdtsc`)

| Mode | p50 | p90 | p99 | p99.9 | p99.99 | max |
|---|---|---|---|---|---|---|
| Decode only | 20 ns | 30 ns | 30 ns | 30 ns | 671 ns | 438 µs |
| Decode + book | 60 ns | 140 ns | 391 ns | 651 ns | 1.41 µs | 238 µs |

The timer resolution is about 10 ns on this CPU, and its overhead (about
10 ns) is included. Serializing every message also costs throughput: the
timed run averages 94 ns/msg vs 50 ns untimed, because the fences stop the
CPU overlapping consecutive messages. Use the throughput table for averages.
Maxima are OS noise (no isolated cores).

## Order-reference index: measured alternatives

ITCH order reference numbers are assigned in increasing order. This day used
329 M of them, with at most 1.74 M live at once. Four index designs were
measured; all produced identical book results.

| Index | Pool capacity | Time | ns/msg | cycles/msg | instr/msg | dTLB miss/msg | Index memory |
|---|---|---|---|---|---|---|---|
| **Paged direct-mapped, 64K-slot pages (default)** | 2M | **18.3 s** | **49.7** | **283** | 292 | 1.24 | 1.25 GB |
| Paged direct-mapped, 4K-slot pages | 2M | 18.9 s | 51.3 | 292 | 294 | 1.38 | 1.14 GB |
| Open addressing, identity hash | 16M | 22.5 s | 61.2 | 351 | 299 | 0.99 | 512 MB |
| Open addressing, fmix64 hash | 16M | 31.7 s | 86.1 | 494 | 322 | 2.19 | 512 MB |
| Open addressing, fmix64 hash | 2M | 34.9 s | 94.6 | 538 | 341 | 2.33 | 64 MB |
| Open addressing, identity hash | 2M | **358.6 s** | **973.6** | 5,500 | **23,300** | — | 64 MB |

Findings:

- **Identity hashing has a 16× cliff.** With a table only about 2× the live
  set, dense increasing references fill long contiguous runs. Once new
  references wrap around the table they probe through runs still occupied
  by long-lived orders: about 23,000 instructions per message. The same
  hash is fast at 16M capacity. A data-dependent cliff like this rules it out
  as a default (the risk was noted in Phase 3; this is the first real data
  that triggers it).
- **fmix64 is robust but scatters**: about 75% slower than the paged index,
  with twice its dTLB misses.
- **The paged direct-mapped index is fastest**, with no hashing, no probing
  and no cliff. Its cost is memory proportional to the day's *reference
  range* (about 4 bytes per reference number). Smaller pages barely reduce
  it, because long-lived orders created throughout the day keep slots live
  across almost the whole range. For a memory-constrained deployment, fmix64
  at peak capacity (64 MB) is the fallback.

## Profile (paged index)

`perf record`, decode + book:

| Share | Symbol |
|---|---|
| 29.6% | Replay loop: framing, decode and index lookups (inlined) |
| **23.3%** | **`lower_bound_from_back`: price-level lookup in the sorted level vector** |
| 20.0% | `add` |
| 18.5% | `remove` |

As in Phase 3, level lookup is the largest single cost. A tick-indexed
level structure (bounded price window per stock plus a bitmap for the best
price) is the next optimization target.

## Reproduce

```bash
cmake --preset release && cmake --build --preset release
cat 01302019.NASDAQ_ITCH50 > /dev/null            # warm the page cache
taskset -c 2 ./build/release/apps/hte_itch_replay 01302019.NASDAQ_ITCH50 --mode parse
taskset -c 2 ./build/release/apps/hte_itch_replay 01302019.NASDAQ_ITCH50 --max-orders 2097152 --audit
taskset -c 2 ./build/release/apps/hte_itch_replay 01302019.NASDAQ_ITCH50 --max-orders 2097152 --latency
taskset -c 2 ./build/release/apps/hte_itch_replay 01302019.NASDAQ_ITCH50 --index mix --max-orders 2097152
```

## Limitations

- Warm page cache only; cold-file and disk throughput are not measured.
- A single day was measured. Other days have different peak orders and
  reference ranges, so the paged index's memory will differ.
- Boost was on and no cores were isolated. Maxima reflect OS noise.
- Only Linux/Zen 5 was measured (the data lives on that machine).
