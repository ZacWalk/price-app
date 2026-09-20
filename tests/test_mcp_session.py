#!/usr/bin/env python3
"""End-to-end headless MCP session test for the price-app viewer: a synthetic SPQB v1 series and run, then
chart_series, chart_bars and chart_view, the price chart's keys through libdesktop's keys tool, a screenshot, a
standalone -tool:chart_series call, and wait_until_idle waiting out Run simulation over a fitted model."""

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
CSV_FIRST_MS = 1704067200000
FIT_ROWS = 3600
REPLAY_ROWS = 20000
# Wide enough that the replay outlasts the calls that ask about it, so a viewer that stops reporting it busy fails.
FIT_HIDDEN = "256,256"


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
    with open(path, "rb") as f:
        content = f.read()
    hashed = b"ETHUSDT" + struct.pack("<q", INTERVAL_MS) + content[35:]
    value = 0xcbf29ce484222325
    for byte in hashed:
        value = ((value ^ byte) * 0x100000001b3) & 0xffffffffffffffff
    return f"{value:016x}"


def position_at(row):
    return (row // 100) % 3 - 1


def write_run(directory, data_hash):
    os.makedirs(directory)
    with open(os.path.join(directory, "manifest.txt"), "w", encoding="utf-8") as f:
        f.write(f"data_hash={data_hash}\n")
    with open(os.path.join(directory, "equity.csv"), "w", encoding="utf-8", newline="\n") as f:
        f.write("time,price,position,gross,cost,equity\n")
        for row in range(RUN_ROWS):
            f.write(f"{FIRST_MS + (RUN_FROM + row) * INTERVAL_MS},1000.0,{position_at(row)},0.0001,0.0,"
                    f"{row * 0.00001}\n")


def write_csv(path, rows):
    """Minute bars as tests/viewer.ps1 writes them: a price that cycles, so a fitted model trades."""
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("time,open,high,low,close\n")
        for i in range(rows):
            price = 100 + i % 43
            f.write(f"{CSV_FIRST_MS + i * 60000},{price},{price + 2},{price - 1},{price + 1}\n")


def main():
    if len(sys.argv) < 4:
        print("usage: test_mcp_session.py <libdesktop_tools_dir> <app_exe> <cli_exe>", file=sys.stderr)
        return 2

    tools_dir, exe, cli = sys.argv[1], sys.argv[2], sys.argv[3]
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
        data_hash = write_bars(bars)
        write_run(run, data_hash)

        try:
            with Session(exe, args=["--bars", bars, "--run", run], allow="write,capture", timeout=60) as session:
                info = session.server.get("serverInfo", {})
                check(info.get("name") == "price-app", f"serverInfo names price-app ({info.get('name')})")
                check("chart_bars" in session.server.get("instructions", ""), "instructions describe the chart tools")

                tools = set(session.tools())
                expected = {"chart_series", "chart_bars", "chart_view"}
                check(expected.issubset(tools), f"chart tools offered ({sorted(expected & tools)})")

                for width, wide in ((480, False), (1400, True)):
                    session.call("resize_window", {"width": width, "height": 900}, check=True)
                    nodes = session.call("snapshot", {"view": "chart"}, check=True)["structuredContent"]["nodes"]
                    names = {node["name"] for node in nodes}
                    check(("Alpha Experiments" in names) == wide and "VIEW / RL MODEL BEHAVIOUR" in names,
                          f"the badge remains when the title gives way at {width}")
                    check({"Run simulation", "Show all bars", "Open saved run"} <= names,
                          f"simulation and chart actions remain available at {width}")

                series = session.call("chart_series", {}, check=True)["structuredContent"]
                check(series.get("symbol") == "ETHUSDT" and series.get("bars") == BARS and
                      series.get("interval_ms") == INTERVAL_MS and series.get("format") == "SPQB-v1",
                      f"chart_series describes the bars ({series.get('symbol')}, {series.get('bars')}, "
                      f"{series.get('format')})")
                check(series.get("run_bars") == RUN_ROWS, f"every run row lines up ({series.get('run_bars')})")
                check(series.get("data_hash") == data_hash, "bar identity matches the independently hashed fixture")
                check("net log return" in session.call("chart_view", {"start": RUN_FROM, "count": 100},
                      check=True)["structuredContent"].get("readout", ""), "equity is explicitly labelled as log return")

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

                # The price chart has the keyboard: Escape shows every bar again, once it is zoomed.
                session.call("keys", {"keys": ["escape"]}, check=True)
                state = session.call("chart_view", {}, check=True)["structuredContent"]
                check(state.get("shown", {}).get("count") == BARS, f"Escape shows every bar ({state.get('shown')})")

                session.call("keys", {"keys": ["add"]}, check=True)
                state = session.call("chart_view", {}, check=True)["structuredContent"]
                zoomed = state.get("shown", {}).get("count", BARS)
                check(zoomed < BARS, f"add zooms in ({zoomed} of {BARS} bars)")

                session.call("keys", {"keys": ["end"]}, check=True)
                state = session.call("chart_view", {}, check=True)["structuredContent"]
                end = state.get("shown", {})
                check(end.get("start", 0) + end.get("count", 0) == BARS, f"End shows the last bars ({end})")
                check("position" in state.get("readout", ""), f"the readout names a position ({state.get('readout')})")

                session.call("press", {"view": "chart", "name": "Show all bars"}, check=True)
                state = session.call("chart_view", {}, check=True)["structuredContent"]
                check(state.get("shown", {}).get("count") == BARS, "the toolbar restores the full chart range")

                shot = session.screenshot(os.path.join(root, "shot.png"))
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

            # Run simulation replays on a worker: wait_until_idle must wait for it, not only for the window.
            learn = os.path.join(root, "learn.csv")
            replay = os.path.join(root, "replay.csv")
            model = os.path.join(root, "test.alpha")
            write_csv(learn, FIT_ROWS)
            write_csv(replay, REPLAY_ROWS)
            fit = subprocess.run([cli, "fit", "--in", learn, "--out", model, "--symbol", "TEST", "--interval", "1m",
                                  "--calendar", "utc", "--currency", "USD", "--seed", "7", "--hidden", FIT_HIDDEN],
                                 capture_output=True, text=True, timeout=60)
            check(fit.returncode == 0, f"a model is fitted to replay (exit {fit.returncode}) {fit.stderr.strip()}")
            with Session(exe, args=["--model", model, "--data", replay], allow="write", timeout=60) as session:
                session.call("press", {"view": "chart", "name": "Run simulation"}, check=True)
                idle = session.call("wait_until_idle", {"timeout_s": 50}, check=True)["structuredContent"]
                series = session.call("chart_series", {}, check=True)["structuredContent"]
                check(idle.get("idle") is True and series.get("simulation") is True,
                      f"wait_until_idle waits out Run simulation ({idle}, simulation {series.get('simulation')})")
                code = session.close()
                check(code == 0, f"the simulation session closes cleanly (exit code {code})")
        except (McpError, ToolError, ValueError, OSError, subprocess.SubprocessError) as e:
            check(False, f"price-app MCP session ran: {e}")

    print(f"{len(failures)} failed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
