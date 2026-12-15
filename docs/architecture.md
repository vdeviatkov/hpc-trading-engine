# Architecture

This document describes subsystem boundaries and data flow. Sections marked
**(planned)** describe the target design. They aren't implemented yet and may
change as they are built.

## Guiding principle

Backtesting, paper trading and live trading run the **same** strategy, order
management, risk and portfolio code. Only three things are swapped per mode:

| Concern            | Backtest / replay            | Paper                                 | Live                          |
|--------------------|------------------------------|---------------------------------------|-------------------------------|
| Clock              | `SimulatedClock`             | `RealtimeClock`                       | `RealtimeClock`               |
| Market data source | Recorded event log / files   | Venue WebSocket                       | Venue WebSocket               |
| Execution gateway  | Simulated exchange           | Alpaca paper API / local simulator    | Alpaca live / Coinbase        |

## Data flow (target)

```
             venue-specific                     normalized, venue-independent
 ┌─────────────────────────────┐   ┌───────────────────────────────────────────────────────┐
 │ Alpaca WS/REST   Coinbase WS│   │                                                       │
 │        │              │     │   │  MarketEvent ──► Book builders (L1/L2) ──► Strategy   │
 │        ▼              ▼     │   │      │                                       │        │
 │  AlpacaAdapter  CoinbaseAdapter ─────►│                                  OrderIntent  │
 │   (parse, sequence, resync) │   │      ▼                                       ▼        │
 └─────────────────────────────┘   │  Recorder (raw + normalized)          Pre-trade risk  │
                                   │                                              │        │
 ┌─────────────────────────────┐   │                                              ▼        │
 │ Execution gateways          │◄──┼──────────────────────────────────────── OMS          │
 │ (simulated/paper/live)      │───┼──► ExecutionReport ─► OMS ─► Portfolio & accounting  │
 └─────────────────────────────┘   └───────────────────────────────────────────────────────┘
```

Adapters are the only place venue protocol details exist. Everything right
of the adapter boundary consumes normalized types from `include/hte/events/`.

## Subsystems

### Core primitives: `include/hte/core/`, `src/core/` (implemented, Phase 1)

| Header            | Contents                                                                 |
|-------------------|--------------------------------------------------------------------------|
| `strong_id.hpp`   | `StrongId<Tag, Rep>`; `InstrumentId` (u32, dense), `OrderId` (u64). Default = invalid. |
| `checked.hpp`     | `checked_add/sub/mul/div` on int64/int128 returning `std::expected`; `RoundingMode`. |
| `fixed_point.hpp` | `FixedPoint<Tag>`; `Price`, `Quantity`, `Amount`; `notional()`, `round_to_increment()`. |
| `decimal.hpp`     | Exact, allocation-free decimal parse (`parse_fixed<T>`) and format.      |
| `time.hpp`        | `Timestamp` (UTC ns since epoch), `Duration`, `MonotonicTimestamp`.      |
| `clock.hpp`       | `Clock` interface, `RealtimeClock`, `SimulatedClock`.                    |
| `side.hpp`        | `Side`.                                                                  |
| `random.hpp`      | `Rng` and portable `uniform_int` (same stream on every standard library). |
| `spsc_queue.hpp`  | Wait-free single-producer/single-consumer ring (acquire/release).        |
| `thread.hpp`      | CPU pinning, thread names, `cpu_relax()`.                                |
| `hash.hpp`        | FNV-1a 64 for determinism fingerprints.                                  |

**Fixed-point design.** All financial values are `int64` at a single
engine-wide scale of 10⁻⁹:

- One scale means `Price`, `Quantity` and `Amount` never carry mixed scales,
  comparisons are integer compares, and the binary event format is simple.
- 10⁻⁹ covers Alpaca fractional shares (up to 9 decimals), Coinbase crypto
  increments (typically ≤ 8 decimals) and sub-penny equity prices.
- Range: ±9,223,372,036.854775807 per value. That's enough for any equity or
  major crypto price, for quantities up to ~9.2 billion units, and for
  account balances up to ~9.2 billion in the quote currency.
