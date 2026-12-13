# price-app viewer MCP server

`app -mcp --bars <file> [--run <dir>]` serves the price-app viewer over the
Model Context Protocol (MCP) on stdin and stdout, so an agent can read what the
chart shows - the instrument, the bars in view and the readout of the bar under
the pointer - read the loaded bars with the run's positions and equity exactly,
move the view to a range of bars, and capture the chart. Everything it offers
reads: the viewer never trains, and writes no bars or runs. The shared
protocol, switches, generic window tools, `-tool:` mode and Python client
belong to
[libdesktop's docs/mcp.md](https://github.com/ZacWalk/libdesktop/blob/main/docs/mcp.md).

## Configuration

Register `exe\app.exe` (or `./build/linux-release/app` on Linux) as a stdio MCP
server, with the bars to show and, optionally, a run directory. Reading needs
**no** extra `-mcp-allow` tiers; add `capture` for screenshots and `write` to
pan, zoom and press keys through `ui_input`.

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

Relative `--bars` and `--run` paths are read from the server's working
directory, so absolute paths are safer in a client's configuration.

## Permission tiers

| Tier | Allows in price-app |
|------|---------------------|
| (none) | `status`, `help`, `ui_state`, `ui_controls`, `command_list`, `command_run` (About), `chart_series`, `chart_bars`, `chart_view`, `diagnostics`, `log_read` |
| `write` | `ui_act`, `ui_input`: dragging to pan, the wheel to zoom, and Home, End, Left and Right |
| `capture` | `screenshot` |
| Refused | `file_exit` (left to a user watching `-mcp-ui:visible`; close stdin to end the session) |

## Application tools

| Tool | Tier | Window needed | Purpose |
|------|------|---------------|---------|
| `chart_series` | `read` | No | What is loaded: the bar file, symbol, interval, bar count, format (`SPQB-v1` or `SPQB-v2`), first and last times, generic data's currency, calendar, price basis and volume availability, and the run with how many bars it lined up with - or why there is none |
| `chart_bars` | `read` | No | `count` bars (default 20, at most 1000) from index `start` (default the first shown): time, OHLC, volume where the data has it and, with a run, `position` (-1, 0, 1), `in_run` and cumulative net log `equity` |
| `chart_view` | `read` | Yes | Shows `count` bars from index `start`, or every bar with `all=true`, held to the series and to the fewest bars the width shows, and answers what the window then shows |

`ui_state` reports `loaded`, `bars_path`, `status`, `symbol`, `bars`, `shown`
(`start`, `count`, `from`, `to`), `readout` - the line under the title: the
bar's time and close, generic data's conventions, and the run's position and
equity there - and `run` or `run_problem`. `ui_controls` lists the chart as an
area, `window/area/price_chart`, to point into, drag across and turn the wheel
over.

## Example workflows

**Read a run's positions around a date and picture them:**

- Call `chart_series` to see the series' span and whether the run lined up.
- Call `chart_view` (`start=12000, count=2000`) to show that range, `ui_state`
  for its readout, and `screenshot` for the chart.
- Call `chart_bars` (`start=12950, count=100`) for the exact closes, positions
  and equity behind it.

**One-shot queries without a session:**

```powershell
& .\exe\app.exe --bars data\bars\ETHUSDT-15m.bin -tool:chart_series 2>&1 | Out-Host
& .\exe\app.exe --bars data\bars\ETHUSDT-15m.bin --run runs\<id> -tool:chart_bars start=1000 count=5 2>&1 | Out-Host
```

## Testing

```powershell
.\dd.ps1 test -L price     # includes viewer_agent and viewer_mcp
```

`viewer_agent` runs libdesktop's smoke test, and `viewer_mcp`
([tests/test_mcp_session.py](../tests/test_mcp_session.py)) writes a synthetic
SPQB v1 series and run to a temporary folder, then checks `chart_series`,
`chart_bars` and `chart_view`, Home, End and the wheel through `ui_input`, a
screenshot, and a standalone `-tool:chart_series` call.
