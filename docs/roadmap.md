# Roadmap

Each phase must deliver working code, unit and integration tests, updated
architecture docs, reproducible build instructions, benchmarks where
relevant, and documented limitations. A phase is complete only when its
acceptance criteria are verified by tests that actually ran.

Status legend: ✅ done · 🚧 in progress · ⬜ not started

## Priorities

The order below favours **depth in the trading core** over breadth:

1. **Order book, matching and market data come first.** They are the core of
   the system and the most relevant work for low-latency roles. Python, ML and
   strategies come after the core loop works end to end. Live trading is
   optional.
2. **Start recording market data early.** Historical L2 crypto data is not
   free and can't be recorded retroactively. Recording starts in Phase 4 and
   runs continuously from then on, so backtests in Phase 8 have months of
   data to use.
3. **Crypto drives the order book work.** Coinbase provides L2 depth. Alpaca's
   free plan provides IEX data only, with no depth, so the equities side
   targets medium-frequency strategies on bars and quotes and is added later
   (Phase 9).
4. **Benchmark on real data.** Nasdaq ITCH (Phase 5) gives a realistic L3
   workload instead of only synthetic order flow.
5. **Linux is the source of truth for performance numbers.** Published
   benchmarks come from the Zen 5 Linux machine using `perf` and hardware
   counters. macOS is for development and secondary comparison.

| #  | Phase                                         | Status |
|----|-----------------------------------------------|--------|
| 1  | Foundation and financial primitives           | ✅     |
| 2  | Reference order book and matching engine      | ✅     |
| 3  | Optimized book/matching and Linux benchmarks  | ✅     |
| 4  | Coinbase market data and recorder             | 🚧     |
| 5  | Nasdaq ITCH parser and L3 book                | ✅     |
| 6  | Event loop, deterministic replay, threading   | ✅     |
| 7  | OMS, portfolio and risk                       | ✅     |
| 8  | Simulated exchange and backtesting            | ✅     |
| 9  | Alpaca market data (US equities)              | ✅     |
| 10 | Python bindings and research tooling          | ✅     |
| 11 | Strategy research                             | ✅     |
| 12 | Paper trading                                 | ✅     |
| 13 | Optional live trading                         | ⬜     |

**Portfolio checkpoints** (points where the project is worth presenting):
after Phase 3 (published book/matching benchmarks), after Phase 5
(real-data ITCH throughput and latency), and after Phase 8 (an end-to-end,
deterministic backtest on self-recorded data).

---

## Phase 1: Foundation and financial primitives ✅

- ✅ CMake + Ninja presets (debug, release, relwithdebinfo, asan, tsan), Conan 2 recipe, FetchContent fallback
- ✅ Warnings-as-errors on GCC/Clang; ASan+UBSan and TSan presets
- ✅ GitHub Actions: Linux GCC 14 / Clang 20, macOS Apple Clang, Conan job, format check
- ✅ Strong IDs (`InstrumentId`, `OrderId`)
- ✅ Checked int64/int128 arithmetic with explicit rounding modes
- ✅ Fixed-point `Price`/`Quantity`/`Amount` (1e-9), `notional`, tick/lot rounding
- ✅ Exact decimal parsing and formatting
- ✅ Instrument metadata, validation and registry
- ✅ Normalized market event types
- ✅ Real and simulated clocks
- ✅ Unit tests and baseline microbenchmarks

**Acceptance:** all presets build warning-free and all tests pass under ASan/UBSan.
Verified locally on macOS ARM64 with Apple Clang 17, Homebrew GCC 16 and
Homebrew LLVM 21, and with the Conan path. Linux CI is configured but has not
run yet; the first push to GitHub will exercise it.

**Known limitations:**
- No exchange trading calendar yet (sessions, holidays, early closes).
  `SessionType` only distinguishes 24/7 from exchange-session instruments.
- Value range is limited to ±9.2e9 units at 1e-9 precision (see architecture.md).
- Instrument reference data isn't loaded from venues yet.
- No per-currency money type. `Amount` is currency-agnostic, so callers must
  track the currency.