- `notional(price, qty)` multiplies through an `int128` intermediate. Only
  the final rescaled result can overflow, and that is reported as an error.
- `Price`, `Quantity` and `Amount` are distinct types. `Price + Quantity`
  doesn't compile. Cross-type math is explicit (`notional`).
- Operators `+ - +=` abort on overflow (fail closed). `checked_*` members
  return `std::expected` for input-dependent paths.

**Limitation:** assets needing more than ~9.2e9 units (e.g. some meme tokens)
or more than 9 decimal places are out of scope. If needed later, add a
wider representation; don't change the global scale silently.

**Decimal parsing.** Venue data arrives as decimal strings (Coinbase) or JSON
numbers (Alpaca). Both are parsed from their textual form, never via
`double`. Values with more precision than 10⁻⁹ are rejected
(`PrecisionLoss`) rather than rounded.

### Clocks and time (implemented, Phase 1)

- `Timestamp` is UTC nanoseconds since the Unix epoch (`std::chrono::sys_time<ns>`).
  An epoch value in an optional field means "not provided by venue".
- Engine logic reads time only from `Clock::now()`.
- `SimulatedClock` is single-threaded and only moves forward. `advance_to`
  rejects moving backwards. The backtest driver advances it to each event's
  timestamp before dispatching the event.
- `RealtimeClock` wraps `system_clock` and may step under NTP. Latency is
  measured with `monotonic_now()` (`steady_clock`) instead. A TSC-based clock
  may come in Phase 6.

### Market reference data: `include/hte/market/` (implemented, Phase 1)

- `InstrumentSpec` holds the venue-native symbol, venue, asset class,
  base/quote asset, tick size, lot size, min quantity, min notional and
  session type (`Continuous` for crypto, `ExchangeSessions` for US equities).
- `validate(spec)`, `is_valid_price`, `is_valid_order_quantity`.
- `InstrumentRegistry` assigns dense `InstrumentId`s, so per-instrument state
  elsewhere can be flat arrays. It looks instruments up by `(Venue, symbol)`.
  It is populated at startup and read-only afterwards.
- The same pair on two venues (BTC-USD on Coinbase and on Alpaca) is two
  instruments.
- The Coinbase adapter loads product reference data over REST. The Alpaca
  adapter requires instrument increments and minimums at startup. Its
  calendar supplies regular NYSE/Nasdaq sessions, holidays and early closes.
  Session and halt changes reach the core as instrument status events.

### Normalized events: `include/hte/events/` (implemented, Phase 1)

- Every market event starts with an `EventHeader`: instrument, exchange time,
  receive time and venue sequence.
- Event types: `TradeEvent`, `QuoteEvent` (L1), `BookLevelUpdate` (L2
  aggregated level: quantity 0 removes the level), `BookResetEvent` and
  `BookSnapshotEndEvent` (bracket a snapshot; the book is invalid in
  between), `BarEvent`, `InstrumentStatusEvent`, and `TimerEvent`.
- `MarketEvent` is a `std::variant` of the market event types.
- All event types are trivially copyable fixed-size PODs. That lets them pass
  through queues and into binary logs without serialization code.
- L2 updates carry no order identity. L3 events (Nasdaq ITCH) will be added
  as separate types, not shoehorned into L2.

### Order books: `include/hte/orderbook/` (L2: Phase 2; ITCH L3: Phase 5, see below)

- `L2Book` reconstructs one instrument's aggregated price levels from
  normalized events (`BookResetEvent`, `BookLevelUpdate`,
  `BookSnapshotEndEvent`).
  - States: AwaitingSnapshot → Snapshotting → Valid, and Invalid on any error
    or after `invalidate()`. Only a new snapshot recovers an Invalid book.
  - Fails closed: wrong instrument, a non-positive price, a negative quantity,
    a delta before the snapshot ends, or snapshot data outside a snapshot all
    move the book to Invalid.
  - A crossed or locked book stays Valid (some venues publish it
    transiently) but is not `is_tradable()`.
  - Sequence numbers, checksums and resubscription stay in adapters, which
    call `invalidate()` or start a new snapshot.
