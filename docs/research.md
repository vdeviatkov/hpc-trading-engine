# Offline Python research

The `research` preset builds a nanobind extension and a Python module
under `build/research/python`. The extension links only the C++ core.
No venue connection, keys or live order gateway are involved.

## Build and test

Use CPython 3.11 or newer with development headers and the normal
[C++ build tools](../README.md#building). Run from the repository root.

```sh
python3 -m venv .venv
. .venv/bin/activate
python -m pip install -r python/requirements.txt
cmake --preset research -DPython_EXECUTABLE="$VIRTUAL_ENV/bin/python"
cmake --build --preset research
ctest --preset research
export PYTHONPATH="$PWD/build/research/python"
```

The preset disables network targets and benchmarks. The usual CMake
dependency downloads can still occur at configure time. Rebuild after
editing the Python source so CMake updates the copy in the build tree.
`ctest --preset research -R '^Python\.' -V` runs just the Python suite.
It generates a temporary recording using the production codec.

On macOS, Apple Clang uses the system C++ runtime. For a separate
Homebrew LLVM 21 build, use the matching runtime for both executables and
Python modules. With the virtual environment active, run

```sh
llvm="$(brew --prefix llvm@21)"
flags="-L$llvm/lib/c++ -Wl,-rpath,$llvm/lib/c++"
cmake --preset research -B build/research-llvm21 \
  -DCMAKE_CXX_COMPILER="$llvm/bin/clang++" \
  -DCMAKE_EXE_LINKER_FLAGS="$flags" -DCMAKE_MODULE_LINKER_FLAGS="$flags" \
  -DPython_EXECUTABLE="$VIRTUAL_ENV/bin/python"
cmake --build build/research-llvm21
ctest --test-dir build/research-llvm21 --output-on-failure
```

## Export and inspect

Use a closed, immutable recording with instrument definitions preceding
events. The examples use the local Phase 4 sample. Recordings and
research outputs are excluded from source control. Choose new output paths.

```sh
export LOG=data/coinbase/coinbase-20261213T033257Z-0.hlog
export OUT="$(mktemp -d)"
python -m hte "$LOG" "$OUT/events.parquet" --batch-size 8192
```

`hte.EventReader(path).read_batch(n)` returns up to n normalized event
dictionaries and an empty list at clean EOF. A cursor has one owner.
`hte.event_batches(path, batch_size)` yields typed Arrow tables. Iterate
to exhaustion to validate the entire input. A prefix cannot establish
that the tail is intact. The converter streams batches into a temporary
file and publishes with a same-directory hard link after a clean read
and close. Existing output, corrupt or truncated records, missing or
conflicting instrument definitions, regressing receive times, incomplete
bars and empty datasets fail the conversion.

The Parquet schema has metadata `hte.schema=1` and `hte.scale=1000000000`.

- Each normalized event gets a zero-based `ordinal` within its file.
  Keep it as the tie-breaker for equal `receive_ns` values.
  `exchange_ns` and `receive_ns` are signed UTC epoch nanoseconds.
  The original unsigned venue sequence survives unchanged.
- Each row carries venue, instrument ID, symbol, asset class, base and
  quote assets, session type, tick, lot and minimums. Instrument IDs are
  local to the recording.
- The seven event kinds are `trade`, `quote`, `book_level`, `book_reset`,
  `book_snapshot_end`, `bar` and `status`. Fields outside a row's event
  kind are null. All `*_raw` values are signed 64-bit fixed-point integers.
  Use `hte.Price.from_raw(n)`, `hte.Quantity.from_raw(n)` and
  `hte.Amount.from_raw(n)` for the corresponding financial types.
- Raw messages and annotations are omitted. Retain the original log for
  audit, gap analysis and replay. A level update is one aggregated price
  level. Reconstruct the book from reset, snapshot and delta events before
  using a best price. The exporter does not infer order-level liquidity.

```python
import os
from pathlib import Path
import hte

path = Path(os.environ["OUT"]) / "events.parquet"
summary = hte.summarize(path)                      # DuckDB aggregation
events = hte.scan_events(path)                    # lazy Polars scan
times = events.select("ordinal", "receive_ns").collect()
assert times.height == summary["events"].sum()
trades = hte.scan_events(path, symbol="BTC-USD", kind="trade").collect()
print(summary)
```

## Chronological evaluation

Use the time when information was available. Both helpers require
a nonempty Polars DataFrame with non-null, nondecreasing Int64
`receive_ns`. They preserve row order and keep equal timestamps together.
Cutoffs are exclusive and widths are integer nanoseconds. A positive gap
removes the start of the next partition. Choose a gap long enough for
the target horizon and fit transformations only on the training slice.

```python
second = 1_000_000_000
start = times["receive_ns"][0]
train, validation, test = hte.chronological_split(
    times, start + 20 * second, start + 30 * second, gap_ns=second
)
for fold in hte.walk_forward(times, train_ns=15 * second,
                             validation_ns=5 * second, test_ns=5 * second):
    print(fold.train.height, fold.validation.height, fold.test.height)
```

Walk-forward windows start at the first receive time. Training rolls
by default. Set `expanding=True` to keep the first training timestamp.
`gap_ns` adds space between windows without shortening their specified
widths. `step_ns` defaults to the test width and cannot be smaller.
Only complete folds through the last observed nanosecond are yielded.
An empty partition or insufficient data for one fold raises `ValueError`.
The helpers split frames in memory. They cannot establish that user
features or labels are causal.

## Run a native backtest

```python
clip = hte.Quantity.parse("0.001")
out = Path(os.environ["OUT"])
result = hte.backtest(os.environ["LOG"], "BTC-USD", hte.Feed.BOOK,
                      clip, out / "python.journal")
print(result["text"])
print(result["net_pnl"].raw, result["currency"])
```

This runs the [CLI execution exercise](backtesting.md) on the original
log. Choose `Feed.QUOTE` or `Feed.BAR` for those sources. The report
returns typed financial values, counts, optional statistical ratios,
`last_mark_ns`, `unused_orders` and formatted text. Parse decimal strings
exactly. For example, `hte.notional(hte.Price.parse("100.01"), clip,
hte.RoundingMode.UP)` returns an `Amount`. No financial input takes a
floating-point value.

Pass `orders=[]` to observe without trading. To evaluate precomputed
intents, pass a list of `hte.ScheduledOrder(available_ns, side, limit,
quantity)` in nondecreasing availability order. Use `hte.Side.BUY` or
`hte.Side.SELL`, a `Price` and a `Quantity`. The availability time must
include the latest input used for that decision. The engine cannot detect
a falsely early timestamp.

The binding copies the schedule once and releases the GIL during replay.
Each actionable observation can consume at most one intent, in input
order, strictly after its availability time. Waiting intents can persist
through a halt. Rejected intents are consumed. Unused ones are counted.
Every submission goes through the same risk checks and simulated OMS as
the CLI. One instrument, one UTC day, a fresh journal, fixed CLI costs
and limits apply. A failed run may leave an audit journal. The short
sample checks reproducibility only.