## Phase 2: Reference order book and matching engine ✅

- ✅ L2 market-data book (`L2Book`): explicit state machine (awaiting
  snapshot, snapshotting, valid, invalid), snapshot and delta application,
  fail-closed on malformed input, best bid/offer, depth, crossed-book
  detection, last receive time
- ✅ `BookSnapshotEndEvent` added to normalized events (an empty snapshot needs an explicit end)
- ✅ Reference matching engine (`ReferenceMatchingEngine`): price-time
  priority; limit and market orders; GTC, IOC and FOK; cancel; replace
  (priority kept only for same price and non-increasing quantity; a crossing
  replace executes); partial fills; multiple instruments; tick, lot and
  minimum validation
- ✅ `find_invariant_violation()`: no crossed resting book, no empty levels,
  positive leaves, index consistent with books
- ✅ Lifecycle tests for every request type and outcome (31 matching and 17 L2 book tests)
- ✅ Randomized differential test against an independent naive matcher:
  10⁶ operations (5 seeds × 200k), identical report streams required,
  invariants and per-order quantity conservation checked
- ✅ Baseline benchmarks and report: [benchmarks/phase2-baseline.md](benchmarks/phase2-baseline.md)

**Acceptance:** met. Every order lifecycle transition is tested. The
randomized differential test finds no divergence or invariant violation over
10⁶ operations. It was mutation-checked: four injected bugs (LIFO queue, the
priority-retention boundary, FOK sufficiency off-by-one, wrong trade price)
were each detected within 100 operations. All presets pass, including ASan,
UBSan and TSan, as do Homebrew GCC 16 and LLVM 21. A baseline benchmark
report is committed.

**Known limitations:**
- No self-trade prevention (orders carry no owner/account yet).
- Order ids are unique only among *resting* orders. Reuse of completed ids
  is accepted, and preventing it is the OMS's job.
- No stop orders, iceberg/hidden quantity, post-only, minimum quantity or
  auctions.
- The engine has no clock. Timestamps and latency are added by the
  simulated exchange (Phase 8).
- `L2Book` does not validate tick alignment of venue prices (it trusts the
  venue). Sequence-gap detection is the adapter's job (Phase 4).
- Benchmarks so far are macOS only, with 41.67 ns timer resolution for
  per-request latency.

## Phase 3: Optimized book/matching and Linux benchmarks ✅

- ✅ Profiled the reference engine on Zen 5 Linux (`perf record`, hardware
  counters). About 19% of cycles went to the allocator and 3.5 branch misses
  per request.
- ✅ `PooledMatchingEngine`: preallocated order and level pools, intrusive
  FIFO lists, per-level running totals, flat sorted level vectors (best at
  the back), and a fixed-capacity open-addressing `OrderIndex` with
  backward-shift deletion. Deterministic `CapacityExceeded` rejection.
- ✅ The lifecycle tests are typed and run against both engines (31 × 2).
- ✅ Differential test against the reference engine: identical reports, book
  state and depth. Order-index property test against `std::map` at full load.
- ✅ Zero heap allocations on submit, cancel and replace, verified by a
  dedicated test that replaces `operator new` and checks itself against the
  reference engine.
- ✅ Benchmark methodology ([benchmarking.md](benchmarking.md)): core pinning,
  in-benchmark `perf_event_open` counters, an `rdtsc` latency timer with
  documented resolution, and portable seeded workloads.
- ✅ Results and measured trade-offs: [benchmarks/phase3.md](benchmarks/phase3.md)
- ✅ Portable RNG (`hte/core/random.hpp`). Phase 2 workloads used
  implementation-defined std distributions and differed between macOS and Linux.

**Acceptance:** met.
- The differential test passed **10⁸ random operations** (5 seeds × 20M) on
  Linux; the default test run does 10⁶.
- Mutation check: five injected bugs (amend total, scan boundary,
  backward-shift condition, FIFO link, capacity check) were all caught.
- Zero hot-path allocations verified.
- The report includes hardware, OS, compiler, flags and measurement
  boundaries.
