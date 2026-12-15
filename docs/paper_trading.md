# Phase 12 paper trading

Both commands require a new journal path and explicit activation. Only
`hte_alpaca_paper` can submit a broker paper order. It can leave a position
or an unresolved GTC order in the paper account. No live execution gateway
exists. Neither command runs during the build or offline tests.

## Verify offline

```sh
cmake --preset debug
cmake --build --preset debug -j 8
ctest --preset debug -R '^(Local|Broker)\.'
```

These tests use a simulated clock, synthetic venue messages under
`tests/fixtures/` and a scripted paper transport. They exercise the real
parsers, policy or purchase intent, OMS, journal and portfolio. Coverage
includes torn market state within a frame, feed gaps, stale quotes during
TLS setup, lost and repeated executions, cancel races, conflicting IDs,
account mismatch, loss stops and interrupted sessions. No credentials
are required. Network apps are omitted with `HTE_BUILD_NETWORK=OFF`.

## Coinbase local simulation

Only run the following form when public market data access is intended.

```text
hte_coinbase_paper --local PRODUCT CLIP MAX_LOSS SECONDS NEW_JOURNAL
```

Use one spot product ID, a base quantity and a loss threshold in quote
currency. The duration is 1 to 86,400 seconds. A session ends at UTC
midnight even if time remains. The app fetches [product reference
data](adapters/coinbase.md) once and subscribes to public L2 and heartbeats.
It reads no keys. Disabled, auction, cancel-only and post-only products
are rejected. Product status changes after startup are unsupported.

Each new simulation starts flat with 10,000 quote units. The first
[imbalance setting](strategy_research.md) runs once per complete valid L2
message. The Phase 8 model uses one lot ahead, one adverse tick, 5 bps
fees and displayed liquidity remaining after prior consumption. Reports
are immediate. Unfilled residuals expire. The simulator models no passive
fills or actual exchange queue position. Missing reports trigger simulator
history replay before another decision.

Every tick prints the state, counts, cash, quantity and net P&L. Positions
are marked at bid after each book message and fill. Loss at or beyond
`MAX_LOSS` (positive, at most 500) permanently stops the session. Price
gaps can overshoot the threshold. A restart creates an independent
simulated account. It cannot resume a day or carry inventory forward.

SIGINT, SIGTERM and the duration limit request an orderly stop. Missing
the initial snapshot for 15 seconds, stale L2 beyond two seconds, a
crossed or incomplete book, a gap, disconnect, clock regression or
accounting failure ends the run with an error. The client never reconnects
or liquidates on shutdown. Check the final state and journal. An invalid
market leaves the last valid mark on display.

## Alpaca paper execution

**This command attempts one paper purchase.** Use an exclusive, flat
paper account, with no other writers or outstanding orders. Check the
paper dashboard for any previous unresolved activity first. Supply the
dedicated paper key pair via `HTE_ALPACA_PAPER_KEY_ID` and
`HTE_ALPACA_PAPER_SECRET_KEY`. Keep credentials out of arguments and logs.
The command ignores base URL overrides and the data collector's variables.

```text
hte_alpaca_paper --paper-buy-one NYSE|NASDAQ YYYY-MM-DD SYMBOL TICK LOT MIN_QTY MIN_NOTIONAL ROUND_LOT LIMIT MAX_DAILY_LOSS NEW_JOURNAL
```

Use verified [equity reference inputs](adapters/alpaca.md) for today's
regular session. The quote must be fresh, two-sided and eligible under
the Phase 9 calendar and IEX status checks. The first eligible quote
ends the stream. There is no continuous monitoring of subsequent halts.
The quote wait is limited to 20 seconds, preflight to dispatch to 30
seconds and exchange quote age to two seconds. The client checks the
stop signal, session and freshness again before writing the POST.

1. Confirm active, unblocked USD account state, cash equal to equity,
   adequate buying power, no positions and no open orders. The prior close
   equity provides the daily baseline. Prior losses reduce the maximum
   order cost dollar for dollar. Gains do not raise it. The limit price
   for one share must fit the remaining budget. The configured daily
   budget and gross exposure each have a hard ceiling of USD 500.
2. The OMS checks the one-share buy limit against a 100 bps midpoint
   band, tick, lot, minimums, available cash and position limits. A
   journal record binds local order 1 to `hte-<session-start-ns>-1`.
   The paper-only transport sends at most one GTC limit order with
   extended hours disabled. No short sales, margin financing, replacement
   orders or automatic exits.
3. Immediately latch the OMS kill switch. A confirmed working order
   triggers at most one targeted cancellation. The order can still fill.
   SIGINT or SIGTERM before dispatch prevents the write. After dispatch
   leave the process running to finish reconciliation. Blocking calls
   and name resolution can delay shutdown.
4. Up to four read-only lookups by client ID check identity, terms,
   cumulative quantity and terminal state. A missing order does not
   establish rejection. An accepted cancel request does not establish
   cancellation. Only an exact one-share fill with a valid price and
   timestamp is booked. Liquidity attribution is unknown. The zero-fee
   buy model requires exact agreement with broker cash, position size
   and cost basis, plus no remaining open orders.
5. Inspect the final state, USD cash, position and equity change. A
   rejected order, mismatch or unresolved response returns nonzero.
   The local report counter orders journal records only. It supplies
   no venue sequencing guarantee.

**Recovery** — On a crash, failed journal write, partial fill, ambiguous
response or mismatch, stop further runs. Look up the journal's
`paper-client` identifier and any recorded `paper-venue` UUID in the
paper account. Check orders, fills, cash and positions directly. A
working remainder may require manual cancellation. Resolve any open
position and discrepancies there before any new session. Never use a
fresh journal to retry an uncertain submission. The tool has no restart
recovery, concurrent account lock, corporate action processing or
background monitor. An unverified fill or cancellation remains unresolved.

## Protocol references

The paper host and credentials follow [Alpaca paper trading](https://docs.alpaca.markets/us/docs/paper-trading).
The session uses [account](https://docs.alpaca.markets/us/reference/getaccount-1),
[open orders](https://docs.alpaca.markets/us/reference/getallorders-1)
and [positions](https://docs.alpaca.markets/us/reference/getallopenpositions).
The synthetic fixtures follow [create order](https://docs.alpaca.markets/us/reference/postorder),
[order lifecycle](https://docs.alpaca.markets/us/docs/orders-at-alpaca),
[lookup by client ID](https://docs.alpaca.markets/us/reference/getorderbyclientorderid)
and [cancel by order ID](https://docs.alpaca.markets/us/reference/deleteorderbyorderid-1).
Authenticated operation and the networked Coinbase paper command remain
unverified against the services. Offline results establish no trading edge.
