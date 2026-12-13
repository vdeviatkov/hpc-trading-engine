# Coinbase Advanced Trade adapter (market data)

Public market data only: level2 order book, trades and heartbeats. No
authentication and no order entry; execution comes in a later phase.

Code: `include/hte/adapters/coinbase/`, `src/adapters/coinbase/` (protocol,
reference data, normalization, with no networking) and `src/net/` (TLS
WebSocket and HTTPS clients).

## Sources

Implemented from the official documentation only, consulted 2026-12-12:

- [WebSocket overview](https://docs.cdp.coinbase.com/coinbase-app/advanced-trade-apis/websocket/websocket-overview):
  subscribing, sequence numbers, ignoring unknown message types
- [WebSocket channels](https://docs.cdp.coinbase.com/coinbase-app/advanced-trade-apis/websocket/websocket-channels):
  endpoints, public vs authenticated channels, heartbeats keep-alive
- [WebSocket rate limits](https://docs.cdp.coinbase.com/coinbase-app/advanced-trade-apis/websocket/websocket-rate-limits)
- [AsyncAPI specification](https://docs.cdp.coinbase.com/api-reference/advanced-trade-api/advanced-trade-asyncapi.json):
  exact message schemas
- [Get Public Product](https://docs.cdp.coinbase.com/api-reference/advanced-trade-api/rest-api/public/get-public-product):
  reference data

## Protocol summary (as documented)

| Item | Value |
|---|---|
| Endpoint | `wss://advanced-trade-ws.coinbase.com` (public channels need no JWT) |
| Subscribe | `{"type":"subscribe","channel":"<name>","product_ids":[...]}`; **one channel per message**; first subscribe within **5 s** |
| Keep-alive | Channels close after 60–90 s without updates; subscribe to `heartbeats` (one message per second) |
| `level2` | Messages arrive on channel `l2_data`; events are `snapshot` or `update` with `updates[]` of `{side: bid\|offer, event_time, price_level, new_quantity}`. `new_quantity` is the **absolute** size, and `"0"` removes the level |
| `market_trades` | Events are `snapshot` or `update` with `trades[]` of `{trade_id, product_id, price, size, side, time}`. `side` is the **maker's** side. Trades are batched over 250 ms |
| Ordering | Every message has `sequence_num`; gaps mean dropped messages |
| Forward compatibility | New message types may appear and must be ignored |
| Rate limit | 8 connections and 8 unauthenticated messages per second per IP |
| Reference data | `GET https://api.coinbase.com/api/v3/brokerage/market/products/{product_id}` (public) |

## Observed behaviour (live, 2026-12-13)

These are verified by recording BTC-USD, ETH-USD and SOL-USD. They are
empirical observations, not documented guarantees:

- **`sequence_num` is per connection, across all channels.** It starts at 0
  (the `subscriptions` acknowledgement) and increases by exactly 1 per
  message, interleaving heartbeats, `l2_data` and `market_trades`. This
  matches the AsyncAPI spec ("per-connection message sequence number"). It
  contradicts the overview page ("increasing integer values for each
  product"). Across several recordings totalling about 13,000 messages and
  six connections, no gaps were observed.
- A level2 snapshot arrives as **one message per product**. BTC-USD had
  about 39,000 levels (12k bids and 27k asks), several MB of JSON.
- Timestamps use RFC 3339 with variable fraction length (6, 8 or 9 digits).
  The heartbeat's `current_time` is **not** RFC 3339
  (`"2026-12-13 03:32:58.62071857 +0000 UTC m=+…"`), so it isn't parsed.
- `subscriptions` acknowledgements look like
  `{"channel":"subscriptions",…,"events":[{"subscriptions":{…}}]}`. The format
  isn't in the AsyncAPI spec, so they are ignored.
- Message rate for the three products was about 40–50 messages/s in a quiet
  market.
- Reference data: `price_increment` and `quote_increment` were both 0.01;
  `base_increment` and `base_min_size` were 0.00000001.

## Normalization (`coinbase::FeedHandler`)

| Venue data | Normalized events |
|---|---|
| `l2_data` snapshot for a product | `BookResetEvent`, then one Snapshot `BookLevelUpdate` per level, then `BookSnapshotEndEvent` |
| `l2_data` update | One Delta `BookLevelUpdate` per level (quantity is absolute; 0 removes) |
| `market_trades` update | `TradeEvent` per trade. Aggressor = **opposite** of the documented maker side |
| `market_trades` snapshot | Skipped (counted). This is recent history sent on subscribe; emitting it would duplicate trades after reconnects. It stays in the raw recording |
| `heartbeats` | Counted only (liveness comes from the stale-feed timeout) |
| `subscriptions`, other or unknown channels | Ignored (counted) |

Timestamps: `exchange_time` is the update's `event_time` or the trade's
`time` (the message `timestamp` for reset and end markers), `receive_time` is
the local wall clock when the frame was read, and `venue_sequence` is the
message's `sequence_num`. Prices and sizes are parsed exactly into the 1e-9
fixed-point types. More precision than that is a protocol error.

### Fail-closed policy

Any of the following makes the handler emit `BookResetEvent` for every
synchronized product and return a status that makes the recorder reconnect.
On a new connection, fresh snapshots resynchronize the books.

- `sequence_num` not exactly previous + 1, including reordering
- malformed JSON, missing or ill-typed fields, unknown enum values
- unparseable or over-precise decimal, invalid timestamp
- a top-level `{"type":"error"}` message (format undocumented; the raw text
  is logged)

Updates for a product before its first snapshot are dropped and counted.

## Reference data

`coinbase::parse_product()` maps the Get Public Product response to an
`InstrumentSpec`:

- tick size = `price_increment`, or `quote_increment` if absent
- lot size = `base_increment`
- minimum quantity = `base_min_size`
- minimum notional = `quote_min_size`

Only `product_type == "SPOT"` is accepted, and the spec must pass
`validate()`. The recorder fetches this at startup for every product, and
fails to start if any product is unknown or inconsistent.

## Known limitations

- No order-book checksum is available in this feed, so book correctness rests
  on sequence continuity and snapshot resync.
- Rotation-driven reconnects and any real disconnects leave short gaps in
  coverage (about 1 s in tests). They are annotated in the log.
- `trade_id` is not carried into `TradeEvent` (it remains in the raw message).
- `-USDC` products other than USDT-USDC and EURC-USDC mirror `-USD` products
  on market data channels (documented). Subscribe to the `-USD` id.
- The venue error message format is undocumented and is treated as fatal for
  the connection.