- All presets pass, including ASan/UBSan (Linux and macOS) and TSan, as do
  GCC 13 (Linux), GCC 16 and LLVM 21.

**Result (Zen 5):** mixed-flow throughput went from 25.1 to **46.5 M
requests/s (1.85×)**. Cycles per request fell from 220 to 119, and per-request
p50 from 60 to 40 ns, p99 from 90 to 60–70 ns, and p99.99 from about 490 to
about 380 ns.

**Known limitations:**
- Only one level-index structure was implemented (a sorted vector). The
  dense tick array and hierarchical bitmap are not done yet. The post-change
  profile shows level lookup is now the top cost (19%), so it's the next
  experiment.
- Performance depends on capacity: at 1M orders the 32 MB index loses
  locality and is slower than the reference engine. Size capacity to the
  working set (details in the report).
- `L2Book` is not optimized yet. That's deferred until it can be tuned on
  real Coinbase deltas (Phase 4).
- Latency timer resolution is about 10 ns on Zen 5. Boost was on and no cores
  were isolated, so max latency is OS noise.

## Phase 4: Coinbase market data and recorder 🚧

Everything is implemented and verified except the 72-hour unattended soak
run, which has to happen on an always-on machine.

- ✅ Protocol implemented strictly from official docs (WebSocket overview,
  channels, rate limits, AsyncAPI spec, Get Public Product). Sources and
  observed behaviour are in [adapters/coinbase.md](adapters/coinbase.md).
- ✅ `coinbase::FeedHandler`:
  - level2 snapshot and updates go to Reset, levels and SnapshotEnd, then
    Delta updates;
  - trades are emitted with the aggressor inverted from the documented maker
    side; snapshot trades are skipped;
  - per-connection `sequence_num` validation;
  - fails closed: books reset and the recorder reconnects on a gap,
    reordering, malformed data or a venue error.
- ✅ Reference data loaded from the venue (`parse_product`), never hardcoded.
- ✅ TLS WebSocket client: verified TLS 1.2+, stale-feed timeout,
  exponential backoff with jitter, graceful stop. HTTPS client with a hard
  deadline (async I/O, because Beast ignores timeouts on synchronous
  operations).
- ✅ Versioned binary event log with per-record CRC-32C, truncation and
  corruption detection, no overwrite, and an explicit little-endian codec.
- ✅ `hte_market_recorder`: raw-first recording, normalized events,
  annotations, self-contained rotated files, disk budget, fail-closed on
  write errors, health log, SIGINT/SIGTERM.
- ✅ `hte_log_inspect --verify-replay`: re-normalizes the raw stream and
  requires byte-identical normalized events.
- ✅ Offline tests from synthetic, schema-shaped fixtures (no recorded venue
  data committed):
  - RFC 3339 parsing; CRC-32C vectors;
  - codec round trips;
  - every truncation point and every flipped byte detected;
  - product parsing; feed-handler semantics;
  - gap, reorder and disconnect leading to reset and resync, driven through
    real `L2Book`s.
- ✅ Opt-in live integration test (`-DHTE_ENABLE_NETWORK_TESTS=ON`, label
  `network`).
- ⬜ **72-hour unattended run** on the Linux machine (see below).

**Verified so far (2026-12-13):**
- **Live recordings:**
  - macOS: 45 s, 150 s (with 2 rotations, i.e. reconnects), plus an ASan+UBSan
    run.
  - Linux: 30 s.
  - BTC-USD, ETH-USD and SOL-USD synchronized from snapshots, books valid and
    uncrossed, **0 sequence gaps**.
  - Every file replays **deterministically**, e.g. 92,292 of 92,292 normalized
    events reproduced from 2,265 raw messages.
- **Mutation check:** five injected feed-handler bugs (no sequence check,
  aggressor not inverted, no reset on gap, snapshot trades emitted, updates
  before snapshot applied) were all caught.
