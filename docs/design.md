# price-app design

price-app follows dd's rules for [memory](../../dd/docs/memory.md), [threads](../../dd/docs/threads.md),
[applications](../../dd/docs/apps.md) and [tests](../../dd/docs/testing.md). This document holds what is particular to
it: what each part owns, the files it writes, the evaluation contract every run is held to, and how it reaches the
network.

## The parts

| Part | What it does |
| --- | --- |
| Acquisition | `cli download` fetches Binance's public archives, checks each against its SHA-256 sidecar and publishes it beside what is already there. |
| Bars and features | Binance trades or klines, or a generic OHLCV CSV, become an SPQB bar file; causal features are computed over it. |
| Environment and agents | The trading environment, the rule agents, a Q-table and a DQN on libnncpu's mlp. |
| Experiments | Walk-forward folds with baselines, a cost curve and controls; `patterns`, a study of bucketed drift; the metrics. |
| Store | Plain files: SPQB bar files, a run directory per experiment and `.alpha` models. libcandledb holds the Alpaca viewer's cache. |
| The CLI, `cli` | Parses a command, runs it on one thread and prints its result. |
| The experiment viewer, `app` | Charts bars with a run's positions and equity, or replays a model over CSV data. It reads and never writes. |
| The Alpaca viewer, `alpaca` | A read-only view of an Alpaca account, market data, and SEC, FRED and CFTC research, with an offline cache in libcandledb. |

`cli` and `app` link `price_core`, the library of everything but the programs. The Alpaca viewer links `alpaca.c`
and `common.c` alone: it shares no market model with the rest.

## Data

- **A series** (`pa_series`) owns its bars and, for generic data, one session id a bar, from the allocator it is given
  at `pa_series_init`; `pa_series_move` hands them on, and `pa_series_free` returns them.
- **A command** in the CLI owns its series, features, environment, agents and run writer, and frees them before it
  returns. Nothing outlives a command but the files it wrote.
- **A download** holds an archive, its checksum and its CSV in an arena; nothing reaches the disk before the checksum
  and the ZIP have passed, and the publication's staging file is the only thing written.
- **The experiment viewer** keeps one static `pa_viewer`: the loaded series, the model, the run's per-bar equity and
  position, and the view's block. A replay result is one packed block, `pa_replay_result`, made by the job and copied
  into the viewer's arrays when it arrives.
- **The Alpaca viewer** keeps one static `alpaca_app` with a page for each tab, its query and last snapshot, and the
  views. A request's result is one block, `job_result`, holding an account or a snapshot. Its keys live in an arena of
  their own that `fetch_online` frees before it returns, with the responses' arena.

## Threads

The CLI starts no thread: a walk, a fit and a download run on the caller's.

The experiment viewer makes a pool of one thread with one strand (`sys_tasks_create`, `sys_strand_start`) and posts
one job at a time, while `busy` disables the controls that would change what the job reads. The Alpaca viewer has two
threads and two strands, so the account and a tab load together; each strand runs one job, `wanted` notes that another
is due, and no control is disabled. A tab's job posts its saved entry first and the network's answer second. A job
posts its result as one block to the view with the view's generation (`pf_post_block`), and the view checks the block
with `dd_block_check` before reading it. Both viewers drop a result whose generation is stale, and the Alpaca viewer
one whose query is no longer its tab's. A replay asked for on the command line, before the window exists, runs on the
caller's thread.

## Acquisition and publication

- An archive's URL is built from its market (`spot`, `futures/um`, `futures/cm`), period, kind, symbol and date under
  `https://data.binance.vision/data/`; the sidecar is the same URL followed by `.CHECKSUM`.
- The digest is checked before the ZIP is opened. A missing ZIP is `DD_NOT_FOUND`, which `--skip-missing` may pass
  over; a missing sidecar is `DD_CHANGED`, which nothing passes over, so an archive is never read unverified.
- The ZIP must hold one regular member, stored or deflated (ZIP64 allowed), whose CRC and sizes agree with every
  record that names them. zlib inflates it in memory, within `--max-archive-bytes`, `--max-csv-bytes` and
  `--max-rows`; a window larger than 3660 archives is refused before the first request.
- `pa_publish_download` writes a file through `destination.lock`, held and never deleted, and `destination.part`,
  created exclusively and flushed, then moves it into place. With `--force` the file it replaces is kept as
  `destination.previous`, which must not exist already; without it an existing file is kept.
