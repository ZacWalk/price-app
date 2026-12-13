#!/usr/bin/env python3
"""End-to-end headless MCP session test for the price-app viewer: a synthetic SPQB v1 series and run, then
chart_series, chart_bars and chart_view, the keys and the wheel through ui_input, a screenshot, and a standalone
-tool:chart_series call."""

import json
import math
import os
import struct
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True

BARS = 4000
INTERVAL_MS = 900000
FIRST_MS = 1577836800000
RUN_FROM = 1000
RUN_ROWS = 2000


def close_at(i):
    return 1000.0 + i * 0.01 + 20 * math.sin(i * 0.017)


def write_bars(path):
    """SPQB v1, as tests/fixture.ps1 writes it: a header, then 72-byte bars."""
    with open(path, "wb") as f:
        f.write(struct.pack("<4sIqqI", b"SPQB", 1, INTERVAL_MS, BARS, 7) + b"ETHUSDT")
        last = 1000.0
        for i in range(BARS):
            close = close_at(i)
            f.write(struct.pack("<q7dii", FIRST_MS + i * INTERVAL_MS, last, max(last, close) + 0.5,
                                min(last, close) - 0.5, close, 100.0, close * 100.0, 40.0, 20, 0))
            last = close


def position_at(row):
    return (row // 100) % 3 - 1


def write_run(directory):
    os.makedirs(directory)
    with open(os.path.join(directory, "equity.csv"), "w", encoding="utf-8", newline="\n") as f:
        f.write("time,price,position,gross,cost,equity\n")
        for row in range(RUN_ROWS):
            f.write(f"{FIRST_MS + (RUN_FROM + row) * INTERVAL_MS},1000.0,{position_at(row)},0.0001,0.0,"
                    f"{row * 0.00001}\n")


def main():
    if len(sys.argv) < 3:
        print("usage: test_mcp_session.py <libdesktop_tools_dir> <app_exe>", file=sys.stderr)
        return 2

    tools_dir, exe = sys.argv[1], sys.argv[2]
    sys.path.insert(0, tools_dir)
    from mcp_client import McpError, Session, ToolError  # noqa: E402

    failures = []

    def check(ok, what):
        print(("PASS  " if ok else "FAIL  ") + what, flush=True)
        if not ok:
            failures.append(what)

    with tempfile.TemporaryDirectory() as root:
        bars = os.path.join(root, "bars.bin")
        run = os.path.join(root, "run")
        write_bars(bars)
        write_run(run)

        try:
            with Session(exe, args=["--bars", bars, "--run", run], allow="write,capture", timeout=60) as session:
                info = session.server.get("serverInfo", {})
                check(info.get("name") == "price-app", f"serverInfo names price-app ({info.get('name')})")
                check("chart_bars" in session.server.get("instructions", ""), "instructions describe the chart tools")

                tools = set(session.tools())
                expected = {"chart_series", "chart_bars", "chart_view"}
                check(expected.issubset(tools), f"chart tools offered ({sorted(expected & tools)})")

                series = session.call("chart_series", {}, check=True)["structuredContent"]
                check(series.get("symbol") == "ETHUSDT" and series.get("bars") == BARS and
                      series.get("interval_ms") == INTERVAL_MS and series.get("format") == "SPQB-v1",
                      f"chart_series describes the bars ({series.get('symbol')}, {series.get('bars')}, "
                      f"{series.get('format')})")
                check(series.get("run_bars") == RUN_ROWS, f"every run row lines up ({series.get('run_bars')})")

                start = RUN_FROM + 250
                read = session.call("chart_bars", {"start": start, "count": 3}, check=True)["structuredContent"]
                rows = read.get("bars", [])
                check(len(rows) == 3 and rows[0].get("index") == start and
                      rows[0].get("time_ms") == FIRST_MS + start * INTERVAL_MS,
                      f"chart_bars reads from its start ({[r.get('index') for r in rows]})")
                check(all(abs(r.get("close", 0) - close_at(r.get("index", 0))) < 1e-9 for r in rows),
                      "chart_bars reads each bar's close exactly")
                check(all(r.get("in_run") and r.get("position") == position_at(r["index"] - RUN_FROM) for r in rows),
                      f"chart_bars reads the run's positions ({[r.get('position') for r in rows]})")
                before = session.call("chart_bars", {"start": 10, "count": 1}, check=True)["structuredContent"]
                check(before.get("bars") and not before["bars"][0].get("in_run"), "a bar before the run has none")

                shown = session.call("chart_view", {"start": 1500, "count": 800}, check=True)["structuredContent"]
                check(shown.get("shown", {}).get("start") == 1500 and shown.get("shown", {}).get("count") == 800,
                      f"chart_view shows the range asked for ({shown.get('shown')})")

                session.call("ui_input", {"steps": "point at 0.5 0.4\nkey home"}, check=True)
                state = session.call("ui_state", {}, check=True)["structuredContent"]
                check(state.get("shown", {}).get("count") == BARS, f"Home shows every bar ({state.get('shown')})")

                session.call("ui_input", {"steps": "point at 0.5 0.4\nwheel up 2"}, check=True)
                state = session.call("ui_state", {}, check=True)["structuredContent"]
                zoomed = state.get("shown", {}).get("count", BARS)
                check(zoomed < BARS, f"the wheel zooms in ({zoomed} of {BARS} bars)")

                session.call("ui_input", {"steps": "key end"}, check=True)
                state = session.call("ui_state", {}, check=True)["structuredContent"]
                end = state.get("shown", {})
                check(end.get("start", 0) + end.get("count", 0) == BARS, f"End shows the last bars ({end})")
                check("position" in state.get("readout", ""), f"the readout names a position ({state.get('readout')})")

                shot = session.call("screenshot", {}, check=True)["structuredContent"]
                check(shot.get("width", 0) > 0 and shot.get("height", 0) > 0,
                      f"screenshot of the chart ({shot.get('width')}x{shot.get('height')})")

                code = session.close()
                check(code == 0, f"session closes cleanly (exit code {code})")

            # One call from the command line, with no window.
            call = subprocess.run([exe, "--bars", bars, "-tool:chart_series"], capture_output=True, text=True,
                                  timeout=60)
            parsed = json.loads(call.stdout) if call.returncode == 0 and call.stdout.strip() else {}
            check(call.returncode == 0 and parsed.get("bars") == BARS,
                  f"-tool:chart_series runs standalone (exit {call.returncode}, {parsed.get('bars')} bars)")
        except (McpError, ToolError, ValueError, OSError, subprocess.SubprocessError) as e:
            check(False, f"price-app MCP session ran: {e}")

    print(f"{len(failures)} failed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