- **Builds and tests:**
  - 199 tests pass on Apple Clang, GCC 16, LLVM 21, GCC 13 (Linux, with the
    fetched Boost) and the Conan path.
  - ASan/UBSan and TSan pass (197; the allocation tests are excluded under
    sanitizers).
- **Empirical protocol finding:** `sequence_num` is per connection across all
  channels, starting at 0. This settles a contradiction between two official
  doc pages.

**Remaining acceptance item:** run the recorder unattended for at least 72
hours and confirm with `hte_log_inspect --verify-replay` that every file is
intact. Every disconnect or gap must appear as an annotation (i.e. no loss
it can't detect).

**Known limitations:**
- Single-threaded recorder (fine at about 50 msg/s; the threading design is
  Phase 6).
- Each rotation or reconnect leaves a short coverage gap (about 1 s),
  annotated in the log.
- No book checksum exists in this feed. Integrity relies on sequence
  continuity and snapshot resync.
- Recordings aren't compressed (about 5 GB/day for three products with
  defaults).
- Live behaviour under real outages (stale timeout, venue disconnects) has
  only been exercised through forced reconnects. The soak run will cover
  real ones.
- `L2Book` optimization on real deltas, planned for this phase, is deferred
  until the soak data exists.

## Phase 5: Nasdaq ITCH parser and L3 book ✅

- ✅ TotalView-ITCH 5.0 decoder for all 23 message types, built from the
  official specification's offset tables. Header-only, zero-copy and
  allocation-free, with an exact length check per type.
- ✅ BinaryFILE framing reader (from the official BinaryFILE 1.00 document)
  and a memory-mapped file reader.
- ✅ L3 order book for every stock: add, execute (E/C), cancel, delete and
  replace per spec. Pool-allocated orders and levels, intrusive FIFOs, level
  totals, and fail-closed counters for inconsistent messages.
- ✅ Three order-reference index designs measured on real data. The paged
  direct-mapped index is the default.
- ✅ `hte_itch_replay`: throughput, per-message latency histogram, message
  statistics, best bid/offer snapshots, end-of-run audit.
- ✅ Tests:
  - every message type decoded from bytes built independently from the spec
    tables;
  - framing, truncation and length errors;
  - book semantics;
  - a randomized differential test against a naive model, for all index
    variants;
  - a property test of the paged index.
- ✅ Report: [benchmarks/phase5.md](benchmarks/phase5.md). Format and data
  notes: [adapters/nasdaq_itch.md](adapters/nasdaq_itch.md).

**Acceptance:** met.
- **Full day of real data** (Nasdaq sample, 2019-01-30, 368 M messages):
  - zero decode errors and zero book inconsistencies;
  - the book drains to 0 orders at end of day;
  - never crossed at any checkpoint;
  - the audit passes.
- **Throughput and latency** are published next to the Phase 3 results:
  - decode only: 151.8 M msg/s;
  - decode + book: 20.1 M msg/s (49.7 ns/msg);
  - per-message p50/p99/p99.9: 60/391/651 ns.
- **Tests and mutation check:** 235 tests pass on all compilers and on Linux
  (233 under sanitizers). Four injected bugs (wrong field offset, replace
  side, stale paged-index slot, ignored partial cancel) were all caught.

**Known limitations:**
- Historical files only (no live MoldUDP64 or SoupBinTCP).
- The ITCH book isn't yet mapped to normalized L3 `MarketEvent`s.
- The paged index uses memory proportional to the day's reference range
  (1.25 GB on the sample day). fmix64 at peak capacity (64 MB, about 75%
  slower) is the low-memory fallback.
- Level lookup (23% of cycles) is the next optimization target.
- Only warm-cache, single-day, Linux measurements so far.

## Phase 6: Event loop, deterministic replay and threading model ✅

- ✅ `EventHandler` / `EventContext`: handlers read time and schedule or
  cancel timers only through the loop, never through the wall clock.
- ✅ `TimerQueue`: deterministic (due, id) ordering, lazy cancellation.
- ✅ `ReplayLoop` on a `SimulatedClock`, with documented ordering rules: a
  timer due at time t fires before an event at t; events earlier than the
  clock (wall-clock steps) are clamped and counted; an optional end time
  drains timers.
