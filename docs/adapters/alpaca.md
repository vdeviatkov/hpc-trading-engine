# Alpaca US equities market data

Phase 9 collects IEX quotes and one-minute bars for **one USD equity and
one regular session**. The optional `hte_alpaca_data` executable writes
normalized events and instrument metadata to a new event log. It has no
order routes. Replay and the `hte_alpaca` library work offline.

## Verify offline

```sh
cmake --preset debug
cmake --build --preset debug
ctest --preset debug -R '^Alpaca\.'
```

The synthetic fixtures in `tests/fixtures/alpaca/` use the schemas linked
below. The calendar example uses the [NYSE early close](https://www.nyse.com/trade/hours-calendars)
on November 27, 2026. Tests exercise the protocol state machine without
credentials. Both historical feeds go through a real event log, the Phase 8
backtester, risk checks, OMS and portfolio. The tests check strategy times,
fills, the last mark and exact P&L.

## Collect and replay

Build with `HTE_BUILD_NETWORK=ON` (default). Only invoke the collector
when you intend to contact Alpaca. Supply separate paper credentials in
`APCA_API_KEY_ID` and `APCA_API_SECRET_KEY` via the environment. Keep them
out of arguments, files and logs. The paper calendar and data hosts are fixed.

```text
hte_alpaca_data bars|quotes|stream NYSE|NASDAQ YYYY-MM-DD SYMBOL TICK LOT MIN_QTY MIN_NOTIONAL ROUND_LOT NEW_FILE.hlog [HISTORICAL_HALTS]
```

Use verified reference data for that symbol and date. Provide the order
price tick, quantity increment, minimum quantity, minimum USD notional and
shares per round lot separately. The collector validates the inputs but
cannot verify them against a reference data service. The quantities and
prices use exact fixed-point decimals. The round lot must be a positive
whole number of shares.

For example, with the shell variables below set to verified values, collect
a completed session and run the [offline exercise](../backtesting.md).

```sh
./build/debug/apps/hte_alpaca_data quotes "$MARKET" "$DAY" "$SYMBOL" \
    "$TICK" "$LOT" "$MIN_QTY" "$MIN_NOTIONAL" "$ROUND_LOT" quotes.hlog
./build/debug/apps/hte_backtest quotes.hlog "$SYMBOL" quote "$CLIP" quotes.journal
```

For bars use `bars` to collect and `bar` to replay. Use new paths for
each run. A `stream` file can be replayed separately in either mode.
The stream starts on the requested UTC day before the core close and
collects from subscription until close. It cannot recover earlier messages.
A venue error, disconnect, 120 seconds of inactivity, invalid data or an
interruption aborts collection. There is no automatic retry. A failed run
can leave a `.partial` file. Only a successful close publishes the final
name via a hard link on the same filesystem.

## Protocol and time model

- The [calendar](https://docs.alpaca.markets/us/reference/calendar-2)
  request uses the paper host, matching start and end dates and UTC.
  The response must match the requested market and day. An empty
  calendar closes the day. The core timestamps determine the actual
  window, including DST and early closes.
- [Historical quotes](https://docs.alpaca.markets/us/reference/stockquotesingle-1)
  and [historical bars](https://docs.alpaca.markets/us/reference/stockbarsingle-1)
  use single-symbol REST queries, IEX, ascending time and opaque page
  tokens until null. Quote sizes are shares from 2025-11-03 and round
  lots before then. Historical receipt is modeled at the quote timestamp
  or one minute after bar start. Actual latency and publication delays
  are unknown.
- The [WebSocket protocol](https://docs.alpaca.markets/us/docs/streaming-market-data)
  uses TLS handshake headers. The client waits for authentication and
  requires confirmation of all three subscriptions. It uses the local
  receive clock for each frame. The [stock stream schema](https://docs.alpaca.markets/us/docs/real-time-stock-pricing-data)
  specifies round lots for streaming quote sizes. Check the account's
  data entitlements and size units before relying on recorded liquidity.
  No venue sequence or initial halt snapshot is assumed.
- Both exchange and receive times for quotes and bars must fall in
  `[core_start, core_end)`. A bar that first becomes available at close
  is excluded. The adapter emits a trading status at the first eligible
  observation unless a status is already effective, and closes the session
  at the calendar boundary.
- Streaming CTA halt and UTP halt, pause and quotation resumption block
  observations. Only CTA `3` and UTP `T` resume trading. CTA indications
  and imbalance notices leave state unchanged. Other restrictions and
  unknown codes conservatively block the symbol. A bar starting before
  resumption is discarded even if received afterwards.

## Historical halts and limits

REST bars and quotes carry no halt timeline. By default historical replay
models calendar boundaries only. To model known halts, append a local
file of independently verified intervals for that symbol and day. Each
line has a symbol and two RFC 3339 times separated by whitespace.

```text
XYZ 2026-11-27T14:30:05Z 2026-11-27T14:30:35Z
```

Intervals must be ordered, non-overlapping and within the session. Use
the core close as the end for a halt through close. Status changes enter
the log at their effective times, ahead of observations at the same time.
Missing data is never interpreted as evidence of a halt.

The adapter uses literal symbols (`asof=-`) and raw bars
(`adjustment=raw`). It does not apply splits, dividends, symbol changes,
late bar revisions, trade corrections or quote-condition eligibility
rules. No extended hours, consolidated SIP depth or order-level data.
The stream cannot establish halt state before subscription or detect
every lost message. Recordings support simulation only. Authenticated
venue behavior has not been tested in this phase.
