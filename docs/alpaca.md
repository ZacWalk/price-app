# Alpaca viewer

`alpaca` shows an Alpaca account and price charts, with company filings from SEC, economic data from FRED and hedge
funds' futures positions from the CFTC. It is read only: it places no orders and changes nothing in the account. What
it owns, its workers, its cache and how it reaches the network are in [design.md](design.md#the-alpaca-viewer); this
document is how to use it.

## Running it

`.\dd.ps1 alpaca` on Windows, or `./dd alpaca` on Linux, builds Release and runs the viewer from the repository root
with the arguments that follow.

| Argument | Effect |
| --- | --- |
| `--paper`, `--live` | The account to open; Paper is the default. |
| `--env <path>` | The `.env` file to read, in place of the nearest one ([Keys](#keys)). |
| `--symbol <symbol>` | The Market symbol to open with; `AAPL` by default. |
| `--offline` | Saved data alone: no keys, no network and no account ([Offline and the cache](#offline-and-the-cache)). |
| `--demo` | Built-in sample data: no keys, no network and no cache. |
| `--offscreen` | The demo without a window: it paints every mode, checks what it bound, prints one line and exits. |
| `--check-account`, `--check-providers` | Checks the keys and providers without a window ([Checking the keys](#checking-the-keys)). |
| `-gpu`, `-cpu` | libdesktop's renderer switches; software rendering is the default. |
| `-mcp`, `-tool:` | An agent session, which always shows the demo ([Demo and agent sessions](#demo-and-agent-sessions)). |

Any other argument, or `--env` or `--symbol` without a value, stops the viewer before it opens. A demo, offscreen or
agent run keeps its log and settings in memory; any other run keeps them under the name `AlphaExperimentsAlpaca`.

The window, **Alpha Experiments - Alpaca**, holds the **Portfolio** on the left and **Markets and research** on the
right, in four tabs: **Market**, **Filings**, **Economy** and **Positioning**. On opening, the viewer reads the
account and charts the Market symbol at the same time. Every control keeps working while a request runs, and an answer
to a question you have since changed is not shown.

## Keys

| Key | Needed by |
| --- | --- |
| `ALPACA_API_KEY`, `ALPACA_API_SECRET` | The Portfolio and Market |
| `FRED_API_KEY` | Economy; [free from FRED](https://fred.stlouisfed.org/docs/api/api_key.html) |
| `SEC_USER_AGENT` | Filings, optionally: your name and contact email, in place of the one the tab asks for |

Positioning needs no key. The keys come from a `.env` file of `KEY=value` lines, with `#`
comments and quoted values allowed and nothing interpolated. Without `--env`, the viewer takes the first `.env` in the
current directory and its parents, at most eight directories; `dd` runs it from the repository root, so a `.env` in
the folder above the repository is found. Keep it there, outside the repository: price-app's `.gitignore` does not
exclude it. The viewer reads keys from the file alone, never from the process's environment, and refuses a `.env` over
4 MiB.

The file is read again for each request, and a request stops before anything is sent when:

- `--env` names no file: "The file selected by --env was not found."
- no `.env` is found: "Cannot load credentials: No .env within environment search depth"
- the file does not parse: "Invalid .env: ..."
- an Alpaca key is missing or empty: "ALPACA_API_KEY is missing in .env."
- the FRED key is missing or empty: the Economy tab says "One free key needed", with **Get a free key**, which opens
  FRED's page.

Filings needs no `.env`: without a usable `SEC_USER_AGENT` it sends the contact it saved, or asks for one
([Filings](#filings)).

The last line of the Portfolio shows the `.env` the last request read, "no file selected", or "not read" in demo and
offline modes. Why keys never reach the cache, the log or an error is in
[design.md](design.md#network-and-credentials).

## Checking the keys

`--check-account` reads the account without opening a window, and `--check-providers` adds Alpaca's market data for
the `--symbol` symbol's daily bars, SEC's filings for `BE`, FRED's `DGS10` and the CFTC's S&P 500 reports:

```powershell
.\dd.ps1 alpaca --check-providers --live
```

Each prints `Account endpoint: <host> (Paper|Live)` and `.env: <path>`, then a line for each check: the account's
"account, positions and watchlists loaded" with whether its quotes and 30-day equity are complete, and for the others
the number of rows read. The SEC check needs `SEC_USER_AGENT` in `.env`; it does not read the contact the Filings tab
saved. It exits 0 when everything passes, 1 when a check fails or the account's quotes or equity history are
incomplete, and 2 with `--offline`, `--demo`, `--offscreen`, in an agent session or with a bad argument. A check
writes nothing to the cache and prints neither keys nor account values.

## The Portfolio

Under the **PORTFOLIO** heading are the **Paper** and **Live** tabs and **Refresh account**. Below them:

- The account's currency, equity, cash and buying power.
- **30-day equity**: a line of the account's daily equity over the last 30 days, with the latest value; a day without
  a value is skipped, never filled. It reads "Not enough history" with fewer than two days and "Unavailable" when the
  request failed.
- **Open positions**: each with its quantity, market value, unrealised P/L and price. A dash means Alpaca gave no
  value for the position, as when it cannot price it; it is never shown as zero.
- **Watchlists**: Alpaca's saved watchlists, grouped by name, each asset with its price and its change since the
  previous close.
- The account's status, the endpoint (`Paper | paper-api.alpaca.markets` or `Live | api.alpaca.markets`) and the
  `.env` line.

The viewer holds at most 256 positions, 256 watchlist entries in all and 32 watchlists; an account with more fails to
load. Selecting a stock or a crypto pair in either table charts it in Market, and a stock becomes the Filings ticker
too; any other asset reads "Charts are available for US equities and supported crypto pairs."

**Refresh account** reads the account again; a failed refresh keeps the data on screen and says "Refresh failed;
previous data." Selecting the other tab clears the portfolio and reads the other account, and the viewer never tries
the other host by itself: an HTTP 401 or 403 from an account request reads "Check that the keys match Paper or Live",
so select the tab your keys belong to before replacing them. Neither works while offline.

### Prices

A table's **Price** comes from Alpaca's snapshots, batched: the IEX feed for US equities and Alpaca's US crypto feed
for crypto pairs. It is the midpoint of the bid and ask when both are valid (a positive bid, an ask not below it), and
otherwise the latest trade. It is green above the previous daily close, red below it, and plain when equal or when
there is no previous close; a dash means no price, which includes every asset that is neither a US equity nor a
supported crypto pair. A crypto asset whose symbol has no slash gains one before its quote currency when that is USDC,
USDT, USD, BTC or ETH, and is unsupported otherwise. Prices load with the account and change only when it is read
again. When some fail the status says so, and the positions and watchlists stay; an unsupported asset's dash is not a
failure.

## Market

Type a US equity's symbol or a crypto pair such as `BTC/USD` and select **Load**, or press Enter after changing it.
The symbol is read in capitals. US equities come from the IEX feed, unadjusted, not the consolidated SIP; crypto
pairs from Alpaca's US crypto feed.

| Frame | Span | Candle |
| --- | --- | --- |
| **5m** | 14 days | 5 minutes |
| **1h** | 120 days | 1 hour |
| **1D** (default) | 1096 days | 1 day |

At most the 512 most recent candles of the span are loaded, and the chart opens on the last 120. **Log scale** draws
prices on a logarithmic axis, and **SMA 20** draws the mean of the last 20 closes. Over the chart a drag pans, the
wheel scrolls and Ctrl with the wheel zooms about the pointer; the strip below shows every candle loaded, and a drag in
it moves what shows. The line above the chart gives the date, open, high, low, close and volume of the selected candle,
or of the latest. Beside the frames, the symbol is labelled with its feed: `IEX equities | raw` or `Alpaca US crypto`.

## The research tabs

Filings, Economy and Positioning each open on something useful. Selecting a tab shows its saved data at once, labelled
with its date, and refreshes it in the background; a tab loaded in the last ten minutes, or the last minute in Market,
is not asked for again. **Load** always asks again. When a request fails, saved data stays on screen with the reason
in the status line; with nothing to show, the tab gives the reason in the middle, with **Retry**.

### Filings

A company's recent filings with the US Securities and Exchange Commission, newest first: the date, the form, what the
form is in plain words, and when SEC accepted it. The tab follows the US stock last charted in Market; type another
**Ticker**, or a company's CIK number, to change it. Many funds have no ticker in SEC's list.

| Filter | Forms |
| --- | --- |
| **All** | Every form |
| **Reports** | Annual and quarterly: 10-K, 10-Q, 20-F, 40-F |
| **News** | Material events: 8-K, 6-K |
| **Insiders** | Officers', directors' and large holders' trades: 3, 4, 5 |

Double-click a filing to open it on sec.gov in your browser. The table keeps the 256 most recent.

SEC requires a name and contact email from every program that reads its filings, so the tab asks for yours the first
time. It is kept in the viewer's settings on this computer and sent only to SEC, and the tab asks again if SEC refuses
it. While it asks, turn on **Offline** to read filings already saved. `SEC_USER_AGENT` in `.env` is used instead when it
is set.

### Economy

The last ten years of a series from FRED, the St. Louis Fed's database: the latest value and its change, a chart, and
a table with the newest first. The list names the 10-year Treasury yield (shown first), the federal funds rate,
inflation, unemployment, jobs, GDP, stock volatility and the yield curve; inflation is the CPI's change from a year
earlier. For any other series, type its **Series ID** from [FRED](https://fred.stlouisfed.org).

These are today's revised values, not those first published, so do not backtest on them.

### Positioning

How hedge funds are placed in a futures market: their long contracts less their short ones, as a chart and a weekly
table with the change, both sides and the market's open interest. The list has the S&P 500 (shown first), Nasdaq-100,
Russell 2000, VIX, 2-year and 10-year Treasury notes, euro, Japanese yen and Bitcoin.

The figures are the CFTC's Traders in Financial Futures report, futures only, for the traders it calls leveraged
funds. They are counted on a Tuesday and normally published that Friday. A net short is not always a bet on a fall:
hedge funds often sell futures against shares or bonds they own.

## Offline and the cache

Every successful Market or research request is saved to `market-research-v2.cdb`, a libcandledb file in the viewer's
data folder: `%LOCALAPPDATA%\AlphaExperimentsAlpaca` on Windows, and `AlphaExperimentsAlpaca` under `$XDG_DATA_HOME`
or `~/.local/share` on Linux. One entry is kept for each tab, frame or filter, and input, so a later save replaces it.

**Offline**, or `--offline`, reads saved entries alone, with no keys read and no connection made; a query with none
reads "There is no saved copy of this. Turn off Offline to load it." The status line adds "Could not save a copy for
offline use" when the file could not be written. The account is never saved: offline, the Portfolio reads "Offline:
account data is not cached." Deleting the file loses nothing but the saved queries.

Training and the experiment viewer read CSV files, `.alpha` models, SPQB bars and runs, never this cache.

## Demo and agent sessions

`--demo` shows two sample positions, two sample watchlists, an equity line, and generated candles, filings, series and
weekly reports. It reads no keys, opens no connection and no browser, and writes no cache. `--offscreen` runs the demo
without a window, as the `alpaca_offscreen` test does. An agent session (`-mcp`, `-tool:`) always runs the demo, so no
account data reaches an agent; the viewer adds no tools to libdesktop's generic ones ([mcp.md](mcp.md)).

## The app icon

Both viewers use `src/alpaca.ico` and `src/alpaca-icon.bmp`, the armoured Spire head; the Portfolio shows it at 72 by
72 to the left of the heading. The build uses the checked-in files. To draw them again, with Python and Pillow 10.1 or
later:

```powershell
python .\tools\generate_alpaca_icons.py --app-icon --out .\src
```

`--out`, which every run needs, names the folder written to. `--app-icon` writes `alpaca.ico`, at 16 to 256 pixels,
and `alpaca-icon.bmp`, a 128-pixel bitmap with alpha. Without it, the script writes the concept icons `visor`,
`signal` and `orbit`, each as a 256-pixel PNG and an ICO, and a sheet comparing them, `alpaca-icon-concepts.png`.
`--visor-series`, `--face-series`, `--side-series` and `--crest-series` write other sets with their own sheets, and
`--variant <name>` one concept alone; `--help` lists the names.

## Where this lives

| Part | Files |
| --- | --- |
| The window, the workers, the keys and the checks | `src/alpaca_app.c` |
| The requests, the quotes and the cache | `src/alpaca.c`, `src/alpaca.h` |
| The icon | `tools/generate_alpaca_icons.py`, `src/alpaca.ico`, `src/alpaca-icon.bmp` |
| Tests: `alpaca_data`, `alpaca_offscreen`, `alpaca_unknown_argument`, `alpaca_agent` | `tests/alpaca_tests.c`, `CMakeLists.txt` |