- The *L3 book* for Nasdaq ITCH is in `include/hte/itch/` (Phase 5); see
  below. L2 feeds carry no order identity, so L3 data never goes through
  `L2Book`.
- Reference implementation: one `std::map` per side. Phase 3 variants are
  tested against it.

### Matching engine: `include/hte/matching/` (reference: Phase 2; pooled: Phase 3)

- `ReferenceMatchingEngine` is the core of a simulated exchange for
  backtests and the local paper simulator. It is not used in live trading.
- Requests: `NewOrder` (limit or market; GTC, IOC or FOK), cancel by
  `OrderId`, and `ReplaceOrder` (new price and new leaves quantity).
- Reports (`MatchEvent` variant), appended to a caller-owned vector:
  - A valid new order produces `OrderAccepted`, then zero or more
    `TradeExecuted`, then at most one `OrderCanceled{Expired}`.
  - A rejected request produces a single `OrderRejected`, `CancelRejected` or
    `ReplaceRejected` and changes no state.
- Semantics:
  - Price-time priority; trades execute at the resting price.
  - Market orders never rest, and GTC market orders are rejected.
  - FOK checks executable liquidity before trading.
  - Replace keeps priority only for the same price with a non-increasing
    quantity. Otherwise the order is re-sequenced and may execute
    immediately.
- Data structures: price → `std::list` FIFO per side, plus a hash index
  from `OrderId` to its list position. It is deterministic because the
  unordered containers are only used for lookup, never iterated.
- Correctness tooling: `find_invariant_violation()`, plus a randomized
  differential test against an independent linear-scan matcher
  (`tests/unit/matching/naive_matcher.hpp`).
- `PooledMatchingEngine` (Phase 3) has the same semantics and reports, plus
  one extra reject reason, `CapacityExceeded`. All memory is preallocated
  (order pool, level pool, fixed-capacity open-addressing `OrderIndex`,
  reserved per-side level vectors), so submit, cancel and replace never
  allocate. Levels are intrusive FIFOs with running totals. Each side is a
  flat vector sorted with the best price at the back. Capacity
  (`max_orders`, `max_levels_per_side`) is fixed at construction and affects
  performance: size it to the working set (see `docs/benchmarks/phase3.md`).
- Testing strategy:
  - The naive matcher is the oracle for the reference engine.
  - The reference engine is the oracle for the pooled engine.
  - Lifecycle tests are typed and run against every implementation.

### Venue adapters: `include/hte/adapters/` (Coinbase market data: Phase 4; Alpaca: Phase 9)

Adapters are split so that protocol logic is testable offline:

- **Protocol and normalization** (`hte_coinbase`, simdjson, no networking):
  - `coinbase::FeedHandler` turns raw venue messages into normalized
    `MarketEvent`s and owns sequence validation and snapshot
    synchronization. On a gap, reordering or malformed data it fails
    closed: books reset and the caller reconnects.
  - `coinbase::parse_product()` turns REST reference data into an
    `InstrumentSpec`.
  - Details, sources and observed venue behaviour are in
    [adapters/coinbase.md](adapters/coinbase.md).
- **Transport** (`hte_net`, Boost.Beast and OpenSSL, optional via
  `HTE_BUILD_NETWORK`):
  - `net::WebSocketClient` is a TLS WebSocket with a stale-feed timeout,
    reconnects with exponential backoff and jitter, and a periodic tick.
  - `net::https_get` does a blocking GET with a hard deadline.
  - Both use TLS 1.2+, peer and hostname verification, and SNI.
  - Both transports accept optional request headers. A WebSocket can
    defer subscription until a message confirms authentication. Coinbase
    keeps its immediate subscription behavior.
