# Phase 6: deterministic replay and threading model

Environment as in [../benchmarking.md](../benchmarking.md): Ryzen 9 9950X
(Zen 5), Ubuntu 24.04.5, GCC 13.3, `-O3`, boost on, threads pinned with
`pthread_setaffinity_np`.

CPU topology used for pairings:

| Pair | Relationship |
|---|---|
| 2, 18 | SMT siblings: same physical core, shared L1/L2 |
| 2, 3 | Different cores on the same CCD (shared 32 MB L3) |
| 2, 10 | Different CCDs (separate L3, connected through Infinity Fabric) |

## 1. Deterministic replay

`hte_replay` drives recorded Coinbase logs through `ReplayLoop` on a
`SimulatedClock`. The `DeterminismProbe` handler maintains L2 books, fires a
snapshot timer every simulated second, and fingerprints every callback (the
event bytes, the simulated time at delivery, and book state at each timer).

Recording: three rotated files (two reconnects), 248,477 normalized events,
410 s of simulated time.

| Run | Source | Fingerprint | Events | Timers |
|---|---|---|---|---|
| 1 | recorded normalized events | `068dcda6b15ee09a` | 248,477 | 410 |
| 1 | raw messages, re-normalized | `068dcda6b15ee09a` | 248,477 | 410 |
| 2 | recorded normalized events | `068dcda6b15ee09a` | 248,477 | 410 |
| 2 | raw messages, re-normalized | `068dcda6b15ee09a` | 248,477 | 410 |

All four fingerprints are identical. That shows two things: replay is
deterministic, and re-normalizing the raw venue messages reproduces the
recorded normalized stream exactly through the whole event and timer
pipeline. In a debug build, replay ran at roughly 370–550× real time.

## 2. SPSC queue between pinned threads (`hte_spsc_bench`)

Throughput: 200 M items for 8-byte items, 50 M for 64-byte items. Two runs
per configuration agreed within about 5%.

| Pair | 8 B, `try_pop` | 8 B, `pop_batch` | 64 B, `pop_batch` |
|---|---|---|---|
| SMT siblings (2,18) | 199 M/s (5.0 ns) | **1,123 M/s (0.9 ns)** | 98 M/s |
| Same CCD (2,3) | **386 M/s (2.6 ns)** | 433 M/s (2.3 ns) | 117 M/s |
| Cross CCD (2,10) | 142 M/s (7.0 ns) | 43 M/s (23 ns) | 28 M/s |

Round trip: a ping-pong through two queues, 5 M round trips, serialized
`rdtsc` with ~10 ns resolution and overhead included.

| Pair | RTT p50 | p90 | p99 | p99.9 |
|---|---|---|---|---|
| SMT siblings (2,18) | 70 ns | 90 ns | 110 ns | 130 ns |
| Same CCD (2,3) | 130 ns | 150 ns | 170 ns | 180 ns |
| Cross CCD (2,10) | **441 ns** | 601 ns | 782 ns | 872 ns |

Observations:

- Crossing CCDs more than triples the round trip (one-way about 220 ns vs
  about 65 ns within a CCD). Latency-critical thread pairs must share a CCD.
- `pop_batch` is a large win on SMT siblings but is **3× worse across CCDs**
  for small items. Hypothesis (not yet verified with counters): draining the
  ring makes producer and consumer work on the same cache lines at its
  frontier, and each line transfer is far more expensive across CCDs.
  Possible remedies to measure: batch only once a minimum fill is reached,
  or have the producer publish its index in batches.

## 3. Run-to-completion vs pipelined, on real data

The workload is the full Nasdaq ITCH day from Phase 5 (368 M messages, warm
page cache).

- **Run-to-completion:** one pinned thread frames, decodes and maintains the
  book.
- **Pipelined:** a producer thread frames and decodes, then forwards
  book-affecting messages as 32-byte `BookOp`s through an
  `SpscQueue<BookOp, 65536>`. The consumer thread owns the book and drains
  the queue in batches of 64.

Every run had zero book violations and ended with 0 live orders.

| Configuration | Full day (two runs) | Throughput | vs run-to-completion |
|---|---|---|---|
| **Run-to-completion, CPU 2** | **18.28 / 18.24 s** | **20.2 M msg/s** | — |
| Pipelined, same CCD (2→3) | 18.12 / 17.96 s | 20.4 M msg/s | ~1% faster (≈ noise) |
| Pipelined, SMT siblings (2→18) | 24.57 / 24.25 s | 15.1 M msg/s | 33% slower |
| Pipelined, cross CCD (2→10) | 25.56 / 28.14 s | 13.1–14.4 M msg/s | 40–54% slower |

In every pipelined run the producer found the queue full over a billion
times, so the book thread is the bottleneck. Decoding is 6.6 of the
49.6 ns/message (Phase 5), which caps the possible gain at about 13%. The
queue operations and the transfer of each 32-byte op between cores use up
most of that gain.

**Conclusion and design decision:** the engine core is **run-to-completion
on a single pinned thread**. Threads are used only to keep blocking work
(network I/O, TLS, disk) off the core thread, connected by SPSC queues, with
the two threads on the same CCD and never on SMT siblings. A pipeline stage
is worth adding only when it removes a large share of the bottleneck
thread's work.

## Reproduce

```bash
./build/release/apps/hte_replay data/coinbase --source both --repeat 2
./build/release/benchmarks/hte_spsc_bench --cpus 2,3 --items 200000000 [--batch] [--payload 64]
./build/release/benchmarks/hte_spsc_bench --cpus 2,3 --mode pingpong --items 5000000
./build/release/apps/hte_itch_replay FILE --cpu 2 --max-orders 2097152
./build/release/apps/hte_itch_replay FILE --pipeline 2,3 --max-orders 2097152
```

## Limitations

- Only the Coinbase recordings available so far were replayed (minutes, not
  days). The 72-hour soak run will provide a longer test.
- The `pop_batch` cross-CCD regression is explained only by a hypothesis.
- The pipeline transfers fixed 32-byte ops. Producer-side batching and
  smaller ops are untested.
- `LiveLoop` isn't yet wired into the recorder or any app (planned for
  paper trading). Its tests cover ordering, timers and stopping.
