# Nasdaq TotalView-ITCH 5.0

Decoder and order-level (L3) book for Nasdaq TotalView-ITCH 5.0 historical
files. Code: `include/hte/itch/` (header-only decoder and BinaryFILE framing)
and `src/itch/order_book.cpp`. The tool is `hte_itch_replay`.

## Sources (consulted 2026-12-12)

- [Nasdaq TotalView-ITCH 5.0 specification](https://nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/NQTVITCHspecification.pdf):
  message formats (all field offsets and lengths are taken from its tables)
- [BinaryFILE 1.00](https://m.nasdaqtrader.com/content/technicalSupport/specifications/dataproducts/binaryfile.pdf):
  framing of historical files
- [Historical ITCH via SFTP](https://m.nasdaqtrader.com/content/technicalSupport/specifications/dataproducts/ITCHFTP.pdf):
  states that historical 5.0 files use the BinaryFILE format

## Format summary

- **Framing (BinaryFILE):** each message is a 2-byte big-endian payload
  length followed by the payload. A zero-length message marks the end of the
  session; a file without one "is incomplete".
- **Data types:** integers are big-endian and unsigned. Alpha fields are
  ASCII, left-justified and space-padded. `Price(4)` has 4 implied decimals
  (maximum 200,000.0000); `Price(8)` has 8. Timestamps are 6-byte
  nanoseconds since midnight. The stock locate code (offset 1) identifies the
  instrument for the day and is assigned via the Stock Directory (`R`).
- **23 message types** are decoded with exact length checks: S, R, H, Y, L,
  V, W, K, J, h, A, F, E, C, X, D, U, P, Q, B, I, N, O.

## Book semantics (spec §1.3–1.5)

| Message | Effect on the displayed book |
|---|---|
| `A`, `F` Add Order | New order at the back of its price level |
| `E` Executed, `C` Executed with Price | Reduce displayed shares (cumulative); remove at zero |
| `X` Cancel | Reduce displayed shares (cumulative); remove at zero |
| `D` Delete | Remove the order |
| `U` Replace | Remove the original; add a new order with the new reference number, price and shares, keeping side and stock (loses time priority) |
| `P` Trade, `Q` Cross Trade, `B` Broken Trade | None (non-displayed or crossed executions) |

Inconsistent messages (unknown reference, over-fill, duplicate reference,
invalid side, capacity exceeded) are counted, not guessed at. On a valid
complete file all of them must be zero.

## Sample data

Nasdaq publishes sample files at `https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/`.
This project uses `01302019.NASDAQ_ITCH50.gz` (4,764,426,091 bytes,
SHA-256 `8c97b5b1…0be`), which decompresses to 11,245,883,092 bytes.

- The data is stored outside the repository (e.g. `~/hte-data/itch/`) and is
  **never committed**. Its redistribution terms haven't been reviewed.
- The published `.md5sum` files return HTTP 404 (the server doesn't serve
  that extension). Integrity was checked with gzip's CRC-32 (`gunzip -t`)
  and by the decoder: zero length errors, zero unknown types.

### Observed in the 2019-01-30 file

- It has **no BinaryFILE end-of-session marker**, but it does contain System
  Event `C` (End of Messages), the documented last message of the day.
  `hte_itch_replay` reports both and treats `C` without a truncated frame as
  complete.
- 368,366,634 messages from 03:03:59.688 to 20:05:00.000. Adds (`A`+`F`):
  164.7 M; deletes 158.3 M; replaces 27.2 M; executions 8.3 M; cancels 4.7 M.
- Peak simultaneously live orders: 1,742,866; peak price levels: 707,130.
  The largest order reference number is 329,176,641.
- Every execute, cancel, delete and replace refers to a live order, and the
  book drains to **0 orders at end of day**. The book is never crossed at
  checkpoints from pre-market through after-hours.

## Usage

```bash
gunzip -k 01302019.NASDAQ_ITCH50.gz
./build/release/apps/hte_itch_replay 01302019.NASDAQ_ITCH50 --audit \
    --symbols AAPL,MSFT --at 09:30:00 --at 15:59:59
# --mode parse            decode only
# --latency               per-message latency histogram (rdtsc on x86)
# --index paged|paged12|identity|mix   order-reference index (see phase5.md)
# --max-orders N          order pool capacity (peak was 1.74 M on this day)
```

## Limitations

- Historical files only. Live MoldUDP64/SoupBinTCP session handling is out of
  scope (no feed access).
- The ITCH book is venue-specific (keyed by reference number and stock
  locate). It isn't yet translated into normalized `MarketEvent`s; L3 event
  types will be added when a consumer needs them.
- No MPID-level aggregation; NOII, RPII and DLCR messages are decoded but
  not interpreted.
- Timestamps are nanoseconds since midnight. Combining them with the session
  date (from the filename) is left to the caller.