- **Alpaca market data** (`hte_alpaca`, simdjson, no networking)
  - A single-threaded `alpaca::Feed` owns pagination or streaming state,
    the validated core session and the halt state of one USD equity.
    REST pages and WebSocket arrays become quotes, completed minute bars
    and status events. Malformed data faults the feed. Prices come from
    the original JSON tokens through `parse_fixed<Price>`.
  - The optional `hte_alpaca_data` client fetches the paper calendar and
    IEX data via `hte_net`. It records normalized events in receive order.
    Streaming uses the local clock. Historical quotes use exchange time,
    and bars become available at interval end. Historical halt intervals
    can be supplied separately. A stream disconnect ends the run.
  - Only the completed event log crosses into offline replay. No execution
    gateway is linked to the collector. See [Alpaca](adapters/alpaca.md)
    for sources, unit conventions, calendar filtering and limitations.
- Every adapter must be implemented from official documentation only.

### Nasdaq ITCH: `include/hte/itch/` (Phase 5)

- `itch::decode()` is a header-only, zero-copy decoder for all 23
  TotalView-ITCH 5.0 message types. It reads big-endian fields straight from
  the input buffer and dispatches on type to a handler (no virtual calls, no
  variant, no allocation).
- `itch::BinaryFileReader` iterates BinaryFILE frames over a buffer, usually
  a memory-mapped file (`hte::MappedFile`).
- `itch::BasicOrderBook<Index>` maintains an L3 book for every stock:
  - pool-allocated orders and levels, intrusive FIFO per level, running level
    totals, and a sorted level vector per stock and side;
  - the order-reference index is a template parameter. The default,
    `PagedOrderIndex`, is direct-mapped and exploits the dense increasing
    reference numbers. Open-addressing hash variants are kept for
    comparison;
  - inconsistent messages are counted, never guessed at.
- It is venue-specific today (keyed by reference number and stock locate),
  not yet translated into normalized events.
- Details: [adapters/nasdaq_itch.md](adapters/nasdaq_itch.md); measurements:
  [benchmarks/phase5.md](benchmarks/phase5.md).

### Event log: `include/hte/data/` (Phase 4)

- A versioned, append-only binary format (`event_log.hpp`): a 64-byte
  header, then records of raw venue messages, normalized events, instrument
  definitions and annotations (connect, disconnect, gap, subscribe).
- Every record carries its own CRC-32C, so readers detect corruption and stop
  cleanly at a truncated tail (crash or power loss).
- Normalized events and instruments use an explicit little-endian
  field-by-field encoding (`event_codec.hpp`), independent of struct layout.
  Any encoding change bumps the format version.
- Writers never overwrite existing files, and write errors are sticky so
  callers can fail closed.
- **Determinism contract:** re-normalizing a file's raw messages with a
  fresh `FeedHandler`, resetting at the recorded connect and disconnect
  annotations, reproduces the recorded normalized events byte for byte.
  `hte_log_inspect --verify-replay` checks this.

### Applications: `apps/` (Phase 4)

- `hte_market_recorder` records Coinbase level2, trades and heartbeats.
  Rotation forces a reconnect, so every file is self-contained. A disk
  budget and any write error make it fail closed. Runbook:
  [operations/market_recorder.md](operations/market_recorder.md).
- `hte_log_inspect` verifies integrity, summarizes a file, checks replay
  determinism and rebuilds the books.

### OMS, risk and portfolio (`include/hte/oms/`, Phase 7)

`oms::OrderManager` runs on the engine thread. It owns the portfolio, order
history, journal and default `SimulatedGateway`. Only the Phase 12 paper
session can bind its private Alpaca gateway instead. The immutable registry,
clock and any external gateway must outlive the manager. The public
constructor always selects simulation. No live order transport exists.

**Admission.** Start with explicit `AdmissionLimits`, a fresh journal path,
a flat account and opening cash by currency. The checks live in
`src/oms/admission.cpp`. Check `fault()`, confirm the account with
`set_account_trusted(true)`, and supply each trusted `QuoteEvent` with its
current trading status through `update_market`. On data loss call
`invalidate`. On account uncertainty revoke trust. The caller supplies
session and halt status from outside the OMS. Only `Trading` is accepted.

- Strategies pass an `OrderIntent` to `submit`. The OMS checks risk before
  dispatch, assigns a monotonically increasing session ID, and keeps a
  `ManagedOrder` containing the original intent and current terms.
  `replace` checks the new price and remaining quantity through the same
  gate. Gateway requests are private and require a key only the OMS can
  construct.
