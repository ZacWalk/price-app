# price-app - using it

A guide to running the CLI and the viewer: importing bars, running and
verifying walk-forward experiments, reading their outputs, and downloading
Binance archives. [design.md](design.md) holds the contracts behind each step,
[experiments.md](experiments.md) the measured results and [mcp.md](mcp.md) the
viewer's agent session.

The examples run `.\exe\cli.exe` and `.\exe\app.exe` from the repository root,
as the [README](../README.md#building-and-testing) builds them; `.\dd.ps1 run`
and `.\dd.ps1 app` (`./dd` on Linux) build Release and run the same programs
with the arguments that follow.

## Generic OHLC/OHLCV input

Use a single CSV with a header row. Required columns are
`time,open,high,low,close`; `volume` and `session` are optional, and columns
may be reordered.

```csv
time,open,high,low,close,volume,session
1709933400000,100,101,99,100.5,1200,20240308
1709934300000,100.5,102,100,101.5,950,20240308
1710181800000,102,103,101,102.5,1800,20240311
```

This short example illustrates the schema; training needs substantially more
history for indicator warmup and chronological windows.

- `time` is the **bar-open timestamp in UTC epoch milliseconds**. No automatic
  seconds/microseconds or local-time inference is performed.
- Prices must be finite and positive, with consistent OHLC bounds. Rows must
  be ordered, unique and non-overlapping at the declared interval.
- Omit `volume` when unavailable. If supplied, every volume must be finite and
  nonnegative. Missing volume is not treated as observed zero activity.
- With `--calendar utc`, omit `session`; sessions are UTC dates.
- Any other calendar label requires `session`: nonnegative, nondecreasing
  integer IDs, repeated for bars in the same session. The data producer supplies
  these IDs from its calendar. `XNYS`, for example, is a recorded label, **not**
  a built-in holiday/DST calendar.
- Gaps remain gaps. The importer neither fabricates bars across closures nor
  claims to distinguish a closure from missing source data. Validate coverage
  upstream. Generic input is already aggregated; it is not resampled.

```powershell
.\exe\cli.exe bars --format ohlcv --in data\raw\example.csv `
    --out data\bars\EXAMPLE-15m.bin --symbol EXAMPLE --interval 15m `
    --calendar XNYS --currency USD --source-name local-csv `
    --price-basis adjusted

.\exe\cli.exe audit --bars data\bars\EXAMPLE-15m.bin

.\exe\cli.exe walk --bars data\bars\EXAMPLE-15m.bin --agent qtable `
    --train 5000 --valid 1000 --gap 2000 --test 1000 `
    --episode 1000 --epochs 2 --seeds 3 --seed 7 --cost-bps 5 --out runs

.\exe\cli.exe patterns --bars data\bars\EXAMPLE-15m.bin --block 26
```

The window sizes are examples, not tuned settings. Select on validation only
and compare matched calendar spans. `patterns --block` is an explicit number
of observed bars for generic data; do not assume 26 suits another interval or
market. Trade-flow and UTC-seasonality studies are explicitly unavailable in
the generic profile.

Generic files use **SPQB v2**, carrying market metadata and session IDs.
They select eleven price-only features plus three position-state columns.
Existing output files are rejected by the generic importer. Binance SPQB v1
files retain their twenty-feature reproduction profile and are not migrated.

Available agents: `flat`, `long`, `short`, `random`, `crossover`, `breakout`,
`qtable`, `dqn`. An ensemble votes across the configured seeds. The native
default is `dqn`; start research with the constants and rules rather than
assuming the most complex agent is better.

## Costs, outputs and limitations

Every experiment reports 1, 2, 5 and 10 bps round-trip costs, plus the requested
cost if different, with shuffled and rotated headline controls. The requested
cost defaults to 5 bps. `--slippage-bps` adds a one-way charge. Generic data
rejects `--cost-activity`: it has no trade counts. The console prints each
variant's break-even round-trip cost (`b/e bps`), then the headline by calendar
year (or month) beside the market return and a rotated timing control inside
each period, so concentration in one period and decay are visible at once.

The decision uses information through a bar's close and applies to the next
observed close, including an overnight gap if present. Fills are modelled at
the decision close plus slippage. Funding, borrow, financing, dividends,
contract rolls, short-sale restrictions and real order execution are **not**
modelled. Adjusted prices are research inputs, not necessarily executable
prices. A positive backtest is not a claim of tradeability.

Each run writes `manifest.txt`, `metrics.csv`, `equity.csv`, a policy where the
agent has one, and `learning.csv` for learners. `equity.csv` records the
out-of-sample ensemble position as `-1`, `0` or `1`. Its timestamp identifies
the input bar; the decision is not available until that bar closes. If the
shuffled control beats the real headline outright, `walk` exits 1.

```powershell
.\exe\cli.exe list
.\exe\cli.exe report --run <id>
.\exe\cli.exe verify --run <id>
.\exe\app.exe --bars data\bars\EXAMPLE-15m.bin --run runs\<id>
```

`verify` checks the data/metadata hash and feature/prediction contract before
re-running the recorded configuration, then requires the rerun's result
artifacts to be byte-identical to the recorded ones (exit 1 otherwise). Generic
annualisation uses the elapsed time of scored transitions; exposure fractions
remain fractions of observed bars. The viewer joins equity to bars by exact
timestamps, including session gaps, and displays currency, calendar and price
basis. `app --offscreen` paints without showing a window, prints what it
painted and exits.

## Binance acquisition and reproduction

```powershell
.\exe\cli.exe download --kind klines --symbol ETHUSDT --source 1m `
    --from 2024-07-01 --to 2024-07-01
.\exe\cli.exe bars --in data\klines\ETHUSDT\1m --out data\bars\ETHUSDT-15m.bin `
    --interval 15m --symbol ETHUSDT
```

Binance import detects trades versus klines. Native klines default to their
source interval and can only be aggregated to whole multiples of it. Daily and
monthly archives land in the same directory: keep only one of them for any
date. Overlapping or repeated rows are refused, never merged.

Downloads support `trades`, `aggTrades`, `klines`, `fundingRate` and `metrics`.
`aggTrades`, `fundingRate` and `metrics` remain raw downloads, not invented feature data.
`--market um|cm|spot` selects acquisition routes; that does not certify their
units for the USD-M reproduction importer. In particular, spot timestamps can
be microseconds and coin-margined volumes are contracts.

SHA256 sidecars and archive/schema checks are mandatory. `--fixtures DIR`
selects offline responses without network fallback; an explicitly empty value
is invalid. A positive `--max-rows` replaces the default 10,000,000 typed-row
limit. `--max-archive-bytes` and `--max-csv-bytes` control independent byte
limits. Only missing ZIPs, not missing checksums, may be skipped
(`--skip-missing`).

Forced downloads (`--force`) retain the previous CSV as `.previous`, with
exclusive staging and per-destination OS publication locks. Inspect retained
`.part` or `.previous` files after failures; do not remove live writers'
`.lock` anchors. Old SPQN DQN checkpoints require their compatible application
revision and are rejected, not converted; so are DQN runs and checkpoints made
with the original libmlp library, before libnncpu's
([design](design.md#4-position-prediction-and-learning)).
