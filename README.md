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

> **Status: Phase 2 complete.** Financial primitives, instruments, normalized
> events, clocks, a reference L2 market-data book and a reference
> price-time-priority matching engine are implemented and tested. Nothing
> connects to a venue yet. See [docs/roadmap.md](docs/roadmap.md).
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
| L2 book | Snapshot and delta reconstruction with an explicit validity state machine that fails closed; best bid/offer, depth, crossed-book detection |
| Matching engine | Reference price-time-priority engine: limit and market orders, GTC/IOC/FOK, cancel, replace, partial fills, multiple instruments. Differentially tested against a naive oracle over 10⁶ random operations |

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

Requirements: CMake ≥ 3.28, Ninja, and a C++23 compiler (GCC 14+, Clang 19+
or Apple Clang 17+). Primary platform is Linux x86-64; macOS ARM64 is also supported.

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

## Benchmarks

```bash
cmake --preset release && cmake --build --preset release
./build/release/benchmarks/hte_benchmarks
```

Baselines on an Apple M4 Max (macOS 26, Apple Clang 17, `-O3`, median of 5
repetitions). These are single-machine reference points for later
optimization, not performance claims. Linux/Zen 5 numbers come in Phase 3.

| Benchmark | Result |
|-----------|--------|
| `parse_decimal` (venue price string → int64) | 20.2 ns |
| `notional` (price × qty, half-even) | 9.9 ns |
| L2 book: apply delta (100 levels per side) | 24.3 ns |
| Matching: passive add + cancel (100 levels) | 50.0 ns per request |
| Matching: mixed order flow, sustained | 23.6 M requests/s |
| Matching: mixed flow per-request p50 / p99.9 / max | 42 ns / 125 ns / 14.3 µs |

Methodology, workloads and caveats are in
[docs/benchmarks/phase2-baseline.md](docs/benchmarks/phase2-baseline.md).
The per-request timer on Apple Silicon has 41.67 ns resolution.

## Repository layout

```
include/hte/      public headers (core/, market/, events/, orderbook/, matching/)
src/              implementation
tests/unit/       GoogleTest unit tests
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
- Every order will pass pre-trade risk checks, and failures default to closed.

## Contributing

Engineering rules are in [AGENTS.md](AGENTS.md). Format code with
clang-format 21 before committing.

## License

Apache License 2.0. See [LICENSE](LICENSE).
