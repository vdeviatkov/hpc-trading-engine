# Running the market data recorder

`hte_market_recorder` records Coinbase public market data (level2, trades and
heartbeats) to event logs for later research and backtesting. It uses no
credentials and never sends orders.

## Quick start

```bash
cmake --preset release && cmake --build --preset release
./build/release/apps/hte_market_recorder --out data/coinbase
# Ctrl-C (SIGINT) or SIGTERM stops it cleanly.

# Verify integrity and deterministic re-normalization of the recording:
./build/release/apps/hte_log_inspect --verify-replay data/coinbase/*.hlog
```

Building it needs Boost (Asio and Beast, headers only) and OpenSSL 3:
`brew install boost openssl@3` or `apt install libboost-dev libssl-dev`.
Without a system Boost, CMake fetches a pinned Boost release; pass
`-DHTE_BUILD_NETWORK=OFF` to skip networking entirely.

## Options

| Option | Default | Meaning |
|---|---|---|
| `--products LIST` | `BTC-USD,ETH-USD,SOL-USD` | Comma-separated Coinbase product ids |
| `--out DIR` | `data/coinbase` | Output directory (gitignored under `data/`) |
| `--rotate-mb N` | 256 | Start a new file after N MiB |
| `--rotate-minutes N` | 60 | Start a new file after N minutes |
| `--max-disk-gb N` | 20 | Stop when `*.hlog` in DIR reach N GiB |
| `--duration-s N` | until signalled | Stop after N seconds |
| `--health-interval-s N` | 10 | Health log period |
| `--stale-timeout-s N` | 5 | Reconnect if no message arrives for N seconds |
| `--no-normalized` | off | Record raw messages only |

## What it does

1. Fetches reference data for every product from the public REST API. It
   exits non-zero if any product is unknown or its data is inconsistent.
2. Connects to `wss://advanced-trade-ws.coinbase.com` over TLS (verified
   certificate, SNI), subscribes to `heartbeats`, `level2` and
   `market_trades`.
3. For each message, writes the **raw text first** (source of truth), then
   the normalized events, and keeps an in-memory L2 book per product for
   health reporting.
4. Reconnects with exponential backoff (1 s doubling to 60 s, with jitter)
   after errors, stale feeds, sequence gaps or protocol errors.
5. Annotates every connect, subscribe, disconnect, gap and error in the log.

### Files and rotation

Files are named `coinbase-<UTC start>-<n>.hlog`, and existing files are never
overwritten. Each file is **self-contained**: it begins with a session
annotation and the instrument definitions. Rotation forces a reconnect, so
each file starts with fresh book snapshots and can be replayed on its own.
The cost is a short coverage gap at each rotation (about 1 s in tests),
which is annotated in the log.

The format is described in `include/hte/data/event_log.hpp`. Every record has
its own CRC-32C, so a crash leaves a file that readers handle cleanly up to
the last complete record (`hte_log_inspect` reports `truncated_tail`).

### Failure policy

- Any **write error** (e.g. disk full) stops the recorder with exit code 1.
  It never continues while silently losing data.
- When the **disk budget** (`--max-disk-gb`) is reached, the recorder stops
  with exit code 2. It never deletes old recordings.
- Data is flushed to the OS every second, and each file is fsynced when
  closed.

### Health log

Every `--health-interval-s` seconds the recorder prints one line to stdout:

```
2026-12-13T03:33:07Z HEALTH connected=1 msgs=510 msg/s=50 events=76579 trades=157 snapshots=3
  gaps=0 errors=0 connects=1 file_mb=13 | BTC-USD valid 48076.96/48076.97 lv=12060/26959 | ...
```

Watch for `connected=0`, rising `gaps`, `errors` or `connects`, books that
aren't `valid`, and `CROSSED`.

## Data volume

Measured on 2026-12-13 for BTC-USD, ETH-USD and SOL-USD in a quiet market:

- Raw messages: about **3 GB/day** in steady state.
- Normalized events add roughly 30–60% on top.
- Each reconnect or rotation re-records full snapshots, about 14 MB for these
  three products.

Plan for about **5 GB/day** with defaults. Volume scales with market
activity, so check `file_mb` in the health log. For long-term collection,
`--no-normalized` saves space, because normalized events can always be
regenerated from raw messages, deterministically.

## Running 24/7 (systemd)

Run it on an always-on Linux machine (the Linux workstation, a Raspberry Pi
5 or a small VPS), not on a laptop. When a Mac sleeps, the process is
suspended. In testing a 4.5-minute suspension resumed without sequence gaps,
but a longer one would end in a disconnect.

```ini
# /etc/systemd/system/hte-recorder.service
[Unit]
Description=HPC Trading Engine market data recorder
After=network-online.target
Wants=network-online.target

[Service]
User=hte
WorkingDirectory=/opt/hte
ExecStart=/opt/hte/hte_market_recorder --out /var/lib/hte/coinbase --max-disk-gb 200
Restart=on-failure
RestartSec=30
# Exit code 2 = disk budget exhausted: needs operator action, do not restart.
RestartPreventExitStatus=2

[Install]
WantedBy=multi-user.target
```

`journalctl -u hte-recorder -f` shows the health log.