- The gate accepts funded, long-only GTC limits. It checks tick, lot,
  minimum quantity and notional, order quantity and notional caps, and
  distance in basis points from the exact bid/ask midpoint. Quotes must be
  fresh, two-sided, positive, tick-aligned and uncrossed. A rolling second
  limits admitted submits and replacements, including later venue rejects.
- Reservations include unacknowledged and canceling orders. Buys reserve
  the limit debit rounded up per lot. Both sides reserve the configured
  maximum fee per lot, also enforced by the simulator. Sales require
  unreserved holdings. Pending sales never finance purchases. Replacements
  reserve the larger old or new requirement for each limit. A racing fill
  changes cumulative quantity and the simulator rejects the stale replace.
- Position limits are per instrument. Gross exposure includes holdings
  marked at ask and all working leaves at the greater of ask and limit.
  Daily P&L is realized plus open P&L at bid less fees. Evaluate both
  limits separately in each quote currency, with no FX netting. Missing
  marks on any exposure block admission. A loss at or beyond the limit
  blocks new risk. Admission stops at the next UTC midnight.
- `kill()` latches admission off for the session and requests cancellation
  once per working order, including later confirmations. Fills can still
  win races. Keep driving reports and reconcile ambiguous outcomes.
  Cancels and status queries remain available under a kill, rate limit,
  stale market or account freeze. A journal or accounting fault stops
  dispatch and requires external intervention.

**Execution and recovery.** Drive queued venue requests with
`simulator().process_next()`. The simulator accepts explicit fills and
expirations for working orders. It can lose requests, reject them, or drop
or duplicate responses. It has no fill or market liquidity model.

- Acknowledgment opens an order. A venue rejection terminates it.
  Partial fills decrement leaves during cancel and replace as well as
  normal trading. A full fill or expiry wins over a pending mutation.
  Rejected mutations restore the appropriate open or partial state.
- Drive `poll()` from an engine timer. A request timeout makes the order
  unknown and blocks new risk. `reconcile(id)` requests status without
  repeating the mutation. Only the latest query can clear uncertainty.
  The simulator processes requests FIFO, so a definitive `NotFound` after
  a lost submit can safely resolve it as rejected.
- Reports carry exchange and receive time plus a contiguous session-wide
  execution ID. The OMS applies each ID once, in order. The simulator's
  independent last execution number detects a missing final report.
  On `has_report_gap()`, reconcile to replay all missing reports across
  instruments before checking price, cumulative fills, leaves and terminal
  status. Original execution prices, fees and exchange times survive replay.
  This guarantee depends on simulator history and ordering. Real adapters
  will need their own documented recovery protocol.

**Accounting.** `Portfolio` updates signed average-cost positions and cash
in the quote currency. It supports shorts and reversals independently of
the long-only admission policy. Purchases round debits up and sales round
credits down. Partial closes prorate remaining cost half-even. Realized
P&L uses the actual rounded cash flow so cash change plus open basis equals
realized P&L less fees, summed by currency. Mark values round down.
Overflow rejects the whole fill locally and faults the OMS.

**Journal.** The session uses an exclusive-create `EventLogWriter` with
source `hte-oms-v1`. Read with `EventLogReader` for CRC and truncation
checks. Instrument records precede raw text records for opening cash,
requests, timeouts, gaps, kills and execution reports. Financial fields
are signed raw 1e-9 units. Report fields start with execution ID, client
ID and exchange nanoseconds. Frame time is receive time. Requests sync
before gateway dispatch and reports sync before application. A recorded
request proves intent to dispatch only. Restart recovery and automatic
resubmission are unsupported. This reference path synchronously waits
for storage, retains session history and scans orders for reservations.

### Event loop and replay: `include/hte/events/` (Phase 6)

- `TimerQueue`, `EventContext`, `EventHandler`, `ReplayLoop` (simulated
  clock) and `LiveLoop` (real-time clock plus SPSC queue).
- Sources: `LogEventSource` (recorded normalized events) and
  `coinbase::RawLogEventSource` (raw messages re-normalized).