- ✅ `LogEventSource`, which replays the recorded normalized events (a
  truncated tail is tolerated; corruption stops replay), and
  `coinbase::RawLogEventSource`, which re-normalizes the raw messages.
- ✅ `DeterminismProbe` (FNV-1a fingerprint of all callbacks) and the
  `hte_replay` app (`--repeat`, `--source both`).
- ✅ `SpscQueue`: wait-free ring with acquire/release publication, cached
  indices and cache-line separation. `pin_current_thread` and
  `set_current_thread_name` helpers.
- ✅ `LiveLoop`: real-time loop consuming an SPSC queue fed by a producer
  thread.
- ✅ Threading study: `hte_spsc_bench` (throughput and RTT across SMT,
  same-CCD and cross-CCD pairs) and a pipelined ITCH mode compared with
  run-to-completion on the full real day.
- ✅ Report: [benchmarks/phase6.md](benchmarks/phase6.md)

**Acceptance:** met.
- **Deterministic replay:** replaying the same logs twice gives identical
  fingerprints, and so does replaying raw messages vs the recorded normalized
  events (`068dcda6b15ee09a`, 248,477 events, 410 timers).
- **SPSC under TSan and stress:** a 2 M-item two-thread stress test checks
  order and payload integrity. It passes under TSan on macOS, and on Linux
  with ASLR disabled (see below). Weakening the producer's release store to
  relaxed makes TSan report a data race, so the test guards the memory
  ordering.
- **Threading comparison:** report committed. Decision: a run-to-completion
  core, with threads only for blocking I/O, paired on the same CCD.
- **Tests:** 253 tests pass on Apple Clang, GCC 16, LLVM 21 and GCC 13 on
  Linux (251 under sanitizers).

**Known limitations:**
- Linux TSan with GCC 13 aborts at startup ("unexpected memory mapping") on
  kernels with high ASLR entropy. Run the binary under `setarch $(uname -m) -R`.
  CI uses LLVM 20, whose runtime handles this itself.
- `LiveLoop` isn't yet wired into an application; the recorder remains
  single-threaded.
- The timer queue allocates when it grows beyond its high-water mark, and
  cancellation is a linear scan of pending timers.
- The cross-CCD `pop_batch` regression has only a hypothesis so far.

## Phase 7: OMS, portfolio and risk ✅

- ✅ `OrderManager` separates strategy intent, managed orders and venue
  reports. Client IDs are never reused within a session. A CRC-protected
  journal syncs requests before dispatch and reports before application.
- ✅ Pending, acknowledged, rejected, partially filled, filled, canceled
  and unknown states, including fills racing cancel and replace.
- ✅ Per-currency cash, signed average-cost positions, realized and
  unrealized P&L and separate quote-currency fees.
- ✅ Mandatory checks on submits and replacements cover account trust,
  trading status, data validity and age, instrument rules, price bands,
  quantity, notional, inventory, cash, exposure, daily loss, rate and
  unresolved execution state. A latched kill switch requests cancels.
- ✅ Offline gateway with injected request loss, rejection, lost and
  duplicate responses, ordered execution replay and status reconciliation.

**Acceptance met.** The 33 OMS and portfolio tests exercise lifecycle
transitions and risk rules. Injected losses resolve without resending a
mutation. Missing fills recover in order with their original prices and
fees. Duplicates leave quantities and cash unchanged. Repeating a failure
sequence produces byte-identical journals. A fixed-seed 10,000-fill test
checks cash and cost-basis conservation across fractional trades.

On macOS ARM64, 286 tests passed in Apple Clang debug and release and in
offline GCC 16 and LLVM 21 debug builds. ASan/UBSan and TSan each passed
284 tests. Both omit the two allocation tests.

Run the focused suite from the repository root with

```sh
cmake --preset debug && cmake --build --preset debug
ctest --preset debug -R '^(Oms|Portfolio)\.'
```

**Known limitations**

