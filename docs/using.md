# Alpha Experiments - Train and View

A guide to running the CLI and the viewer: importing bars, running and verifying walk-forward experiments, reading
their outputs, and downloading Binance archives. [design.md](design.md) holds the contracts behind each step,
[experiments.md](experiments.md) the measured results and [mcp.md](mcp.md) the viewer's agent session.

The examples run `.\exe\cli.exe` and `.\exe\app.exe` from the repository root, as the
[README](../README.md#building-and-testing) builds them; `.\dd.ps1 train` and `.\dd.ps1 view` (`./dd` on Linux) build
Release and run the same programs with the arguments that follow. Options are `--name value` pairs, each given once: an
unknown, repeated or stray argument is refused by name, so no command runs on a value it was not given.

## Train a model, then simulate it

```powershell
$data = 'data\be-1m.csv'
.\dd.ps1 train fit --in $data --out models\be.alpha --symbol BE --interval 1m `
    --calendar XNYS --currency USD --source-name alpaca-sip --seed 7 --epsilon-decay 100000
.\dd.ps1 view --model models\be.alpha --data $data --simulate
```

Or open `dd view` and click **Load model**, **Load data**, then **Run simulation**. View aligns prices, the position
band, and cumulative net log return. Green is long, red is short, blank is flat or unscored, and gold marks a position
change. Select or hover a bar to read the position at that bar. For next-open models the marker appears on the
execution bar, not the signal bar. View simulates again each time; it saves no run artifacts.

`fit` uses the first 80% of the CSV by row count by default. Replay starts after the saved training cutoff; earlier
data supplies causal indicator warmup. **All dates** includes any training overlap and is not a holdout result. You
can load a different canonical CSV at the model's nominal interval and with the same session convention. The producer
is responsible for that convention and interval; View cannot distinguish gaps from a different sampling schedule. The
training ticker identifies the model, not a requirement for the replay CSV.

`dd train simulate --model models\be.alpha --data <csv>` prints summary metrics and a buy-and-hold comparison without
writing a record. Pass `--all` to include earlier dates or `--cost-bps` to override the round-trip cost. Training and
replay fill at the next observed open by default. Add `fit --slippage-bps 2` for a 2 bps charge on each side, in
addition to the round-trip cost. The model stores the fill rule and slippage. `fit --fill same-close` fills at the
decision bar's close, an optimistic contract the CLI labels as such. Use `simulate --baseline breakout` (or `flat`,
`long`, `short`, `crossover`) to compare an untrained rule on the same replay, and `--controls` to compare against
eight rotations and eight duration-matched shuffles of returns with unchanged positions and costs. Next-open prices
are trade prints, not executable bid/ask quotes. `fit --train-percent 100` reserves no holdout and requires **All
dates** on the same file; use a separate later CSV to get a chronological test.

## Generic OHLC/OHLCV input

Use a single CSV with a header row. Required columns are `time,open,high,low,close`; `volume` and `session` are
optional, and columns may be reordered.

```csv
time,open,high,low,close,volume,session
1709933400000,100,101,99,100.5,1200,20240308
1709934300000,100.5,102,100,101.5,950,20240308
1710181800000,102,103,101,102.5,1800,20240311
```

This short example illustrates the schema; training needs substantially more history for indicator warmup and
chronological windows.

- `time` is the **bar-open timestamp in UTC epoch milliseconds**. No automatic seconds/microseconds or local-time
  inference is performed.
- Prices must be finite and positive, with consistent OHLC bounds. Rows must be ordered, unique and non-overlapping at
  the declared interval.
- Omit `volume` when unavailable. If supplied, every volume must be finite and nonnegative. Missing volume is not
  treated as observed zero activity.
- With `--calendar utc`, omit `session`; sessions are UTC dates.
- Any other calendar label requires `session`: nonnegative, nondecreasing integer IDs, repeated for bars in the same
  session. The data producer supplies these IDs from its calendar. `XNYS`, for example, is a recorded label, **not** a
  built-in holiday/DST calendar.
- Gaps remain gaps. The importer neither fabricates bars across closures nor claims to distinguish a closure from
  missing source data. Validate coverage upstream. Generic input is already aggregated; it is not resampled.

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

The window sizes are examples, not tuned settings. Select on validation only and compare matched calendar spans.
With `--valid`, folds step far enough apart that no validation window overlaps a test, which leaves holes between the
tests. A fixed rule chooses nothing: give it `--valid 0` to test every bar
([design.md](design.md#the-evaluation-contract)). `--huber-delta` sets the error, in basis points, at which the DQN's
loss turns linear; the default is 1.
`patterns --block` is an explicit number of observed bars for generic data; do not assume 26 suits another interval
or market. Trade-flow and UTC-seasonality studies are unavailable in the generic profile.

The generic import writes **SPQB v2**, with the market metadata and a session id a bar, and walks over it use the
eleven price-only columns of `ohlc-v1` plus three position-state columns; Binance's SPQB v1 files keep the
twenty-column `binance-v1` profile ([design.md](design.md#bars-and-features)). `bars` refuses an existing output file,
in either format.

Available agents: `flat`, `long`, `short`, `random`, `crossover`, `breakout`, `qtable`, `dqn`. An ensemble votes
across the configured seeds. The default is `dqn`; start research with the constants and rules rather than assuming
the most complex agent is better.

## Costs, outputs and limitations

Every experiment reports 1, 2, 5 and 10 bps round-trip costs, plus the requested cost if different, with shuffled and
rotated headline controls. The requested cost defaults to 5 bps. `--slippage-bps` adds a one-way charge. Generic data
rejects `--cost-activity`: it has no trade counts. The console prints each variant's break-even round-trip cost
(`b/e bps`), then the headline by calendar year (or month) beside the market return and a rotated timing control
inside each period, so concentration in one period and decay are visible at once.

`walk` decides on information through a bar's close and fills at that close plus slippage, earning the return to the
next observed close, an overnight gap included; `.alpha` models fill at the next open by default
([design.md](design.md#the-evaluation-contract)). Funding, borrow, financing, dividends, contract rolls, short-sale
restrictions and real order execution are **not** modelled. Adjusted prices are research inputs, not necessarily
executable prices. A positive backtest is not a claim of tradeability.

Each run writes `manifest.txt`, `metrics.csv`, `equity.csv`, a policy where the agent has one, and `learning.csv` for
learners. `equity.csv` records the out-of-sample ensemble position as `-1`, `0` or `1`. Its timestamp identifies the
input bar; the decision is not available until that bar closes. If the shuffled control's ensemble Sharpe exceeds the
real one's and 0.5, `walk` prints `FAILED CONTROL` and exits 1.

`manifest.txt` is written last, once every other file is written and checked. A walk that fails leaves its directory
without one: `list` omits it, and `report` and `verify` refuse it. Remove such a directory by hand. `--gap` must be at
least 1 bar, because the last decision of a window earns its return to the next bar; with no gap that return would be
scored on the next window's first bar ([design.md](design.md#the-evaluation-contract)).

```powershell
.\exe\cli.exe list
.\exe\cli.exe report --run <id>
.\exe\cli.exe verify --run <id>
.\dd.ps1 view --bars data\bars\EXAMPLE-15m.bin --run runs\<id>
```

`verify` checks the data/metadata hash and feature/prediction contract before re-running the recorded configuration,
then requires the rerun's result artifacts to be byte-identical to the recorded ones (exit 1 otherwise). A run that
prints `FAILED CONTROL` also exits 1 when it reproduces, so read the last line. Generic annualisation uses the elapsed
time of scored transitions; exposure fractions remain fractions of observed bars.

In **View**, use **Open bars** to choose the run's SPQB file and **Open saved run** to choose the directory
containing `manifest.txt` and `equity.csv`. View shows the model's recorded decisions and cumulative net log return,
not live orders or a new prediction. It joins equity to bars by exact timestamps, including session gaps. Opening new
bars clears the old overlay; a failed load leaves the current charts in place. **Show all bars** resets the chart
range. `dd view --offscreen` paints, prints its status and exits without showing a window.

## Binance acquisition and reproduction

```powershell
.\exe\cli.exe download --kind klines --symbol ETHUSDT --source 1m `
    --from 2024-07-01 --to 2024-07-01
.\exe\cli.exe bars --in data\klines\ETHUSDT\1m --out data\bars\ETHUSDT-15m.bin `
    --interval 15m --symbol ETHUSDT
```

Binance import detects trades versus klines. Native klines default to their source interval and can only be
aggregated to whole multiples of it. Daily and monthly archives land in the same directory: keep only one of them for
any date. Overlapping or repeated klines and out-of-order trades are refused, never merged. Every kline in a file must
span what its first one does and fall inside one output bar. Malformed numeric fields and invalid prices, volumes or
counts fail the import; they are not skipped or replaced with gap-filled bars.

Timestamps are epoch milliseconds (13 digits), or microseconds (16 digits) for spot archives from 2025. Each file has one
unit; a file that mixes them, or states its times in neither form, is refused by name, so a time is never read a
thousandfold off. A hole of 400000 bars or more is refused with the bars it spans and where it starts, rather than
filled: import the missing archives, or use a longer `--interval`.

Downloads support `trades`, `aggTrades`, `klines`, `fundingRate` and `metrics`. `aggTrades`, `fundingRate` and
`metrics` remain raw downloads, not invented feature data. `--market um|cm|spot` selects acquisition routes; that does
not certify their units for the USD-M reproduction importer. In particular, spot timestamps can be microseconds and
coin-margined volumes are contracts.

SHA256 sidecars and archive/schema checks are mandatory. `--fixtures DIR` selects offline responses without network
fallback; an explicitly empty value is invalid. A positive `--max-rows` replaces the default 10,000,000 typed-row
limit. `--max-archive-bytes` and `--max-csv-bytes` control independent byte limits. Only missing ZIPs, not missing
checksums, may be skipped (`--skip-missing`).

With `--force` a download keeps the file it replaces as `.previous`
([design.md](design.md#acquisition-and-publication)). After a failure, inspect any `.part` or `.previous` file left
behind, and leave the `.lock` files in place. A DQN checkpoint in the binary64 network's SPQN format is refused, not
converted ([experiments.md](experiments.md#a-binary64-network)).

## Where this lives

| Step | Files |
| --- | --- |
| The commands and their options | `src/cli.c` |
| Training and replaying a model | `src/model.c` |
| Bars and the generic import | `src/bars.c`, `src/cli.c` `pa_bars_ohlcv` |
| Walk-forward experiments and controls | `src/experiment.c` |
| The patterns study | `src/patterns.c` |
| Downloads and publication | `src/download.c`, `src/binance.c`, `src/publication.c` |
| The viewer | `src/app.c` |
