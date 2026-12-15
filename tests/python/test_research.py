"""Offline integration tests run by the research CMake preset."""
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest

import polars as pl
import pyarrow.parquet as pq
import hte


class Research(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.log = self.root / "test.hlog"
        self.out = self.root / "test.parquet"
        subprocess.run([fixture, self.log], check=True)

    def test_financial_types(self):
        price = hte.Price.parse("10.000000001")
        size = hte.Quantity.parse("0.5")
        self.assertEqual(price.raw, 10_000_000_001)
        self.assertEqual(price, hte.Price.from_raw(price.raw))
        self.assertEqual(str(size), "0.5")
        self.assertEqual(hte.notional(price, size, hte.RoundingMode.UP),
                         hte.Amount.parse("5.000000001"))
        self.assertEqual(hte.notional(price, size, hte.RoundingMode.DOWN).raw, 5_000_000_000)
        with self.assertRaises(ValueError):
            hte.Price.parse("1.0000000001")
        with self.assertRaises(ValueError):
            hte.notional(price, hte.Quantity.parse("1000000000"), hte.RoundingMode.UP)
        with self.assertRaises(TypeError):
            hte.notional(size, price, hte.RoundingMode.UP)
        with self.assertRaises(TypeError):
            hte.Quantity.parse(0.5)
        for invalid in [True, 1.5]:
            with self.assertRaises(TypeError):
                hte.Price.from_raw(invalid)
        with self.assertRaises(ValueError):
            hte.Amount.from_raw(2**63)
        with self.assertRaises(TypeError):
            hte.ScheduledOrder(True, hte.Side.BUY, price, size)

    def test_typed_batches_and_parquet(self):
        batches = list(hte.event_batches(self.log, 3))
        self.assertEqual([len(b) for b in batches], [3, 3, 3, 1])
        self.assertEqual(hte.to_parquet(self.log, self.out, 2), 10)
        self.assertEqual(pq.read_schema(self.out).metadata[b"hte.scale"], b"1000000000")
        frame = hte.scan_events(self.out).collect()
        self.assertEqual(frame.to_dicts(), [row for b in batches for row in b.to_pylist()])
        self.assertEqual(frame["ordinal"].to_list(), list(range(10)))
        self.assertEqual(frame["venue_sequence"][0], 2**64 - 1)
        self.assertEqual(frame["receive_ns"][0], 1_000_000_000)
        self.assertEqual(frame["exchange_ns"][0], 999_999_999)
        self.assertEqual(frame["kind"].to_list(), [
            "status", "book_reset", "book_level", "book_level", "book_snapshot_end",
            "trade", "quote", "quote", "bar", "status",
        ])
        self.assertEqual(frame["price_raw"][5], 99_000_000_001)
        self.assertIsNone(frame["price_raw"][1])
        self.assertEqual(frame["interval_ns"][8], 60_000_000_000)
        self.assertEqual(frame["status"][-1], "closed")
        self.assertEqual(frame["side"][2], "buy")
        self.assertEqual(frame["aggressor"][5], "sell")
        self.assertEqual(frame["tick_raw"][2], 10_000_000)
        quotes = hte.scan_events(self.out, symbol="X", kind="quote").collect()
        self.assertEqual(quotes["ask_price_raw"].to_list(), [100 * hte.SCALE] * 2)
        self.assertEqual(hte.summarize(self.out)["events"].sum(), 10)
        before = self.out.read_bytes()
        with self.assertRaises(FileExistsError):
            hte.to_parquet(self.log, self.out)
        self.assertEqual(before, self.out.read_bytes())

    def test_fail_closed(self):
        original = self.log.read_bytes()
        for i, data in enumerate([original[:-1], original[:-1] + bytes([original[-1] ^ 1])]):
            path = self.root / f"bad-{i}.hlog"
            path.write_bytes(data)
            with self.assertRaises(ValueError):
                hte.to_parquet(path, self.out, 1)
            self.assertFalse(self.out.exists())
            self.assertFalse(list(self.root.glob("*.partial")))
            reader = hte.EventReader(path)
            with self.assertRaises(ValueError):
                reader.read_batch(50)
            with self.assertRaises(ValueError):
                reader.read_batch(1)
            with self.assertRaises(ValueError):
                hte.backtest(path, "X", hte.Feed.QUOTE, hte.Quantity.parse("1"),
                             self.root / f"bad-{i}.journal")
        with self.assertRaises(ValueError):
            list(hte.event_batches(self.log, 0))

    def test_incomplete_bar_cannot_enter_dataset(self):
        path = self.root / "incomplete-bar.hlog"
        subprocess.run([fixture, path, "early-bar"], check=True)
        with self.assertRaisesRegex(ValueError, "bar received before"):
            hte.to_parquet(path, self.out, 2)
        self.assertFalse(self.out.exists())

    def test_cli_and_python_identical(self):
        for mode in ("book", "quote", "bar"):
            cli = self.root / (mode + ".cli")
            journal = self.root / (mode + ".python")
            report = subprocess.check_output(
                [backtester, self.log, "X", mode, "1", cli], text=True)
            args = (self.log, "X", getattr(hte.Feed, mode.upper()), hte.Quantity.parse("1"), journal)
            result = hte.backtest(*args)
            self.assertEqual(report.split("\n", 1)[1], result["text"])
            self.assertGreater(result["fills"], 0)
            self.assertIsInstance(result["net_pnl"], hte.Amount)
            self.assertEqual(journal.read_bytes(), cli.read_bytes())
            with self.assertRaises(ValueError):
                hte.backtest(*args)

    def test_scheduled_orders(self):
        size = hte.Quantity.parse("1")
        args = (self.log, "X", hte.Feed.QUOTE, size)
        early = hte.ScheduledOrder(4_000_000_000, hte.Side.BUY, hte.Price.parse("100.01"), size)
        final = hte.ScheduledOrder(10_000_000_000, hte.Side.SELL, hte.Price.parse("98.99"), size)
        result = hte.backtest(*args, self.root / "scheduled", orders=[early, final])
        self.assertEqual(result["fills"], 1)
        self.assertEqual(result["position"], size)
        self.assertEqual(result["unused_orders"], 1)
        self.assertEqual(result["fees"].raw, 50_005_000)
        self.assertEqual(hte.backtest(*args, self.root / "empty", orders=[])["submitted"], 0)
        with self.assertRaises(ValueError):
            hte.backtest(*args, self.root / "unsorted", orders=[final, early])
        risk = hte.ScheduledOrder(0, hte.Side.BUY, hte.Price.parse("100.01"),
                                  hte.Quantity.parse("2"))
        result = hte.backtest(*args, self.root / "risk", orders=[risk])
        self.assertEqual((result["submitted"], result["rejected"]), (0, 1))


class Splits(unittest.TestCase):
    def test_boundaries(self):
        frame = pl.DataFrame({"receive_ns": [0, 1, 2, 2, 3, 4, 4, 5]})
        split = hte.chronological_split(frame, 2, 4)
        self.assertEqual([part.height for part in split], [2, 3, 3])
        split = hte.chronological_split(frame, 2, 4, gap_ns=1)
        self.assertEqual([part["receive_ns"].to_list() for part in split], [[0, 1], [3], [5]])

    def test_rolling_and_expanding(self):
        frame = pl.DataFrame({"receive_ns": range(100, 115)})
        widths = dict(train_ns=4, validation_ns=2, test_ns=2, gap_ns=1)
        folds = list(hte.walk_forward(frame, **widths))
        self.assertEqual(len(folds), 3)
        self.assertEqual([part.height for part in folds[-1]], [4, 2, 2])
        self.assertEqual(folds[0].validation["receive_ns"].to_list(), [105, 106])
        self.assertEqual([f.test["receive_ns"].to_list() for f in folds],
                         [[108, 109], [110, 111], [112, 113]])
        expanding = list(hte.walk_forward(frame, **widths, expanding=True))
        self.assertEqual([f.train.height for f in expanding], [4, 6, 8])
        self.assertEqual(expanding[-1].train["receive_ns"][0], 100)

    def test_invalid_windows_fail(self):
        for times in ([0, 2, 1], [0, None, 2], [1, 1, 1], [0.0, 1.0, 2.0], []):
            with self.assertRaises(ValueError):
                hte.chronological_split(pl.DataFrame({"receive_ns": times}), 1, 2)
        frame = pl.DataFrame({"receive_ns": range(10)})
        for gap in (-1, 2, 0.5):
            with self.assertRaises(ValueError):
                hte.chronological_split(frame, 2, 4, gap_ns=gap)
        for step in (1, 0, -1):
            with self.assertRaises(ValueError):
                list(hte.walk_forward(frame, train_ns=2, validation_ns=2, test_ns=2, step_ns=step))
        with self.assertRaises(ValueError):
            list(hte.walk_forward(frame, train_ns=8, validation_ns=2, test_ns=1))


if __name__ == "__main__":
    fixture, backtester = sys.argv[1:]
    unittest.main(argv=sys.argv[:1], verbosity=2)