- `DeterminismProbe` fingerprints every callback. `hte_replay` checks that
  repeated replays, and normalized vs raw replays, produce identical
  fingerprints.

### Backtesting (`include/hte/backtest/`, Phase 8)

`backtest::run` owns a single-threaded session on `ReplayLoop` and a
`SimulatedClock`. The input registry and source outlive the call.
`EventSource::incomplete()` distinguishes a truncated or unreadable source
from normal exhaustion. A backtest rejects incomplete input even when the
replay diagnostic can use a valid prefix.

The session converts L2 batches, quotes or completed bars into actionable
quotes. A strategy sees a read-only view and returns an optional intent.
Every submission passes through the Phase 7 `OrderManager`. A successful
admission reserves visible liquidity and fixes the simulated outcome
immediately. Settlement timers carry these values, with no later market
lookup for execution. The simulator publishes taker fills and expires any
leaves. The OMS updates accounting and writes the journal. The session
marks inventory, tracks equity and returns a deterministic report.

`hte_backtest` is an offline command-line example using a single recorded
instrument. [Backtesting](backtesting.md) covers the execution model,
limitations, report definitions and reproducibility checks.

### Python research (`python/`, Phase 10)

- The optional nanobind module `_hte` links only `hte::core`. Python
  exposes distinct fixed-point prices, quantities and amounts, explicit
  notional rounding and normalized event batches. One caller owns each
  sequential reader. It holds the GIL while building Python objects.
  Invalid or conflicting instrument definitions fault normalized replay.
- `hte.to_parquet` writes Arrow batches in file order with an explicit
  schema, per-file ordinal, UTC nanoseconds and raw fixed-point integers.
  The file is published only after clean EOF. Polars scans the resulting
  dataset lazily. DuckDB summarizes it. Evaluation windows use receive
  time, preserve equal-time groups and support gaps between partitions.
- `hte.backtest` and `hte_backtest` share `backtest::run_recording`. The
  binding copies any batch of scheduled limit intents before releasing
  the GIL. C++ owns the session, consumes at most one intent per
  actionable observation strictly after its availability timestamp and
  applies the same risk, settlement and journal rules as Phase 8.
  Parquet is a research output. Execution reads the original log.
- [Research guide](research.md) covers setup, validation, examples and
  limits on what the timing checks can establish.

### Strategy research (`include/hte/strategy/`, Phase 11)

- `strategy::Policy` is a single-owner callback on the replay thread.
  It receives an actionable quote and settled position, updates bounded
  indicator history and proposes at most one intent. The backtester
  retains exclusive ownership of admission, fills and accounting.
- `Config::measure_from` gates submissions and performance measurement
  by receive time. Earlier views warm the indicators with a flat portfolio.
  An optional reference instrument has a separate L2 book. The primary
  timer reads both books after each equal-time batch. Stale, unavailable
  and crossed reference quotes are withheld. The reference instrument
  cannot receive orders in that run.
- `hte_study` replays a validation prefix twice per family and selects
  by exact net P&L. It freezes all choices before the test runs. Each
  trial has its own policy, OMS, journal and simulated clock. Pairs use
  two independent accounts with swapped primary and reference instruments.
  The maker uses sequential passive limits after an inventory purchase.
  The simulator provides no passive executions. See the
  [study protocol and results](strategy_research.md).

### Paper trading (`include/hte/paper/`, Phase 12)

Each command owns a single session on its callback thread. All orders
cross the Phase 7 admission and journal boundary. Loss or emergency stops
are sticky. See [operation and recovery](paper_trading.md).

- `hte_coinbase_paper` uses public product metadata and L2 frames.
  `paper::Coinbase` applies the full frame before marking inventory at
  bid, running the Phase 11 imbalance policy and checking the returned
  intent. The Phase 8 touch model determines local simulated fills. Each
  order settles or expires before another observation. A report gap
  triggers ordered replay. Disconnect, stale book or data loss ends the
  session. The binary has no order transport to Coinbase.
