# Phase 11 strategy study

`hte_study` evaluates seven fixed rule families on a closed L2 recording.
It runs offline and writes a CSV to standard output. On the local 45-second
Coinbase sample, all seven held-out results were negative after simulated
costs. The test interval lasted about 14 seconds. It verifies the evaluation
procedure and provides no basis for a profitability or deployment decision.

## Reproduce

Use one immutable log from one UTC day containing two continuous crypto
spot instruments on the same venue with the same quote currency. Each book
needs a snapshot, its instrument definition and enough subsequent updates.
Choose the instruments, clips and split times before examining the holdout.

```sh
cmake --preset release && cmake --build --preset release
ctest --preset release -R '^(Strategy|Backtest)\.'
file=data/coinbase/coinbase-20261213T033257Z-0.hlog
out=$(mktemp -d)
for n in 1 2; do
  ./build/release/apps/hte_study "$file" BTC-USD 0.001 ETH-USD 0.02 \
    2026-12-13T03:33:13Z 2026-12-13T03:33:28Z "$out/run$n" \
    > "$out/run$n.csv" || exit 1
done
cmp "$out/run1.csv" "$out/run2.csv"
diff -qr "$out/run1" "$out/run2"
cat "$out/run1.csv"
```

The arguments are the log, primary symbol and clip, peer symbol and clip,
validation start, test start and **new** journal directory. Cutoffs use
RFC 3339. The executable rejects ambiguous symbols, invalid clips, reversed
boundaries, empty evaluation windows and incomplete input. The caller should
discard the run on any error. Partial journals may remain for diagnosis.
Logs and results stay outside source control.

## What the runner measures

1. Replay from the beginning to initialize books and indicators. Before
   the validation cutoff, the backtester discards any proposed intent and
   excludes all observations from the performance report.
2. Evaluate both candidates for each family on the half-open interval
   from validation start up to test start. Run each trial with fresh
   state, opening cash and a new journal. Compare exact net P&L, summing
   the two legs for pairs. A tie keeps the first candidate.
3. Freeze all seven choices before evaluating any of them on the holdout.
   Replay the prefix again for indicator history only. Start each account
   flat at test start and measure through the end of the file. The split
   uses receive time and keeps every equal-time L2 batch together.
4. Read one CSV row per trial and instrument. The two validation settings
   produce 16 rows and the selected settings produce eight test rows.
   `ready` counts measured observations with usable indicator history,
   before cooldown and inventory checks. Passive intent counts precede
   risk checks. `position` and `bid` expose open inventory and its last
   mark. Monetary columns are exact decimal strings in `currency`.
   Preserve their precision when importing the report.

The [backtest execution model](backtesting.md) supplies 10,000 quote units
per account, 5 bps fees, one adverse tick, one lot of competing volume and
5 ms report latency. Each decision uses completed L2 batches. All intents
go through pre-trade risk and the simulated OMS. The policies wait at
least 500 ms between proposals. The price, quantity and fee of a fill are
fixed at submission. An open position marks at the final eligible bid,
with no assumed exit or exit fee. Settlement timers can drain beyond a
cutoff without reading subsequent prices.

## Rules fixed before evaluation

The first five families compare 8 and 24 **observations**. Midpoints,
ratios and population standard deviations are indicators only. All limits
and accounting use fixed point. Except for the market maker, a flat account
can buy a clip and a long account can sell its settled holdings. Aggressive
buy limits use ask plus one tick and sell limits use bid minus one tick.
Resets, unavailable markets and gaps longer than two seconds clear rolling
history.

| Family | Entry | Exit |
|---|---|---|
| Moving-average crossover | Fast mean above slow mean, including the current midpoint. Fast window is a quarter of the slow window. | Fast below slow |
| Momentum | Midpoint exceeds its value one lookback ago | Midpoint below that value |
| Mean reversion | Midpoint more than one standard deviation below the prior mean | At or above prior mean |
| Pairs | Log ratio of own midpoint to peer midpoint more than one standard deviation below its prior mean | Ratio returns to or above its prior mean in log space |
| Volatility breakout | Midpoint more than two standard deviations above the prior mean | At or below prior mean |
| Book imbalance | Bid size minus ask size exceeds 10% or 30% of their sum at the best prices | Opposite imbalance beyond the same threshold |

**Pairs** uses two separately funded long-only accounts. Each instrument
can buy when relatively cheap and sell previously acquired inventory.
Each account decides on its own update clock. The other book supplies a
read-only, two-sided, uncrossed reference at most two seconds old. Missing
reference data clears the ratio window. Both accounts can be long or flat
at once. There is no shorting, shared cash, atomic spread or hedge guarantee.
The pair starts with twice the capital of a single-instrument trial.

**Inventory-aware market making** compares offsets of one and two ticks.
One initial taker buy attempts to fund offers. The policy then alternates
a bid below the best bid and an offer above the best ask, subject to
settled inventory. At one full clip it shifts both prices down one tick.
When flat it can only bid. With inventory above a clip it only offers.
It offers at most one clip. The position cap is two clips. These are sequential quote attempts.
The Phase 8 simulator expires nonmarketable orders and does not infer queue
position or future maker fills. This measures quoting behavior and the cost
of acquiring and holding initial inventory. It cannot measure spread capture
or distinguish the offsets by passive execution quality.

## Local verification

The input SHA-256 was
`bc5837553966b4d9ca9321e6972adc7a949764a2507becbba9cedfcaf4111683`.
The command above produced a CSV with SHA-256
`e34a2b12ced1d3a969dde04f5775b9099417d19c7eb87aea46cabec1c24bac95`.
The CSV and all 24 journals matched byte for byte across repeated runs
with Apple Clang and builds using GCC 16 and LLVM 21 on macOS ARM64.

| Family | Selected parameter | Validation net USD | Test fills | Test fees USD | Test net USD |
|---|---:|---:|---:|---:|---:|
| Crossover | 8 | -0.004413304 | 4 | 0.030287610 | -0.028238842 |
| Momentum | 8 | -0.004413304 | 4 | 0.030287610 | -0.028238842 |
| Mean reversion | 8 | -0.048859734 | 8 | 0.144237417 | -0.142805605 |
| Pairs, both legs | 24 | -0.406405438 | 22 | 0.308794603 | -0.318468421 |
| Breakout | 24 | -0.009795488 | 3 | 0.020144111 | -0.019618891 |
| Imbalance | 10% | -0.127629915 | 7 | 0.069897516 | -0.064945686 |
| Market making | 1 tick | -0.021678490 | 1 | 0.024039680 | -0.022099680 |

BTC-USD supplied 240 held-out observations and ETH-USD supplied 244.
The maker attempted 13 passive bids and 13 passive offers. Its only fill
was the initial taker purchase. The imbalance and maker settings tied in
validation. No result was used to retune a parameter on the held-out data.

The [research preset](research.md) adds a synthetic two-book integration
test. It changes only prices at and after the test cutoff and checks that
validation rows, validation journals and all selected parameters stay the
same while the test results change. Native tests cover the rules, reference
freshness, resets, warm-up isolation, risk and inventory behavior.
