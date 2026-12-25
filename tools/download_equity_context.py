"""Download the fixed multi-year Alpaca SIP universe as canonical five-minute CSVs."""

import argparse
import csv
from concurrent.futures import ThreadPoolExecutor, as_completed
from datetime import datetime, timedelta, timezone
from hashlib import file_digest
from http.client import IncompleteRead
import json
import math
import os
from pathlib import Path
import tempfile
import time
from urllib.error import HTTPError, URLError
from urllib.parse import urlencode
from urllib.request import HTTPRedirectHandler, ProxyHandler, Request, build_opener
from zoneinfo import ZoneInfo


SYMBOLS = ("BE", "AAPL", "MSFT", "NVDA", "AMD", "QQQ")
START = "2021-01-01T05:00:00Z"
END = "2026-12-18T00:00:00Z"  # Includes all regular hours through December 17 in New York.
PREHISTORY_START = "2018-07-25T04:00:00Z"  # BE IPO.
PREHISTORY_END = START
HOST = "https://data.alpaca.markets/v2/stocks/bars"
FIELDS = ("time", "open", "high", "low", "close", "volume", "session")


def data_path(folder, symbol, prehistory=False):
    span = "2018-2020" if prehistory else "2021-2026"
    return folder / f"{symbol.lower()}-usd-candles-5m-{span}-alpaca-sip-split.csv"


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None


def credentials(path):
    names = {"ALPACA_API_KEY": "APCA-API-KEY-ID", "ALPACA_API_SECRET": "APCA-API-SECRET-KEY"}
    headers = {}
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        key, sep, value = line.strip().removeprefix("export ").partition("=")
        key = key.strip()
        if sep and key in names:
            value = value.strip()
            if len(value) >= 2 and value[0] == value[-1] and value[0] in "\"'":
                value = value[1:-1]
            else:
                value = value.split("#", 1)[0].strip()
            if not value or not value.isascii() or not value.isalnum() or names[key] in headers:
                raise ValueError(f"Invalid or duplicate {key} in {path}")
            headers[names[key]] = value
    if len(headers) != len(names):
        raise ValueError(f"Missing Alpaca credentials in {path}")
    return headers


def get_page(opener, query, headers):
    request = Request(HOST + "?" + urlencode(query), headers=headers)
    for pause in (1, 2, 4, 8, None):
        try:
            with opener.open(request, timeout=45) as response:
                return json.load(response)
        except HTTPError as error:
            if pause is None or error.code not in (429, 500, 502, 503, 504):
                raise RuntimeError(f"Alpaca SIP returned HTTP {error.code}") from None
            retry = error.headers.get("Retry-After", "")
            reset = error.headers.get("X-RateLimit-Reset", "")
            if retry.isdecimal():
                pause = max(pause, int(retry))
            elif error.code == 429 and reset.isdecimal():
                pause = max(pause, int(reset) - int(time.time()) + 1)
            error.close()
        except (URLError, TimeoutError, IncompleteRead):
            if pause is None:
                raise RuntimeError("Could not reach the Alpaca SIP endpoint") from None
        time.sleep(min(pause, 90))


def download(folder, symbol, headers, prehistory=False):
    target = data_path(folder, symbol, prehistory)
    if target.exists():
        if not target.is_file():
            raise ValueError(f"{target} exists but is not a CSV file")
        return f"{symbol}: kept existing {target.name}"
    opener = build_opener(ProxyHandler({}), NoRedirect())
    ny = ZoneInfo("America/New_York")
    last, count, first_day, last_day = 0, 0, None, None
    start, end = map(datetime.fromisoformat, (PREHISTORY_START, PREHISTORY_END) if prehistory else (START, END))
    quarters = (datetime(year, month, 1, tzinfo=timezone.utc)
                for year in range(start.year, end.year + 1) for month in (1, 4, 7, 10))
    boundaries = [start, *(q for q in quarters if start + timedelta(days=1) < q < end - timedelta(days=1)), end]
    expected_first = "201807" if prehistory else "202101"
    expected_last = "20201231" if prehistory else "20261217"
    with tempfile.NamedTemporaryFile(dir=folder, prefix=target.stem + ".", suffix=".part",
                                     delete=False, mode="w", encoding="utf-8", newline="") as stream:
        pending = Path(stream.name)
        try:
            writer = csv.writer(stream, lineterminator="\n")
            writer.writerow(FIELDS)
            for begin, finish in zip(boundaries, boundaries[1:]):
                query = {"symbols": symbol, "timeframe": "5Min", "start": begin.isoformat(),
                         "end": (finish - timedelta(seconds=1)).isoformat(),
                         "feed": "sip", "adjustment": "split", "limit": 10000, "sort": "asc"}
                seen = set()
                previous_count = count
                while True:
                    reply = get_page(opener, query, headers)
                    for bar in (reply.get("bars") or {}).get(symbol, []):
                        stamp = datetime.fromisoformat(bar["t"])
                        ms = int(stamp.timestamp() * 1000)
                        op, high, low, close, volume = (bar[key] for key in ("o", "h", "l", "c", "v"))
                        if (not last < ms or not begin <= stamp < finish or ms % 300000
                                or not all(math.isfinite(x) for x in (op, high, low, close, volume))
                                or not 0 < low <= min(op, close) <= max(op, close) <= high or volume < 0):
                            raise ValueError(f"Invalid or out-of-order {symbol} bar in {stamp.date()}")
                        last = ms
                        last_day = stamp.astimezone(ny).strftime("%Y%m%d")
                        first_day = first_day or last_day
                        writer.writerow((ms, op, high, low, close, volume, last_day))
                        count += 1
                    token = reply.get("next_page_token")
                    if not token:
                        break
                    if token in seen:
                        raise RuntimeError(f"Repeated pagination token for {symbol}")
                    seen.add(token)
                    query["page_token"] = token
                if count == previous_count:
                    raise RuntimeError(f"Empty quarter for {symbol} starting {begin.date()}")
                stream.flush()
            if not count or not first_day.startswith(expected_first) or last_day != expected_last:
                raise RuntimeError(f"Incomplete {symbol} history: {first_day}..{last_day}, {count} bars")
            stream.flush()
            os.fsync(stream.fileno())
            stream.close()
            with pending.open("rb") as downloaded:
                fingerprint = file_digest(downloaded, "sha256").hexdigest()
            os.link(pending, target)  # Publish only after all pages; do not overwrite existing CSVs.
        finally:
            stream.close()
            pending.unlink()
    return f"{symbol}: {count:,} bars, {first_day}..{last_day}, sha256 {fingerprint}"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--env", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--prehistory", action="store_true", help="Download separate BE and QQQ 2018-2020 CSVs")
    args = parser.parse_args()
    headers = credentials(args.env)
    args.out.mkdir(parents=True, exist_ok=True)
    with ThreadPoolExecutor(max_workers=3) as pool:
        symbols = ("BE", "QQQ") if args.prehistory else SYMBOLS
        jobs = {pool.submit(download, args.out, symbol, headers, args.prehistory): symbol for symbol in symbols}
        errors = []
        for job in as_completed(jobs):
            try:
                print(job.result(), flush=True)
            except (RuntimeError, ValueError, OSError) as error:
                errors.append(jobs[job])
                print(f"{jobs[job]}: {error}", flush=True)
        if errors:
            raise SystemExit("Missing complete CSVs: " + ", ".join(sorted(errors)))


if __name__ == "__main__":
    main()
