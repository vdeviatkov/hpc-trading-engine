# HPC Trading Engine

High-performance multi-asset algorithmic trading engine in C++23 and Python,
for US equities (via Alpaca) and crypto spot (via Coinbase Advanced Trade).

The project has three goals:

1. A low-latency, deterministic trading core: market data, order books,
   matching, OMS, risk and accounting.
2. A research and backtesting platform where the **same** strategy, OMS, risk
   and portfolio code runs in backtest, paper and live modes.
3. Optional automated trading with strict risk controls. Live trading is off
   by default.

> **Phase 12 implemented and tested offline.** [Paper trading](docs/paper_trading.md)
> supports a local Coinbase simulator and an explicitly activated, single-order
> Alpaca paper client. Live execution is unavailable. The Coinbase soak and
> authenticated Alpaca verification remain outstanding. See the [roadmap](docs/roadmap.md).
>
> No strategy in this repository is claimed to be profitable. This is not
> financial advice.

## What exists today

| Component | Description |
|-----------|-------------|
| Strong types | `InstrumentId`, `OrderId`, `Price`, `Quantity`, `Amount`, `Timestamp`. They can't be mixed by accident. |
| Fixed-point arithmetic | int64 at 1e-9 scale, int128 intermediates, overflow-checked, explicit rounding modes |
| Decimal I/O | Exact, allocation-free parse/format of venue decimal strings. Excess precision is rejected, never rounded. |
| Instruments | Tick, lot, min size and session metadata, validation, and a dense-id registry keyed by (venue, symbol) |
| Events | Normalized trade, quote, L2 level, book reset, bar, status and timer events (trivially copyable PODs) |
| Clocks | `RealtimeClock` for live and `SimulatedClock` (monotonic, manually advanced) for deterministic backtests |
| Alpaca market data | [hte_alpaca_data](docs/adapters/alpaca.md) imports historical data or streams quotes, bars and trading statuses for one equity session |
| Coinbase market data | Level2 and trades from `wss://advanced-trade-ws.coinbase.com`, normalized with per-connection sequence checks; books reset and resync on any gap or malformed data. Reference data comes from the venue's REST API. See [docs/adapters/coinbase.md](docs/adapters/coinbase.md) |
| Recorder | `hte_market_recorder`: raw and normalized events to a versioned binary log with per-record CRC-32C, self-contained rotated files, disk budget, health log. `hte_log_inspect --verify-replay` proves byte-identical re-normalization. See [docs/operations/market_recorder.md](docs/operations/market_recorder.md) |
| Nasdaq ITCH 5.0 | Zero-copy decoder for all 23 message types and an L3 order book for every stock. On a full real day (2019-01-30, 368 M messages): **151.8 M msg/s decode, 20.1 M msg/s decode + book**, zero inconsistencies, book drains to 0 at end of day. See [docs/adapters/nasdaq_itch.md](docs/adapters/nasdaq_itch.md) |
| Event loop and replay | Timer-driven `ReplayLoop` on a simulated clock and `LiveLoop` fed by a wait-free SPSC queue. `hte_replay` proves deterministic replay with an output fingerprint. See [docs/benchmarks/phase6.md](docs/benchmarks/phase6.md) |
| Paper trading | `hte_coinbase_paper` simulates against public L2. `hte_alpaca_paper` can attempt one paper purchase and reconcile it. [Controls and recovery](docs/paper_trading.md) |
| Strategy research | [hte_study](docs/strategy_research.md) compares two settings per family on validation data, freezes selections and reports held-out results with OMS journals |
| Python research | Optional [nanobind module](docs/research.md) with exact financial types, batch replay, Parquet export, chronological splits and walk-forward validation |
| Backtesting | `hte_backtest` replays one instrument with explicit queue, fee, slippage and latency assumptions. [Run and compare](docs/backtesting.md) |
| Order management | Simulated execution, mandatory risk checks, kill switch, journal, reconciliation and per-currency accounting. See [architecture](docs/architecture.md#oms-risk-and-portfolio-includehteoms-phase-7). |
| L2 book | Snapshot and delta reconstruction with an explicit validity state machine that fails closed; best bid/offer, depth, crossed-book detection |
| Matching engines | Price-time priority: limit and market orders, GTC/IOC/FOK, cancel, replace, partial fills, multiple instruments. A simple **reference** engine, plus a **pooled** engine (preallocated pools, intrusive FIFOs, open-addressing index) that makes **zero heap allocations** on the hot path and is differentially tested against the reference over 10⁸ random operations |

## Architecture

Target architecture (most components are planned; see the roadmap for status):

```mermaid
flowchart TB
    subgraph venues["Venues"]
        ALP["Alpaca<br/>US equities"]
        CB["Coinbase Advanced Trade<br/>Crypto spot"]
    end

    subgraph adapters["Venue adapters: the only venue-specific code"]
        MD["Market data<br/>WebSocket · REST · parsing · sequencing · resync"]
        GW["Execution gateway<br/>simulated · paper · live"]
    end

    subgraph core["C++23 core: identical in backtest, paper and live"]
        EV["Event loop<br/>Clock · dispatch · timers"]
        BOOK["Order books<br/>L1 · L2 · L3"]
        STRAT["Strategy<br/>C++ · Python · ML inference"]
        RISK["Pre-trade risk<br/>limits · kill switch"]
        OMS["Order management<br/>lifecycle · reconciliation"]
        PF["Portfolio<br/>positions · cash · PnL"]
    end

    REC[("Event log<br/>record · replay")]

    ALP --> MD
    CB --> MD
    MD -- normalized events --> EV
    EV --> BOOK --> STRAT
    STRAT -- order intent --> RISK
    RISK -- approved orders --> OMS
    OMS --> GW
    GW -- acks · fills --> OMS
    OMS -- fills --> PF
    OMS -. order updates .-> STRAT
    PF -. exposure .-> RISK
    GW --> ALP
    GW --> CB
    MD --> REC
    REC -. replay .-> EV
```

The three run modes differ in only three components:

| Mode     | Clock            | Market data            | Execution gateway                  |
|----------|------------------|------------------------|------------------------------------|
| Backtest | `SimulatedClock` | Recorded event log     | Simulated exchange                 |
| Paper    | `RealtimeClock`  | Live venue WebSocket   | Alpaca paper / local simulator     |
| Live     | `RealtimeClock`  | Live venue WebSocket   | Alpaca live / Coinbase             |

Details are in [docs/architecture.md](docs/architecture.md).

## Building

Requirements: CMake ≥ 3.28, Ninja, and a C++23 compiler (GCC 13+, Clang 19+
or Apple Clang 17+). For live connectivity you also need Boost ≥ 1.83
(headers) and OpenSSL 3: `apt install libboost-dev libssl-dev` or
`brew install boost openssl@3`. Without a system Boost, CMake fetches a
pinned release; `-DHTE_BUILD_NETWORK=OFF` skips networking. Primary platform
is Linux x86-64; macOS ARM64 is also supported.

### Quick start (dependencies fetched automatically)

GoogleTest and Google Benchmark are downloaded at pinned versions with
verified hashes if they aren't already installed.

```bash
cmake --preset debug
cmake --build --preset debug
ctest --preset debug
```

### Presets

| Preset           | Purpose                                         |
|------------------|-------------------------------------------------|
| `debug`          | Development                                     |
| `release`        | Optimized build and benchmarks                  |
| `research`       | [Offline Python setup and tests](docs/research.md) |
| `relwithdebinfo` | Profiling (`-O2 -g -fno-omit-frame-pointer`)    |
| `asan`           | AddressSanitizer + UndefinedBehaviorSanitizer   |
| `tsan`           | ThreadSanitizer                                 |

All presets compile with `-Werror`.

### With Conan 2

```bash
pip install conan          # or: pipx install conan
conan profile detect
conan install . --build=missing -s build_type=Release
cmake --preset conan-release
cmake --build --preset conan-release
ctest --preset conan-release
```

### CMake options

| Option | Default | Meaning |
|--------|---------|---------|
| `HTE_BUILD_TESTS` | ON (top level) | Build unit tests |
| `HTE_BUILD_BENCHMARKS` | ON (top level) | Build microbenchmarks |
| `HTE_WARNINGS_AS_ERRORS` | OFF (ON in presets) | `-Werror` |
| `HTE_SANITIZE` | empty | e.g. `address,undefined` or `thread` |
| `HTE_NATIVE_ARCH` | OFF | `-march=native` / `-mcpu=native` |
| `HTE_FETCH_DEPENDENCIES` | ON | Allow FetchContent fallback |
| `HTE_BUILD_PYTHON` | OFF | Build the nanobind extension and Python module |
| `HTE_BUILD_NETWORK` | ON | Live connectivity and recorder (Boost.Beast + OpenSSL) |
| `HTE_ENABLE_NETWORK_TESTS` | OFF | Register the live Coinbase record-and-replay test |

## Benchmarks

```bash
cmake --preset release && cmake --build --preset release
./build/release/benchmarks/hte_benchmarks
```

Reference platform: AMD Ryzen 9 9950X (Zen 5), Ubuntu 24.04, GCC 13.3,
`-O3`, pinned core, median of 5. Methodology is in
[docs/benchmarking.md](docs/benchmarking.md); full results, counters and
trade-off experiments are in [docs/benchmarks/phase3.md](docs/benchmarks/phase3.md).

| Mixed order flow (10⁶ requests) | Reference engine | Pooled engine |
|---|---|---|
| Throughput | 25.1 M req/s | **46.5 M req/s** |
| Cycles / instructions per request | 220 / 478 | **119 / 312** |
| Branch misses per request | 3.55 | **1.89** |
| Per-request p50 / p99 / p99.99 latency¹ | 60 / 90 / ~490 ns | **40 / 60–70 / ~380 ns** |
| Heap allocations on submit/cancel/replace | yes | **zero** (tested) |

| Nasdaq ITCH full day (368 M messages, warm cache) | Result |
|---|---|
| Decode only | **151.8 M msg/s** (6.6 ns/msg, 4.6 GB/s) |
| Decode + L3 book for all stocks | **20.1 M msg/s** (49.7 ns/msg) |
| Per-message p50 / p99 / p99.9 (decode + book)¹ | 60 / 391 / 651 ns |

Details, including a 16× performance cliff found in identity-hashed order
indexes, are in [docs/benchmarks/phase5.md](docs/benchmarks/phase5.md).

| Threading on Zen 5 (pinned) | Result |
|---|---|
| SPSC round trip, same CCD / cross CCD (p50) | 130 ns / 441 ns |
| SPSC throughput, 8 B items, same CCD | 386 M items/s |
| ITCH day: pipelined (decode → book) vs run-to-completion | +1% same CCD; −33% SMT siblings; −40–54% cross CCD |

That data drove the design decision of a run-to-completion core. See
[docs/benchmarks/phase6.md](docs/benchmarks/phase6.md).

¹ Serialized `rdtsc`, resolution about 10 ns on this CPU, timer overhead
included. These are in-process engine numbers only (no networking).

## Repository layout

```
include/hte/      public headers (core/, market/, events/, orderbook/, matching/,
                  data/, adapters/, net/, itch/, oms/, backtest/, strategy/, paper/)
apps/             hte_alpaca_data, hte_market_recorder, hte_log_inspect, hte_itch_replay,
                  hte_replay, hte_backtest, hte_study, hte_coinbase_paper, hte_alpaca_paper
src/              implementation
python/           offline bindings, research utilities and pinned dependencies
tests/python/     synthetic recording generator and Python integration tests
tests/unit/       GoogleTest unit tests
tests/fixtures/   Synthetic venue responses for offline tests
benchmarks/       Google Benchmark microbenchmarks
cmake/            compiler options, sanitizers, dependencies
docs/             architecture and roadmap
```

Directories for later phases are added when their implementation starts.

## Venues

| Venue | Asset class | Planned use |
|-------|-------------|-------------|
| Alpaca | US equities | Historical and live market data (IEX on the free plan), paper trading, optional live |
| Coinbase Advanced Trade | Crypto spot | L2 WebSocket market data, execution, local paper simulator |

## Safety

- Live trading is disabled by default and will need explicit configuration
  plus runtime activation.
- Credentials never go in source control or logs. Use separate paper and
  live keys, and never grant withdrawal permission.
- Every simulated or paper submit and replacement passes pre-trade risk checks.

## Contributing

Engineering rules are in [AGENTS.md](AGENTS.md). Format code with
clang-format 21 before committing.

## License

Apache License 2.0. See [LICENSE](LICENSE).