- The simulator accepts funded, long-only GTC limit orders and explicit
  fills. Market orders, IOC/FOK, latency and liquidity models are outside
  this phase. No external order endpoint exists.
- Sessions start flat and stop admitting orders at UTC day rollover.
  Account trust and current trading status come from the caller. No FX
  conversion, equity calendar or corporate actions.
- Reconciliation depends on an intact in-memory simulator history. The
  journal supports audit, with no automatic restart or retransmission.
- The correctness-first implementation retains session history, scans
  orders and performs synchronous journal I/O. OMS latency and allocation
  behavior have not been benchmarked. See [architecture](architecture.md).

## Phase 8: Simulated exchange and backtesting ✅

- ✅ Offline `hte_backtest` and `backtest::run` on the Phase 6 replay loop
  and Phase 7 OMS. L2 book, L1 quote and completed OHLCV bar inputs.
- ✅ Displayed liquidity, competing volume, partial fills, expiry,
  adverse tick slippage, basis-point fees and delayed settlement.
- ✅ Fill terms fixed at submission. Later market observations cannot
  improve a fill, supply more volume or execute a passive order.
- ✅ Net, realized and unrealized P&L, fees, turnover, exposure, maximum
  drawdown, Sharpe, Sortino and a buy-and-hold comparison.
- ✅ [Run instructions, metrics and fill assumptions](backtesting.md).

**Acceptance met.** Two release runs on a self-recorded 45-second
Coinbase log produced byte-identical reports and execution journals.
The BTC-USD run saw 762 actionable observations and nine fills. The
same output was reproduced on Apple Clang, GCC 16 and LLVM 21 debug
builds on macOS ARM64. The 15 new tests cover no look-ahead, fee
rounding, partial fills, risk rejection, input integrity and report
determinism. All 301 tests passed in debug and release, with 299 under
each sanitizer configuration.

**Known limitations**

- One instrument and UTC day per run. The example is an execution
  exercise. The short recording establishes reproducibility only.
- Competition for displayed top-of-book size is an approximation.
  No passive fills, intrabar paths, market impact or deeper-level sweeps.
  Settlement latency cannot change a reserved price or quantity.
- The final mark is the last valid bid. Ratios use irregular event-time
  returns and are unannualized. The hold comparison uses the first
  executed buy. No FX or corporate actions. Venue calendars are applied
  upstream by the Phase 9 adapter.

## Phase 9: Alpaca market data (US equities) ✅

- ✅ Paginated IEX historical quotes and raw minute bars, plus WebSocket
  quotes, minute bars and trading status. No execution routes.
- ✅ NYSE and Nasdaq core sessions from the paper calendar, including
  holidays and early closes. Streaming halts and optional independently
  sourced historical halt intervals.
- ✅ [Protocol sources, collection and replay instructions](adapters/alpaca.md)
  and synthetic, documentation-derived fixtures.

**Acceptance met.** Historical quotes and bars replayed through the
event log, Phase 8 backtester and OMS. The tests verified callback times,
fills, final marks and exact P&L on a shortened session. The 13 new tests
also cover DST, malformed input, pagination, authentication state and
halts. On macOS ARM64 all 314 tests passed in debug and release, and
312 passed under each sanitizer configuration. GCC 16 and LLVM 21 also
passed all 314 tests with networking disabled.

**Known limitations**

- One USD equity and regular session per file. Reference quantities and
  increments are supplied by the operator. Authenticated REST and
  WebSocket collection have not been verified against Alpaca.
- Historical availability is modeled at quote time or bar completion.
  A historical run without halt input models only the calendar. The
  stream cannot recover a status change before subscription.
- No corporate actions, price adjustments, symbol mapping, extended
  hours, quote-condition filtering or late bar corrections.

## Phase 10: Python bindings and research tooling ✅

- ✅ Optional nanobind extension for exact core types, batched normalized
  events and offline C++ backtests with optional scheduled limit intents.
- ✅ Bounded-batch Parquet export, lazy Polars scans and DuckDB summaries.
- ✅ Chronological splits and rolling or expanding walk-forward folds with
  optional gaps. Equal receive times stay together.
