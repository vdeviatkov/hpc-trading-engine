# Offline backtesting

`hte_backtest` exercises the complete order path against a normalized recording.
It links only to `hte::core`. No network access, broker account or credentials
are required. The example strategy exercises execution and accounting.
Its statistics on a short sample do not establish profitability.

## Run and compare

Use a self-recorded file with instrument definitions and normalized events.
See the [Coinbase recorder runbook](operations/market_recorder.md) or the
[Alpaca collection guide](adapters/alpaca.md) for recording instructions.
The sample below uses the local Phase 4 Coinbase recording. Substitute
a different file as needed. Each journal requires a new path.

```sh
cmake --preset release && cmake --build --preset release
ctest --preset release -R '^Backtest\.'
file=data/coinbase/coinbase-20261213T033257Z-0.hlog
./build/release/apps/hte_log_inspect --verify-replay "$file"
out=$(mktemp -d)
for n in 1 2; do
  ./build/release/apps/hte_backtest "$file" BTC-USD book 0.001 \
    "$out/$n.journal" > "$out/$n.txt" || exit 1
done
cmp "$out/1.txt" "$out/2.txt" && cmp "$out/1.journal" "$out/2.journal"
cat "$out/1.txt"
```

The arguments are the recording, venue symbol, feed (`book`, `quote` or
`bar`), exact decimal quantity and new journal path. The app accepts one
instrument from one recording and one UTC day. Select a feed that actually
exists in the file. Coinbase Phase 4 recordings contain L2 book updates and
trades. The quote and bar paths take normalized `QuoteEvent` and `BarEvent`
records from other producers.

The example starts with 10,000 quote units and no position. At the first
eligible observation and then at least five simulated seconds apart, it
attempts to buy the requested quantity when flat or sell its holdings when
long. It allows one tick of adverse price movement. The configured model
charges 5 bps, delays settlement 5 ms and assumes one lot of competing
volume. These are simulation inputs, independent of venue pricing.
The position cap is one requested quantity. Risk also limits order notional
to 10,000, gross exposure to 20,000, daily loss to 500, deviation to 500 bps
and admission to two orders per second. The example reserves up to ten
quote units per requested quantity for fees, rounded up per lot.

For custom strategies, pass a fresh event source, populated registry,
`backtest::Config`, new journal path and strategy callback to
`backtest::run`. The callback receives a `View` with simulated time, the
current quote, position and cash. It may return one limit intent or abstain.
Use fresh strategy state on each run. A read failure, truncated log, clock
regression, journal error or accounting failure invalidates the result.
A failed run may leave an audit journal. Use a new path for the next run.

The [Phase 11 study](strategy_research.md) uses the same execution
model. A custom `Config::measure_from` lets earlier observations prime
the strategy with `View::warming_up` set. The backtester discards warm-up
intents and excludes these observations from report metrics. Set
`Config::reference` to supply a read-only second continuous L2 book with
the same quote currency. `View::reference` is empty if unavailable, stale
or crossed. `View::discontinuity` signals that rolling history may need
to be cleared. Defaults preserve the single-instrument CLI behavior.

## Execution assumptions

- Market events arrive in recorded receive order. Frame and event receive
  times must agree. Exchange-session instruments start closed and need
  explicit trading status. The Alpaca collector applies the exchange
  calendar before replay. Historical halts require separate input.
  Corporate actions remain unsupported. Continuous instruments start
  enabled until a status change.
- L2 reconstruction uses the reference book. The strategy runs one
  nanosecond after a batch of equal receive times, before any event at that
  next timestamp. This avoids trading on intermediate deltas. Resets block
  decisions until a new snapshot completes. Quotes use displayed prices
  and sizes. Locked, crossed, empty or halted markets produce no decisions.
- A completed bar supplies a synthetic bid and ask one tick below and above
  its close, with bar volume as a size cap. The bar must arrive at or after
  its start plus interval. No intrabar price path is inferred. Volume is a
  proxy and may substantially overstate available liquidity.
- The OMS admits funded, long-only GTC limits. The gateway acknowledges
  immediately. Each order gets one opportunity at the opposite best price.
  The model subtracts previous simulated consumption and the configured
  quantity ahead of the order, then rounds available size down to lots.
  Consumption is tracked by side and price. L2 deletion or reset clears it,
  L1 keeps it conservatively across price changes, and each bar starts fresh.
  This approximates competition without inferring individual FIFO orders.
- Slippage moves the price against the order by whole ticks. A price beyond
  the limit cannot fill. Fees round up to the next representable quote unit
  (10⁻⁹). The fee cap in the OMS must cover the selected model.
- Fill price, quantity and fee are fixed at submission. A one-shot timer
  settles that result and expires any remainder. New market data cannot
  change it. The gateway timestamps the simulated execution and receipt
  together at settlement. Pending orders continue reserving risk. Timers
  drain after the last market event. No passive fills, multi-level sweeps,
  market impact, cancellation strategy or stochastic latency are modeled.

## Reading the report

- Values are in the instrument's quote currency except for prices,
  quantities, counts, timestamps and ratios. Open positions mark at the
  last valid bid. Its receive time is printed even if the feed later
  disconnects. There is no forced liquidation.
- Net P&L equals final cash plus marked exposure less opening cash. Realized
  and unrealized P&L exclude separately reported fees. Turnover sums
  unsigned filled notionals. Exposure is marked inventory. Maximum
  drawdown is the largest absolute decline from a running equity peak.
- The hold comparison retains the first actual buy and its entry fee
  through the final mark, leaving remaining cash idle. It is unavailable
  without a buy. No exit cost is charged on an open position.
- Sample equity from starting cash through each tradable observation and
  each fill. Sharpe divides mean simple return by sample standard deviation.
  Sortino uses the root mean square of negative returns over all samples,
  counting positive returns as zero. Both use a zero hurdle, are
  unannualized and print `n/a` with insufficient observations or zero
  denominator. Event spacing varies, so comparisons depend on sampling.

## Phase 8 verification

The 45-second recording above contained 92,292 normalized events across
three products. The recorder replay check reproduced all of them. For
BTC-USD the example saw 762 eligible observations, nine submissions,
nine fills and three expired remainders. Two release runs and debug builds
with Apple Clang, GCC 16 and LLVM 21 on macOS ARM64 produced identical
report and journal bytes. SHA-256 fingerprints from this exact sample are

| Artifact | SHA-256 |
|---|---|
| Input | `bc5837553966b4d9ca9321e6972adc7a949764a2507becbba9cedfcaf4111683` |
| Report | `ffef8e17546460c48e97282993bb1759dccda2ece07ae3af523ee4ea49c2b455` |
| Journal | `76e0862fa4268404f5df348a67e29de00f64a7517328f4f6b9ff0f0d622af0ab` |

Recordings and generated results stay outside version control. The unit
suite builds its own deterministic fixture and requires no downloaded data.
