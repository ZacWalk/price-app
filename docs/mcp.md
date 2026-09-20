# Alpha Experiments MCP

The Alpaca viewer (`alpaca -mcp` or `alpaca -tool:<tool>`) offers libdesktop's generic tools alone, over its demo
data, even in a visible session: an agent session never reads keys, account data or the cache
([alpaca.md](alpaca.md#demo-and-agent-sessions)). It reports a request in flight as `request`, so waiting for idle
waits for it.

## RL viewer

`app -mcp --model <file.alpha> --data <file.csv> --simulate` serves a simulation of the model over the CSV, made in
memory as the viewer starts; `--all` includes dates that may overlap training. No run directory is created.

`app -mcp --bars <file> [--run <dir>]` serves the price-app viewer over the Model Context Protocol (MCP) on standard
input and output, so an agent can read what the chart shows - the instrument, the bars in view and the readout of the
selected bar - read the loaded bars with the run's positions and equity exactly, move the view to a range of bars, and
capture the chart. The viewer never trains, and writes no bars or runs. A session or `-tool:` call that is not
`-mcp-ui:visible` keeps its log and settings in memory. The shared protocol, switches, generic window tools, `-tool:`
mode and Python client belong to [libdesktop's docs/mcp.md](../../libdesktop/docs/mcp.md).

## Configuration

Register `exe\app.exe` (or `./build/linux-release/app` on Linux) as a stdio MCP server, with the bars to show and,
optionally, a run directory. Reading needs no `-mcp-allow` tier; add `capture` for screenshots and `write` to press
the viewer's buttons and the price chart's keys.

**VS Code (`.vscode/mcp.json`):**

```json
{
  "servers": {
    "price-app": {
      "type": "stdio",
      "command": "C:\\path\\to\\price-app\\exe\\app.exe",
      "args": ["-mcp", "-mcp-allow:capture", "--bars", "C:\\path\\to\\bars.bin", "--run", "C:\\path\\to\\runs\\<id>"]
    }
  }
}
```

**GitHub Copilot CLI (`%USERPROFILE%\.copilot\mcp-config.json`), Claude Desktop or Cursor:**

```json
{
  "mcpServers": {
    "price-app": {
      "type": "stdio",
      "command": "C:\\path\\to\\price-app\\exe\\app.exe",
      "args": ["-mcp", "-mcp-allow:capture", "--bars", "C:\\path\\to\\bars.bin"]
    }
  }
}
```

Relative paths in the arguments are read from the server's working directory, so absolute paths are safer in a
client's configuration.

## Permission tiers

| Tier | Allows in price-app |
|------|---------------------|
| (none) | `status`, `diagnostics`, `help`, `list_windows`, `snapshot`, `wait_until_idle`, `log_read`, `job_wait`, `job_cancel`, `chart_series`, `chart_bars`, `chart_view` |
| `write` | `act`, `press`, `set_text`, `run_command`, `keys`, `type_text`, `resize_window`, `window_command` and saving a screenshot to a file. In price-app they reach **Show all bars**, **Help** and About; **Run simulation** and **All dates** when a model and CSV were loaded at startup with the same calendar and interval; and the price chart's keys: Escape, Home, End, Left, Right, add and subtract |
| `capture` | `screenshot` |
| Refused | `file_exit` (left to a user watching `-mcp-ui:visible`; the end of standard input ends the session) |

**Load model**, **Load data**, **Open bars** and **Open saved run** are disabled in an agent session: what it shows is
what the command line loaded.

## Application tools

| Tool | Tier | Window needed | Purpose |
|------|------|---------------|---------|
| `chart_series` | `read` | No | What is loaded: the data file and its hash, the symbol, bar interval and count, format (`CSV`, `SPQB-v1` or `SPQB-v2`), the first and last bar times, generic data's calendar, source and volume (and currency and price basis outside a CSV), the model's provenance and fill when one is loaded, whether a simulation is shown, and the run - a saved run's folder, or the model for a simulation - with how many bars it lined up, or why there is none |
| `chart_bars` | `read` | No | `count` bars (default 20, at most 1000) from index `start` (default the first shown, or 0 without a window): time, OHLC, volume where the data has it and, with a run, `position` (-1, 0, 1), `in_run` and cumulative net log `equity` |
| `chart_view` | `read` | Yes | Shows `count` bars from index `start`, or every bar with `all=true`, held to the series and to the fewest bars the window's width shows, and answers what the window then shows; with no arguments it changes nothing and answers |

`chart_view`, and the view every acting tool answers with, report `loaded`, `bars_path`, `status`, `symbol`, `bars`,
`shown` (`start`, `count`, `from`, `to`), `readout` - the line above the price chart: the time and close of the bar
selected or under the pointer, or else of the last shown, an SPQB v2 file's currency, calendar and price basis, and
the run's position and equity there - and `run` or `run_problem`. A saved run's overlay requires a `manifest.txt` with
the loaded bars' data hash and an `equity.csv` whose every row is valid and lines up with a loaded bar; a partial,
malformed or unrelated run is never displayed. The readout labels cumulative equity as net log return, not simple
return.

The price chart takes the keyboard: Escape shows every bar, Home and End select the first and the last bar and bring
it into view, Left and Right move the selection, and add and subtract zoom. With the mouse a drag pans, Ctrl with the
wheel zooms about the pointer, and the wheel alone scrolls.

## Example workflows

**Read a run's positions around a date and picture them:**

- Call `chart_series` to see the series' span and whether the run lined up.
- Call `chart_view` (`start=12000, count=2000`) to show that range and read its readout, and `screenshot` for the
  chart.
- Call `chart_bars` (`start=12950, count=100`) for the exact closes, positions and equity behind it.

**One-shot queries without a session:**

```powershell
& .\exe\app.exe --bars data\bars\ETHUSDT-15m.bin -tool:chart_series 2>&1 | Out-Host
& .\exe\app.exe --bars data\bars\ETHUSDT-15m.bin --run runs\<id> -tool:chart_bars start=1000 count=5 2>&1 | Out-Host
```

## Testing

```powershell
.\dd.ps1 test -L price     # includes viewer_agent, viewer_mcp and alpaca_agent
```

`viewer_agent` and `alpaca_agent` run libdesktop's smoke test against each viewer. `viewer_mcp`
([tests/test_mcp_session.py](../tests/test_mcp_session.py)) writes a synthetic SPQB v1 series and run to a temporary
folder, then checks `chart_series`, `chart_bars` and `chart_view`, Escape, add and End through `keys`, **Show all
bars** through `press`, a screenshot, and a standalone `-tool:chart_series` call; then fits a model with the CLI and
checks that `wait_until_idle` waits out **Run simulation**, which the viewer reports as busy while it runs.
All three are registered only where CMake finds Python 3.9 or later.
