"""Offline research over normalized hte logs."""
from _hte import (
    SCALE, Amount, EventReader, Feed, Price, Quantity, RoundingMode,
    ScheduledOrder, Side, backtest, notional,
)

from bisect import bisect_left
from collections.abc import Iterator
from pathlib import Path
from tempfile import NamedTemporaryFile
from typing import NamedTuple

import duckdb
import polars as pl
import pyarrow as pa
import pyarrow.parquet as pq


# One schema for all batches, even if a batch contains only resets. Financial
# fields are engine integers, never inferred from the first non-null row.
_SCHEMA = pa.schema(
    [
        ("ordinal", pa.uint64()),
        ("instrument_id", pa.uint32()),
        ("exchange_ns", pa.int64()),
        ("receive_ns", pa.int64()),
        ("venue_sequence", pa.uint64()),
        *((name, pa.string()) for name in (
            "symbol", "venue", "asset_class", "base_asset", "quote_asset",
            "session", "kind", "aggressor", "side", "update_kind", "status",
        )),
        *((name, pa.int64()) for name in (
            "tick_raw", "lot_raw", "min_quantity_raw", "min_notional_raw",
            "price_raw", "quantity_raw", "bid_price_raw", "bid_quantity_raw",
            "ask_price_raw", "ask_quantity_raw", "interval_ns", "open_raw",
            "high_raw", "low_raw", "close_raw", "volume_raw",
        )),
    ],
    metadata={"hte.schema": "1", "hte.scale": str(SCALE)},
)


def event_batches(path: str | Path, batch_size: int = 65536) -> Iterator[pa.Table]:
    """Yield normalized events in file order. Exhaust the iterator to check the tail."""
    if type(batch_size) is not int or batch_size <= 0:
        raise ValueError("batch_size must be a positive integer")
    reader = EventReader(path)
    while rows := reader.read_batch(batch_size):
        yield pa.Table.from_pylist(rows, schema=_SCHEMA)


def to_parquet(path: str | Path, output: str | Path, batch_size: int = 65536) -> int:
    """Export one closed log and atomically publish a new file after clean EOF."""
    output = Path(output)
    if output.exists():
        raise FileExistsError(output)
    count = 0
    with NamedTemporaryFile(dir=output.parent, suffix=".partial", delete=False) as tmp:
        temporary = Path(tmp.name)
    try:
        with pq.ParquetWriter(temporary, _SCHEMA, compression="zstd") as writer:
            for table in event_batches(path, batch_size):
                writer.write_table(table)
                count += table.num_rows
        if not count:
            raise ValueError("no normalized events")
        output.hardlink_to(temporary)
    finally:
        temporary.unlink(missing_ok=True)
    return count


def scan_events(path: str | Path, *, symbol: str | None = None,
                kind: str | None = None) -> pl.LazyFrame:
    """Lazy Polars scan, optionally filtered by symbol and event kind."""
    frame = pl.scan_parquet(path, glob=False)
    if symbol is not None:
        frame = frame.filter(pl.col("symbol") == symbol)
    if kind is not None:
        frame = frame.filter(pl.col("kind") == kind)
    return frame


def summarize(path: str | Path) -> pl.DataFrame:
    """DuckDB counts and receive-time coverage per venue, symbol and event kind."""
    with duckdb.connect(":memory:") as connection:
        result = connection.execute(
            """
            SELECT venue, symbol, kind, count(*) AS events,
                   min(receive_ns) AS first_ns, max(receive_ns) AS last_ns
            FROM read_parquet(?)
            GROUP BY venue, symbol, kind ORDER BY venue, symbol, kind
            """,
            [str(Path(path).resolve(strict=True))],
        ).to_arrow_table()
    return pl.from_arrow(result)


class Split(NamedTuple):
    train: pl.DataFrame
    validation: pl.DataFrame
    test: pl.DataFrame


def _times(frame: pl.DataFrame) -> pl.Series:
    if frame.schema.get("receive_ns") != pl.Int64 or frame.is_empty():
        raise ValueError("expected a nonempty frame with Int64 receive_ns")
    times = frame["receive_ns"]
    if times.null_count() or not times.is_sorted():
        raise ValueError("receive_ns must be non-null and nondecreasing")
    return times


def _split(frame: pl.DataFrame, times: pl.Series, start: int, train_end: int,
           validation_end: int, end: int, gap: int) -> Split:
    def window(left: int, right: int) -> pl.DataFrame:
        # Lower bounds keep a whole equal-time group on one side of each cut.
        first = bisect_left(times, left)
        last = bisect_left(times, right)
        if first >= last:
            raise ValueError("empty chronological partition")
        return frame.slice(first, last - first)

    return Split(
        window(start, train_end),
        window(train_end + gap, validation_end),
        window(validation_end + gap, end),
    )


def chronological_split(frame: pl.DataFrame, train_end_ns: int, validation_end_ns: int,
                        *, gap_ns: int = 0) -> Split:
    """Exclusive cutoffs in UTC ns. Omit gap_ns after train and validation."""
    times = _times(frame)
    if any(type(x) is not int for x in (train_end_ns, validation_end_ns, gap_ns)) or gap_ns < 0:
        raise ValueError("cutoffs and nonnegative gap must be integer nanoseconds")
    return _split(frame, times, times[0], train_end_ns, validation_end_ns, times[-1] + 1, gap_ns)


def walk_forward(frame: pl.DataFrame, *, train_ns: int, validation_ns: int, test_ns: int,
                 step_ns: int | None = None, gap_ns: int = 0,
                 expanding: bool = False) -> Iterator[Split]:
    """Yield complete time windows with rolling or expanding training data."""
    times = _times(frame)
    step = test_ns if step_ns is None else step_ns
    if any(type(x) is not int or x <= 0 for x in (train_ns, validation_ns, test_ns, step)):
        raise ValueError("window widths and step must be positive integer nanoseconds")
    if type(gap_ns) is not int or gap_ns < 0 or step < test_ns:
        raise ValueError("need a nonnegative gap and disjoint test windows")
    origin = times[0]
    width = train_ns + validation_ns + test_ns + 2 * gap_ns
    stop = times[-1] + 1
    if origin + width > stop:
        raise ValueError("data span is too short for one complete fold")
    for start in range(origin, stop - width + 1, step):
        train_end = start + train_ns
        validation_end = train_end + gap_ns + validation_ns
        yield _split(frame, times, origin if expanding else start, train_end,
                     validation_end, start + width, gap_ns)


if __name__ == "__main__":
    import argparse

    parser = argparse.ArgumentParser(description="Export a normalized event log to Parquet")
    parser.add_argument("log", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--batch-size", type=int, default=65536)
    args = parser.parse_args()
    print(f"Exported {to_parquet(args.log, args.output, args.batch_size)} events")
    print(summarize(args.output))