- `hte_alpaca_paper` checks a flat USD paper account, then uses the
  Phase 9 calendar and authenticated IEX stream to obtain one eligible
  quote. A one-share GTC buy is the only intent. The full cost must fit
  the remaining daily budget. The gateway rechecks freshness and the stop
  signal after TLS setup. Only its private transport may submit or cancel,
  on the fixed paper host. Redirects are never followed.
- The OMS kill latch follows the one submission. Confirmed working orders
  get at most one cancel. Read-only lookups correlate the client ID,
  broker UUID and terms before translating terminal state into local
  execution reports. Only exact single-share fills can be accounted for.
  The final cash, positions and open orders must reconcile. Missing or
  incompatible results require review. There is no automatic resubmission.

## Threading model (Phase 6)

**Decision: run-to-completion core.** One pinned thread owns all engine
state (books, OMS, risk, strategies, timers) and processes each event to
completion. Measured on a full ITCH day, splitting decode and book across two
cores gained at most ~1% on the same CCD and lost 33–54% on SMT siblings or
across CCDs ([benchmarks/phase6.md](benchmarks/phase6.md)).

- **Event loop.** Handlers receive events and timers through `EventHandler`
  and may only read time or schedule timers through `EventContext`.
  - `ReplayLoop` runs on a `SimulatedClock`: deterministic, with timers
    interleaved by time and documented tie-breaking.
  - `LiveLoop` runs on `RealtimeClock` and busy-polls an `SpscQueue`.
  - The same handler code runs in both.
- **I/O threads.** Blocking or variable-latency work (TLS WebSocket, REST,
  disk) runs on separate threads. Each feeds the core through its own
  `SpscQueue<MarketEvent, N>`: exactly one producer and one consumer per
  queue.
- **Memory ordering.** Producers publish with a release store of `tail`;
  consumers acquire `tail` before reading slots and release `head` after.
  Indices live on separate cache lines (128 B on AArch64, 64 B on x86-64).
  TSan stress tests guard this.
- **Placement.** Pin the core thread and its I/O threads to different
  physical cores on the **same CCD**. Never put a producer and consumer on
  SMT siblings, and avoid crossing CCDs: the SPSC round trip is 130 ns within
  a CCD vs 441 ns across.
- **Current state.** The recorder still runs I/O, normalization and writing
  on one `io_context` thread, which is sufficient at about 50 msg/s.
  Paper commands also run synchronously on one thread. Phase 1–5 components remain
  single-owner. `RealtimeClock` is thread-safe, and `InstrumentRegistry` is
  safe for concurrent reads once populated.

## Build layout

- `hte_core` (`hte::core`): primitives, instruments, events, books,
  matching engines, the event log, simulated OMS, backtesting and strategy policies. No third-party dependencies.
- `_hte` and `hte.py` are built under `build/research/python` by the
  `research` preset with `HTE_BUILD_PYTHON=ON` and networking disabled.
- `hte_alpaca` (`hte::alpaca`) parses equity sessions and IEX data.
- `hte_paper` (`hte::paper`) implements the offline-testable Alpaca gateway.
- `hte_coinbase` (`hte::coinbase`) includes the protocol, normalization
  and local paper session.
- `hte_net` (`hte::net`): TLS WebSocket and HTTPS clients (Boost.Beast and
  OpenSSL; only when `HTE_BUILD_NETWORK=ON`).
- `hte_itch` (`hte::itch`): ITCH L3 order book (the decoder is header-only).
- `hte_market_recorder`, `hte_alpaca_data`, `hte_coinbase_paper` and
  `hte_alpaca_paper` require `hte_net`.
- Offline apps include `hte_log_inspect`,
  `hte_itch_replay` (single-threaded or `--pipeline`), `hte_replay`, `hte_backtest`, `hte_study`.
- `benchmarks/`: `hte_benchmarks` (Google Benchmark) and `hte_spsc_bench`
  (pinned-thread queue throughput and latency).
- `hte_unit_tests`: GoogleTest suite, registered with CTest.
- `hte_benchmarks`: Google Benchmark suite.
- Dependencies are found with `find_package` (Conan 2 / system), falling
  back to pinned, hash-verified FetchContent downloads (`cmake/Dependencies.cmake`).