- ✅ [Setup, examples and file format](research.md). The `research`
  preset disables venue connectivity.

**Acceptance met.** The Phase 4 sample exported 92,292 events in order.
Polars and DuckDB agreed on the count. The recorded interval supplied
four complete folds with 15 seconds of training, five of validation and
five of testing. The Python and CLI BTC-USD runs matched the Phase 8
report and byte-identical journal with 762 observations and nine fills.

On macOS ARM64 the research suite passed all 317 CTest entries with
Apple Clang, GCC 16 and LLVM 21, including nine Python checks registered
as one integration suite. Debug and release each passed 316 tests.
ASan/UBSan and TSan each passed 314 tests on the native path.

**Known limitations**

- One immutable recording per conversion. Parquet contains normalized
  events and reference fields. Raw messages and annotations remain in
  the log. The converter allocates Python dictionaries per batch.
- Splits operate on in-memory frames. No automatic detection of feature
  leakage, mislabeled availability times or missing upstream messages.
- The backtester retains the single-instrument, single-day CLI limits
  and cost model. The sample verifies reproducibility only.

## Phase 11: Strategy research ✅

- ✅ Moving-average crossover, momentum, mean reversion, long-only pairs,
  volatility breakout, book imbalance and inventory-aware quoting.
- ✅ `hte_study` evaluates two validation settings per family and freezes
  all choices before testing. Every order goes through the simulated OMS.
  [Study protocol, commands and results](strategy_research.md).

**Acceptance met.** On the local Phase 4 recording all seven held-out
results were negative after costs. The CSV and 24 journals reproduced
byte for byte on Apple Clang, GCC 16 and LLVM 21. A synthetic test
changed only the test suffix and verified unchanged validation journals
and settings. On macOS ARM64 all 325 debug and release tests passed,
with 323 under each sanitizer and 326 in each compiler's research build.

**Known limitations**

- One 45-second sample with roughly 14 seconds held out. This verifies
  the procedure only. No profitability or statistical significance claim.
- The pairs variant uses separately funded long-only accounts. The
  maker's only modeled fill is an initial taker purchase. Passive fill
  quality and spread capture are unmeasured.
- One UTC day of continuous crypto L2. Optional ML signals are deferred.

## Phase 12: Paper trading ✅

- ✅ Local Coinbase simulator using public L2, the imbalance rule and the
  Phase 8 cost model. No Coinbase order route or credentials.
- ✅ One-share Alpaca paper buy through the OMS with a fixed paper host,
  separate credentials, targeted cancellation and read-only reconciliation.
- ✅ Daily loss controls, status reporting, emergency stops, disconnect
  and failure injection. [Commands and recovery](paper_trading.md).

**Offline acceptance.** The 42 new tests exercise both paper paths
including account and journal failures, stale markets, ambiguous submission,
cancel races, duplicates and mismatched snapshots. On macOS ARM64 debug
and release each passed 367 tests, each sanitizer passed 365 and the
research builds passed 368 on Apple Clang, GCC 16 and LLVM 21.

**Known limitations**

- The new network commands have not been exercised against the services.
  Offline checks do not validate broker integration or authorize live trading.
- Alpaca uses a dedicated flat account and one regular-session limit
  purchase. Unsupported fills, unresolved orders and account mismatches
  require manual review. No ongoing position management or restart recovery.
- Coinbase uses a fresh simulated account, immediate reports and one
  product per run. The Phase 4 soak remains deferred.

## Phase 13: Optional live trading ⬜

- Only after out-of-sample and paper validation, and after checking broker,
  exchange and employer restrictions
- Credential isolation, hard exposure and loss limits, explicit activation,
  and shutdown and recovery tests

---

## Deferred (not scheduled)

Revisit these once the core loop works end to end:

- Kraken adapter and cross-exchange routing or arbitrage
- Prometheus and Grafana monitoring (structured logs are enough until paper trading)
- Options, futures, margin and leveraged products
- Kernel-bypass networking experiments
