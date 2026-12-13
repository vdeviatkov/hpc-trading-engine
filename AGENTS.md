# AGENTS.md — Engineering rules for hpc-trading-engine

These rules apply to every change, by humans or AI agents. Read this file,
`docs/architecture.md` and `docs/roadmap.md` before making changes.

## Project goals (in priority order when they conflict)

1. **Correctness**: financial state (prices, quantities, cash, positions, order
   state) is never silently wrong.
2. **Safety**: no path can send unintended orders or reach live endpoints by accident.
3. **Determinism**: backtests and replays produce bit-identical output for identical input.
4. **Performance**: low latency on the in-process hot path, proven by measurement.
5. **Maintainability**: simple, well-documented code with clear ownership.

No strategy is assumed to be profitable. Never claim profitability or
performance without reproducible evidence.

## Workflow

- Work one roadmap phase at a time (`docs/roadmap.md`). Don't start the next
  phase until the current one builds, passes its tests and has its limitations
  documented.
- Before a non-trivial change, state the plan briefly. After it, report the
  files changed, decisions, build/test commands run, results and known limitations.
- A task is done only when its tests have actually been run and pass. If
  something cannot be built or run, say exactly why.
- Create a directory only when its implementation starts. Don't create empty
  files or placeholder classes to match a planned layout.
- Update `docs/architecture.md` / `docs/roadmap.md` in the same change when
  boundaries, data flow or milestone status change.

## Build and test

```bash
cmake --preset debug && cmake --build --preset debug && ctest --preset debug
cmake --preset asan  && cmake --build --preset asan  && ctest --preset asan
cmake --preset release && cmake --build --preset release && ./build/release/benchmarks/hte_benchmarks
```

All presets build with `-Werror`. Fix warnings; don't suppress them without a
justified, local comment.

Format with `clang-format` (version 21, matching CI) before committing:
`find include src tests benchmarks -name '*.[ch]pp' | xargs clang-format -i`.

## C++ rules

- C++23; namespace `hte`. Headers in `include/hte/<subsystem>/`, sources in
  `src/<subsystem>/`. GCC 14+, Clang 19+ and Apple Clang must all work.
- RAII and clear ownership; no raw owning pointers; `const` and `[[nodiscard]]`
  by default; `noexcept` where it holds.
- Strong types for every domain quantity: `InstrumentId`, `OrderId`, `Price`,
  `Quantity`, `Amount`, `Timestamp`, `Duration`. Don't pass raw integers
  across module boundaries.
- Expected failures (bad input, venue errors, risk rejects) use
  `std::expected` with a domain error enum. Exceptions are not used on hot
  paths. Invariant violations that would corrupt financial state fail closed
  (abort) instead of continuing.
- Prefer the simplest correct design. Add templates, concepts, CRTP, custom
  containers or lock-free structures only when a benchmark justifies them,
  and keep the simple version for differential testing.
- Document thread ownership for every stateful component and memory ordering
  for every atomic.

## Financial correctness

- **No floating point** for execution prices, quantities, cash, fees or P&L. Use
  `Price`/`Quantity`/`Amount` (int64 fixed-point, 1e-9 scale) with checked
  arithmetic. `double` is allowed only for indicators, statistics, ML and
  display (`to_double()`).
- Parse venue decimals with `parse_fixed<T>()`, which is exact. Excess
  precision is an error; never round silently. Any rounding must state an
  explicit `RoundingMode`, chosen so the result is never more aggressive than
  intended.
- Per-instrument tick size, lot size, minimums and sessions come from venue
  reference data at runtime. Never assume 2-decimal prices, integer
  quantities or a continuously open market.
- Don't assume L1/L2 feeds contain L3 (order-level) information.
- Equities: corporate actions, halts, session boundaries and data adjustments
  must be handled explicitly or documented as unsupported.

## Time and determinism

- Engine logic gets time only from a `Clock` (`RealtimeClock` live,
  `SimulatedClock` in backtests). Never call `std::chrono::*_clock::now()` in
  engine logic. `monotonic_now()` is only for latency measurement.
- Events carry both exchange and receive timestamps. Backtests must never let
  an order see or fill against information that arrived after its submission time.
- No iteration over unordered containers where order affects output.
  Randomness in simulations must be seeded and recorded.

## Trading safety (non-negotiable)

- Live trading is disabled by default. Enabling it requires explicit
  configuration *and* runtime activation.
- Backtest and paper modes must be structurally unable to reach live order
  endpoints (separate gateway types and credentials, not just a flag).
- Every outgoing order passes pre-trade risk checks. No bypass path, including
  for tests.
- Never blindly retry an order after an ambiguous network failure. Reconcile
  with the venue first.
- Fail closed when market data, risk state or account state cannot be trusted.
- Never commit, log or print credentials. Example configs contain no secrets.
  Production keys must not have withdrawal permission.

## External APIs (Alpaca, Coinbase, ...)

- Implement protocols only from official documentation. **Never invent**
  endpoints, message fields, authentication schemes, rate limits or sequencing
  semantics. If the docs are unclear, stop and ask; don't guess.
- Parser tests use recorded or doc-derived fixtures under `tests/fixtures/`.
  Unit tests never need network access or credentials. Integration tests
  against real services are opt-in.
- Don't commit large datasets or data whose license forbids redistribution.

## Performance work

- Measure first: correctness and a baseline benchmark come before optimization.
- Follow `docs/benchmarking.md`. Report p50/p90/p99/p99.9/max with timer
  resolution, hardware, OS, compiler, flags, workload and measurement
  boundaries. Linux/Zen 5 is the reference platform. **Never invent or
  extrapolate benchmark numbers.**
- Keep in-process latency, OS networking latency and venue round-trip latency
  clearly separate.
- Hot-path goals: no heap allocation, no blocking, no locks, no synchronous
  logging, no unnecessary copies. Verify these claims with tests or benchmarks.

## Testing

- Every state transition in OMS, risk, books and matching gets a test.
- Randomized/property tests use fixed seeds and `hte::uniform_int`
  (`hte/core/random.hpp`), never `std::*_distribution`: those are
  implementation-defined, so the same seed produces different streams on
  libc++ and libstdc++. Optimized implementations get differential tests
  against the simple reference implementation.
- Sanitizer builds (`asan`, `tsan`) must stay green.