- `--fixtures DIR` reads archives from a directory instead of the network, and never falls back to it. The tests
  that drive `cli download` link `tests/no_network_transport.c` in place of `transport.c`, so they cannot reach it.

## Bars and features

An SPQB file is the magic `SPQB`, a version, the interval in milliseconds, the bar count and the symbol, then the bars
as the 72-byte `pa_bar`, written verbatim. Version 1 is Binance's: bars aggregated from trades or klines on a UTC
clock, an empty slot carrying the previous close. Version 2 is generic: it adds the source, currency, calendar, price
basis and whether volume is present, and one session id a bar. The data hash, `pa_hash_bars`, is FNV-1a over the
symbol, interval and bars, and for version 2 over the metadata and sessions too, so changing the calendar or currency
changes the identity. The writer checks what the reader checks, so no file is made that a reader would refuse: times
increase without overlapping, prices are finite and positive with low <= open/close <= high, and version 1's flows and
trade counts are nonnegative. Bars stay in this file rather than in libcandledb, whose faster scan is too small a gain
to pay for a second format ([experiments.md](experiments.md#storage)).

A generic CSV is `time,open,high,low,close`, with `volume` and `session` optional, time being the bar's open in UTC
epoch milliseconds. With `--calendar utc` the session is the UTC date; any other calendar must supply session ids. The
importer keeps gaps as gaps and invents no bars or flow.

A Binance CSV's timestamps are epoch milliseconds, or microseconds for spot archives from 2025. The unit is read from the
digits, 13 or 16, and a file has one unit: a file that mixes them, or states its times in any other form, is refused,
so no time is read a thousandfold off. The builder keeps milliseconds and drops the sub-millisecond digits. A hole of
400000 bars or more is refused with `DD_LIMIT`: it is in the archive, not a quiet market, so it is neither filled nor
joined as one step. A shorter hole is filled with flat bars at the previous close.

Two feature profiles:

| Profile | Columns |
| --- | --- |
| `ohlc-v1`, generic | 11: `ret_1`, `ret_5`, `ret_15`, `ret_60`, `ret_300`, `trend_fast`, `trend_slow`, `vol_ratio`, `range_pos`, `pd_range_pos`, `pd_high_dist` |
| `binance-v1` | 20: the price columns, with `flow`, `activity`, `activity_surprise`, two harmonics of the time of day and the day of the week |

The environment appends the position, its unrealised result and how long it has been held. Normalisation is causal and
expanding, clamped at ±5, with the previous session's distances clamped at ±2. Warmup is 1740 bars, the long
volatility window plus the range window, and the previous session's levels exist only once that session has closed.
Lookbacks count bars, not time, so changing the interval changes every horizon.

## The evaluation contract

- **Causality**: the decision at bar t is made from bar t's close and earns the return from t to t+1. `cli audit`
  recomputes every feature over prefixes ending at eight probes and requires the value at each probe to be unchanged.
- **Windows**: each window is preceded by `--gap` bars, at least one. The last decision of a window earns its return to
  the next bar, so a gap of 0 would score training on the next window's first bar, and a negative gap overlaps the
  windows; both are refused before anything is written.
- **Execution**: `walk` fills at the decision bar's close, plus `--slippage-bps`. `fit` defaults to the next bar's
  open, which a policy can reach; `--fill same-close` is optimistic and the CLI says so. Costs are round trip:
  `--cost-bps` is halved for each change of position, and liquidation at the end of an episode is charged. A learner's
  reward charges the same switches and liquidation for every bar format, so it agrees with the log
  (`reward_costs=entry-switch-and-terminal`).
- **Agents**: `flat`, `long` and `short` hold one position; `random` changes it with probability 0.02 a bar;
  `crossover` follows `trend_fast` beyond ±0.5; `breakout` is long above the previous session's high; `qtable` learns
  over 225 states; `dqn` is a double DQN with replay, a target network, Huber loss and Adam, its gradient clipped at
  10. The ensemble is the vote of the seeds and holds its position on a tie: a split vote is no opinion.
- **Evidence**: every walk reports the baselines, each seed and the ensemble at 1, 2, 5 and 10 bps, a shuffled-returns
  control (shuffled only among returns of the same elapsed duration on generic data) and a rotated-timing control, the
  median by Sharpe of eight rotations. A rotation counter-rotates the returns the walk was scored on across every
  record, so each keeps its position, cost and elapsed time. If the shuffled control's ensemble Sharpe exceeds the
  real one's and 0.5, the walk prints `FAILED CONTROL` and exits 1. The console adds each variant's break-even cost
  and the headline by year. The controls and the cost curve re-score decisions; nothing is retrained for them.
- **Folds**: a fold is `--train`, `--gap` and `--test` bars, with `--valid` and a second gap before the test when there
  is a validation window, and a learner carries its weights or table into the next. With a validation window, each fold
  starts `--valid`, `--test` and two gaps after the last, so no validation bar is ever a test bar, in any fold, and the
  tests have holes between them. With `--valid 0` it starts `--test` bars after the last, and the tests are contiguous.
  A setting chosen on validation pooled over the folds still uses data later than the early tests
  ([experiments.md](experiments.md#what-the-evidence-can-bear)).
- **Selection**: parameters are chosen on `--valid`; the saved policy is the first seed, fixed before any test window
  is scored.
- **Annualisation**: generic data counts the scored transitions over their elapsed time on a 365.25-day year; Binance
  data counts its continuous interval.

## Runs and reproduction

A run is a new directory, `<agent>-<stamp>-m<ms>-s<seed>`, under `--out`, refused if it exists. It is text first, so
it reads without the program: `manifest.txt` (`key=value`), `metrics.csv`, `equity.csv`, `learning.csv` and the first
seed's `policy.csv` (Q-table) or `weights.bin` (DQN). The manifest records the agent, the evaluation contract
(`disjoint-validation-matched-random-v3`), the bar format and feature profile, the decision time and horizon, the data
hash, the seeds, windows, costs, the reward's costs (`reward_costs`) and hyperparameters, and
`dependency_manifest_sha256`, the hash of the pins. A DQN run also records `dqn_numerics`, `dqn_model_format` and
`libcmlp_revision`, the pinned libnncpu commit; `verify` reads that key back by that name. Real numbers are written to
17 significant digits, so they read back exactly.

The manifest is the run's last file. It is staged as `manifest.txt.part`, created exclusively and flushed, then moved
into place, which never replaces a name that is taken. It is written only after every other artifact is written and
checked, and after the console report, so a walk that fails anywhere leaves a directory without one. `list`, `report`
and `verify` take a run as complete by its manifest alone, so such a directory is omitted or refused.

`cli verify` re-hashes the bars (`DATA CHANGED`, exit 1), checks the contracts and the DQN's numerics and revision
(exit 2 on a mismatch), re-runs the configuration under `<root>/verify` and compares every artifact byte for byte
(`NOT REPRODUCED`, exit 1). A learner (`dqn` or `qtable`) recorded before its training reward charged the episode-end
liquidation has no `reward_costs` key, and is refused with `reward contract mismatch` (exit 2) rather than re-run to
other numbers. A reproduction needs the pinned build: `-DDD_SIBLINGS=OFF`. Determinism rests on
`pa_rng` seeded from the configuration, binary64 everywhere but the DQN, the DQN's checked binary32 conversion in
`network.c`, and the compiler flags in `price_options`.

## Models and replay

`cli fit` trains one DQN on the first `--train-percent` of a CSV's bars and writes one `.alpha` file, refusing an
existing one. The file is one line of text, `ALPHA1|ohlc-v1|` and then, separated by `|`, the fill contract
(`short-flat-long-next-open-v1` or `short-flat-long-next-close-v1`), the numerics, the interval, the time of the last
training bar, the cost, the slippage, the switch margin, the calendar, the symbol and the training bars' hash; the
network's mlp checkpoint follows. A checkpoint is written to a temporary file beside its path, flushed and moved into
place, and is never written over. Loading one refuses a network the DQN does not build - other than ReLU hidden units,
linear outputs and Adam, or with any parameter or optimizer state that is not finite - even when its shape fits.

`pa_model_replay` replays a model over a series with the same interval and calendar: features warm up on earlier bars,
and decisions start after the training cutoff unless `--all` asks for every date. `cli simulate` prints the result,
with `--baseline` replaying a rule under the same contract and `--controls` the medians of the controls; the viewer
charts it.

## The experiment viewer

`app` opens a model with CSV data (`--model`, `--data`, `--simulate`, `--all`) or SPQB bars with a run (`--bars` or a
path, `--run`); it refuses a mix of the two. Three charts, the price as candles, the position as a band and the equity,
follow one another's range. A run's overlay is shown only if its data hash matches the bars, and its rows join the
bars by exact timestamp; a malformed or truncated row rejects the whole overlay. `--offscreen` paints without a
window, reports and exits, and `-mcp` serves the window to an agent ([mcp.md](mcp.md)).

## The Alpaca viewer

The viewer's tabs are Market, Filings, Economy and Positioning, with the account in a side view. Market and the
account go to Alpaca, Filings to SEC, Economy to FRED and Positioning to the CFTC's public reporting service, all
through libfindata's client. A successful market or research result is written to `market-research-v2.cdb` in the
application's data folder, keyed by the FNV-1a hash of its mode, frame, filter and input. It is read back before every
fetch, so a tab has something to show at once, and alone when `--offline` is set; every entry is validated on reading.
Economy shows latest revised values, which carry look-ahead, so nothing the viewer shows feeds an experiment. The
account is never cached. `--demo`, `--offscreen` and agent mode use built-in data and touch neither the network nor
the cache. Its use is in [alpaca.md](alpaca.md).

## Network and credentials

- Two programs reach the network: `cli download`, through `transport.c` over libdesktop's web client, and the Alpaca
  viewer, through libfindata's system transport. Both send GET alone: the download's transport implements nothing
  else, and the viewer clears the client's POST. One research script, `tools/download_equity_context.py`, does too.
- The download names itself `price-app/1.0`, follows no redirect, checks every request with `fg_request_check`, and
  stops a request after ten minutes or past `--max-archive-bytes`. It fetches archives one at a time.
- The Alpaca viewer allows 8 seconds and 16 MiB a response. Its hosts are fixed: `api.alpaca.markets` (live) or
  `paper-api.alpaca.markets` (paper, the default) for the account, `data.alpaca.markets` for market data, and
  libfindata's own for SEC and FRED, and `publicreporting.cftc.gov`, where libfindata paces SEC's requests.
- Keys never appear in source, tests or CI. The Alpaca viewer reads them from `--env <file>`, or from the nearest
  `.env` found upward, for each request alone: `ALPACA_API_KEY` and `ALPACA_API_SECRET`, `SEC_USER_AGENT` (a name and
  contact address, which SEC asks for) and `FRED_API_KEY`. Without `SEC_USER_AGENT`, it sends SEC the contact the
  Filings tab saved in the application's settings (`sec`, `contact`). Keys are never written to the cache or the log,
  and agent mode reads none. The Binance archives need no key.
- `tools/download_equity_context.py` reads the same two Alpaca keys from the file `--env` names and fetches five-minute
  SIP bars from `data.alpaca.markets` with three workers, through no proxy and following no redirect. It waits 45
  seconds for a response, and retries a dropped connection and HTTP 429, 500, 502, 503 and 504 after 1, 2, 4 and 8
  seconds, or longer if `Retry-After`, or for 429 `X-RateLimit-Reset`, asks, each wait at most 90 seconds. It keeps a
  CSV that exists, and publishes a new one only after its last page, through a `.part` file it flushes and hard-links
  into place, which never overwrites.

## Where this lives

| Part | Files and symbols |
| --- | --- |
| Acquisition | `download.c` `pa_download_binance`; `binance.c` `pa_binance_download`; `publication.c` `pa_publish_download`, `pa_publish_new`; `transport.c` `pa_transport_open` |
| Bars | `bars.c` `pa_write_bars`, `pa_read_bars`, `pa_hash_bars`, `pa_load_ohlcv_csv`, `pa_csv_time` (Binance's units), `pa_builder_fail` (the fill limit); `cli.c` `pa_bars_ohlcv` |
| Features | `features.c` `pa_build_features` |
| Environment and agents | `env.c` `pa_env_step`, `pa_env_charge`; `agents.c` `pa_make_agent`; `network.c` `pa_checked_float`, `pa_network_save_prefixed` |
| Experiments | `experiment.c` `pa_run_experiment`, `pa_write_manifest_entries`; `metrics.c` `pa_compute_metrics`; `patterns.c` |
| Runs | `run.c` `pa_run_writer_open`, `pa_run_writer_write_manifest` (published last), `pa_read_run_equity`; `cli.c` `pa_check_contracts`, `pa_compare_runs` |
| Models | `model.c` `pa_model_train`, `pa_model_load`, `pa_model_replay` |
| Experiment viewer | `app.c` `replay_job`, `replay_done`, `simulate` |
| Alpaca viewer | `alpaca_app.c` `load_env`, `fetch_online`, `run_job`, `load_page`, `check_providers`; `alpaca.c` `pa_alpaca_read_research`, `pa_alpaca_cache_read`, `pa_alpaca_cache_write` |
| Determinism | `common.h` `pa_rng`; `CMakeLists.txt` `price_options` |
