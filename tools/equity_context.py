"""Compare attention with MLPs on historical multi-scale BE and tech candles."""

import argparse
import csv
from datetime import date, datetime
from hashlib import file_digest
from pathlib import Path
from zoneinfo import ZoneInfo

import numpy as np
import torch
from torch import nn

from be_price_action import FEE_BPS, replay
from download_equity_context import FIELDS, SYMBOLS, data_path


OPEN, CLOSE, STEP = 570, 960, 5
BOUNDARIES = np.arange(660, 931, 45)
SLOTS = len(BOUNDARIES) - 1
RECENT = 7
DAYS, WEEKS, MONTHS = 20, 12, 12
EARLY_CLOSE = {
    20181123, 20181224, 20190703, 20191129, 20191224, 20201127, 20201224,
    20211126, 20221125, 20230703, 20231124, 20240703, 20241129,
    20241224, 20250703, 20251128, 20251224, 20261127,
}
THRESHOLDS = (5, 10, 20, 35, 50, np.inf)
SEEDS = (7, 8)


def load_days(path):
    days = {}
    ny = ZoneInfo("America/New_York")
    last = 0
    with path.open(newline="", encoding="utf-8") as stream:
        rows = csv.reader(stream)
        if tuple(next(rows)) != FIELDS:
            raise ValueError(f"Expected canonical Alpaca CSV in {path.name}")
        for time, op, high, low, close, volume, day in rows:
            time, day = int(time), int(day)
            stamp = datetime.fromtimestamp(time / 1000, ny)
            if time <= last or time % (60000 * STEP) or int(stamp.strftime("%Y%m%d")) != day:
                raise ValueError(f"Invalid or out-of-order timestamp in {path.name}: {time}")
            last = time
            minute = stamp.hour * 60 + stamp.minute
            if stamp.weekday() < 5 and OPEN <= minute < (780 if day in EARLY_CLOSE else CLOSE):
                days.setdefault(stamp.date(), []).append((minute, float(op), float(high), float(low),
                                                           float(close), float(volume)))
    if not days:
        raise ValueError(f"No regular-hours bars in {path.name}")
    return days


def candle(bars, previous, expected, normal):
    if not len(bars):
        raise ValueError("No observed candle in a required history patch")
    op = bars[0, 1]
    close = bars[-1, 4]
    ret = np.diff(np.log(bars[:, 4]))
    volume = bars[:, 5].sum()
    token = np.array([np.log(close / op), np.log(bars[:, 2].max() / op),
                      np.log(bars[:, 3].min() / op), np.log(op / previous),
                      np.sqrt(np.square(ret).sum()),
                      np.log1p(volume) - np.log1p(normal * expected) if normal > 0 else 0,
                      len(bars) / expected])
    if not np.isfinite(token).all():
        raise ValueError("Non-finite history token")
    return token


def period(group):
    bars = np.concatenate([item[0] for item in group])
    expected = sum(item[1] for item in group)
    return candle(bars, group[0][2], expected, group[0][3])


def calendar(day):
    quarter = (day.month - 1) // 3
    first = date(day.year, 1 + 3 * quarter, 1)
    next_quarter = date(day.year, 4 + 3 * quarter, 1) if quarter < 3 else date(day.year + 1, 1, 1)
    jan = date(day.year, 1, 1)
    phase = np.column_stack((np.full(SLOTS, day.weekday() / 5), (BOUNDARIES[:-1] - OPEN) / (CLOSE - OPEN),
                             np.full(SLOTS, (day - first).days / (next_quarter - first).days),
                             np.full(SLOTS, (day - jan).days / (date(day.year + 1, 1, 1) - jan).days)))
    return np.column_stack((np.sin(2 * np.pi * phase), np.cos(2 * np.pi * phase)))


def intraday(bars, previous, normal):
    tokens, breakout_close = [], []
    minute = bars[:, 0]
    boundary_idx = np.searchsorted(minute, BOUNDARIES)
    delayed_idx = np.searchsorted(minute, BOUNDARIES + STEP)
    # Use a common full-day grid; an absent intended fill makes that day unscoreable.
    if (delayed_idx[-1] >= len(bars)
            or np.any(minute[boundary_idx] != BOUNDARIES)
            or np.any(minute[delayed_idx] != BOUNDARIES + STEP)
            or np.any(boundary_idx[:-1] == 0)):
        return None
    for boundary, stop in zip(BOUNDARIES[:-1], boundary_idx[:-1]):
        edges = np.arange(boundary - 90, boundary + 1, 15)
        ids = np.searchsorted(minute, edges)
        if np.any(np.diff(ids) == 0):
            return None
        patches = [candle(bars[:stop], previous, (boundary - OPEN) // STEP, normal)]
        for lo, hi in zip(ids[:-1], ids[1:]):
            patches.append(candle(bars[lo:hi], bars[lo - 1, 4] if lo else previous, 3, normal))
        tokens.append(patches)
        breakout_close.append(bars[stop - 1, 4])
    return (np.asarray(tokens), np.diff(np.log(bars[boundary_idx, 1])),
            np.diff(np.log(bars[delayed_idx, 1])), np.asarray(breakout_close))


def histories(days):
    daily, weekly, monthly, volume = [], [], [], []
    week_group, month_group = [], []
    output = {}
    previous, prior_high, old_week, old_month = None, None, None, None
    rejected = 0
    for day, rows in days.items():
        bars = np.asarray(rows)
        if (not np.isfinite(bars).all() or np.any(bars[:, 3] <= 0) or np.any(bars[:, 5] < 0)
                or np.any(bars[:, 3] > np.minimum(bars[:, 1], bars[:, 4]))
                or np.any(bars[:, 2] < np.maximum(bars[:, 1], bars[:, 4]))):
            raise ValueError(f"Invalid OHLCV on {day}")
        week, month = day.isocalendar()[:2], (day.year, day.month)
        if week != old_week and week_group:
            weekly.append(period(week_group))
            week_group.clear()
        if month != old_month and month_group:
            monthly.append(period(month_group))
            month_group.clear()
        old_week, old_month = week, month
        early = int(day.strftime("%Y%m%d")) in EARLY_CLOSE
        expected = ((780 if early else CLOSE) - OPEN) // STEP
        normal = np.mean(volume[-DAYS:]) if volume else 0
        if previous is None:
            previous = bars[0, 1]
        if not early and len(daily) >= DAYS and len(weekly) >= WEEKS and len(monthly) >= MONTHS:
            now = intraday(bars, previous, normal)
            if now is None:
                rejected += 1
            else:
                patches, labels, lagged, last_close = now
                history = np.array(daily[-DAYS:] + weekly[-WEEKS:] + monthly[-MONTHS:])
                repeated = np.broadcast_to(history, (SLOTS, *history.shape))
                output[day] = (np.concatenate([patches, repeated], axis=1), labels, lagged, last_close > prior_high)
        daily.append(candle(bars, previous, expected, normal))
        volume.append(bars[:, 5].sum() / expected)
        summary = (bars, expected, previous, normal)
        week_group.append(summary)
        month_group.append(summary)
        previous, prior_high = bars[-1, 4], bars[:, 2].max()
    return output, rejected


class Attention(nn.Module):
    def __init__(self, length, channels, calendar_width):
        super().__init__()
        self.project = nn.Linear(channels, 32)
        self.token_position = nn.Parameter(torch.zeros(length, 32))
        self.query = nn.Linear(RECENT * 32 + calendar_width, 32)
        self.attend = nn.MultiheadAttention(32, 4, batch_first=True)
        self.norm = nn.LayerNorm(32)
        self.head = nn.Sequential(nn.Linear(32 + calendar_width, 32), nn.GELU(), nn.Linear(32, 1))

    def forward(self, context, time):
        tokens = self.project(context) + self.token_position
        query = self.query(torch.cat((tokens[:, :RECENT].flatten(1), time), dim=1))
        pattern, _ = self.attend(query[:, None], tokens, tokens, need_weights=False)
        return self.head(torch.cat((self.norm(query + pattern[:, 0]), time), dim=1)).squeeze(1)


class MLP(nn.Module):
    def __init__(self, length, channels, calendar_width):
        super().__init__()
        self.head = nn.Sequential(nn.Linear(length * channels + calendar_width, 24), nn.GELU(),
                                  nn.Linear(24, 1))

    def forward(self, context, time):
        return self.head(torch.cat((context.flatten(1), time), dim=1)).squeeze(1)


def train(kind, x, y, clock, eval_x, eval_clock, seed):
    torch.manual_seed(seed)
    mean, scale = x.mean(axis=0), x.std(axis=0)
    scale[scale < 1e-6] = 1
    tr, ev = (torch.from_numpy(np.clip((a - mean) / scale, -8, 8)) for a in (x, eval_x))
    clock, eval_clock = (torch.from_numpy(a) for a in (clock, eval_clock))
    target = torch.from_numpy(y * 100)
    model = kind(x.shape[1], x.shape[2], clock.shape[1])
    opt = torch.optim.AdamW(model.parameters(), lr=0.001, weight_decay=0.01)
    for _ in range(8):
        for ids in torch.randperm(len(tr)).split(256):
            opt.zero_grad()
            loss = nn.functional.huber_loss(model(tr[ids], clock[ids]), target[ids], delta=1)
            loss.backward()
            opt.step()
    model.eval()
    with torch.no_grad():
        return torch.cat([model(ev[i:i + 256], eval_clock[i:i + 256])
                          for i in range(0, len(ev), 256)]).numpy() / 100


def targets(score, threshold):
    signal = score.reshape(-1, SLOTS)
    pos = np.zeros(signal.shape, dtype=np.int8)
    previous = np.zeros(len(signal), dtype=np.int8)
    enter = threshold / 10000
    for i, here in enumerate(signal.T):
        pos[:, i] = np.where(here > enter, 1, np.where(here < -enter, -1,
                             np.where(previous * here > enter / 2, previous, 0)))
        previous = pos[:, i]
    return pos.ravel()


def result(position, realized, fee=5):
    return replay(position, realized, fee, slots=SLOTS)


def controls(position, realized):
    daily = realized.reshape(-1, SLOTS)
    rng = np.random.default_rng(7)
    rotated = [result(position, np.roll(daily, len(daily) * i // 9, axis=0))[0] for i in range(1, 9)]
    shuffled = [result(position, daily[rng.permutation(len(daily))])[0] for _ in range(8)]
    return np.median(rotated), np.median(shuffled)


def format_report(name, position, realized, lagged, quarter):
    net = [result(position, realized, fee) for fee in FEE_BPS]
    rotated, shuffled = controls(position, realized)
    by_quarter = [result(position[p], realized[p])[0] for p in (quarter == q for q in np.unique(quarter))]
    return (f"{name:<22} " + " ".join(f"{r[0]:+8.2f}" for r in net) +
            f"  DD {net[2][1]:5.2f}  entries {net[2][2]:4d}  +5m {result(position, lagged)[0]:+7.2f}"
            f"  L/S {np.count_nonzero(position > 0)}/{np.count_nonzero(position < 0)}"
            f"  rot {rotated:+7.2f}  shuf {shuffled:+7.2f}  quarters " +
            "/".join(f"{q:+.2f}" for q in by_quarter))


def verify():
    synthetic = np.column_stack((np.arange(OPEN, CLOSE, STEP), np.full((78, 5), 10.0)))
    future = synthetic.copy()
    future[(BOUNDARIES[1] - OPEN) // STEP, 1:5] = 12
    original = intraday(synthetic, 10, 10)
    varied = intraday(future, 10, 10)
    np.testing.assert_array_equal(original[0][0], varied[0][0])
    np.testing.assert_allclose(varied[1][0], np.log(1.2))
    months = {date(2024, m, d): synthetic for m in range(1, 13) for d in (3, 10)}
    jan_first, jan_later = date(2025, 1, 2), date(2025, 1, 6)
    months[jan_first] = synthetic
    first, _ = histories(months)
    months[jan_later] = future
    extended, _ = histories(months)
    np.testing.assert_array_equal(first[jan_first][0], extended[jan_first][0])
    assert first[jan_first][0].shape == (SLOTS, RECENT + DAYS + WEEKS + MONTHS, 7)
    constant = np.ones(SLOTS * 18)
    r = np.arange(len(constant)) / 100000
    np.testing.assert_allclose(controls(constant, r), [result(constant, r)[0]] * 2)
    score = np.tile([25, 14, 8, -25, -14, 0], 2) / 10000
    np.testing.assert_array_equal(targets(score, 20), np.tile([1, 1, 0, -1, -1, 0], 2))


def research(folder):
    universe = {}
    for symbol in SYMBOLS:
        path = data_path(folder, symbol)
        with path.open("rb") as stream:
            fingerprint = file_digest(stream, "sha256").hexdigest()
        history, rejected = histories(load_days(path))
        universe[symbol] = history
        print(f"{symbol:4} {len(history)} eligible sessions; {rejected} missing intraday grids; sha256 {fingerprint}")
    market = universe.pop("QQQ")
    rows = {}
    for symbol, asset in universe.items():
        days = sorted(asset.keys() & market.keys())
        if not days:
            raise ValueError(f"No common days for {symbol} and QQQ")
        x = np.concatenate([np.concatenate((asset[day][0], market[day][0]), axis=2) for day in days])
        raw, lagged, brk = [np.concatenate([asset[day][k] for day in days]) for k in (1, 2, 3)]
        clock = np.concatenate([calendar(day) for day in days])
        year = np.repeat([day.year for day in days], SLOTS)
        quarter = np.repeat([(day.month - 1) // 3 + 1 for day in days], SLOTS)
        if not all(np.any(span) for span in (year < 2025, year == 2025, year == 2026)):
            raise ValueError(f"Missing chronological split for {symbol}")
        rows[symbol] = x.astype(np.float32), raw, lagged, brk, clock.astype(np.float32), year, quarter
        print(f"{symbol:4} slots: train {(year < 2025).sum()}, validate {(year == 2025).sum()}, "
              f"test {(year == 2026).sum()}, {days[0]}..{days[-1]}")
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("data", type=Path)
    args = parser.parse_args()
    torch.set_num_threads(4)
    torch.use_deterministic_algorithms(True)
    verify()
    rows = research(args.data)
    experiments = (
        ("recent MLP", MLP, RECENT, True, False),
        ("multiscale MLP", MLP, None, True, False),
        ("attention", Attention, None, True, False),
        ("attention no phases", Attention, None, False, False),
        ("attention BE only", Attention, None, True, True),
    )
    scores, selections = {}, {}
    for name, kind, length, phases, be_only in experiments:
        training = {s: r for s, r in rows.items() if not be_only or s == "BE"}
        x = np.concatenate([r[0][r[5] < 2025, :length] for r in training.values()])
        y = np.concatenate([r[1][r[5] < 2025] for r in training.values()]).astype(np.float32)
        # Calendar columns are ordered as four sine then four cosine terms; removing
        # season phases keeps both clock/day-of-week pairs.
        cols = [0, 1, 4, 5] if not phases else list(range(8))
        clock = np.concatenate([r[4][r[5] < 2025][:, cols] for r in training.values()])
        counts = [len(r[5]) for r in rows.values()]
        eval_x = np.concatenate([r[0][:, :length] for r in rows.values()])
        eval_clock = np.concatenate([r[4][:, cols] for r in rows.values()])
        all_scores = [train(kind, x, y, clock, eval_x, eval_clock, seed) for seed in SEEDS]
        if not all(np.isfinite(s).all() for s in all_scores):
            raise ValueError(f"Non-finite model output for {name}")
        chunks = [np.split(s, np.cumsum(counts)[:-1]) for s in all_scores]
        scores[name] = dict(zip(rows, (np.stack(z) for z in zip(*chunks))))
        val = rows["BE"][5] == 2025
        spot = scores[name]["BE"][:, val].mean(axis=0)
        val_y = rows["BE"][1][val]
        select = max(reversed(THRESHOLDS), key=lambda t: result(targets(spot, t), val_y)[0])
        selections[name] = select
        print(f"{name:<22} BE validation: trigger {select:g} bps, net "
              f"{result(targets(spot, select), val_y)[0]:+.2f}%, fixed 20 "
              f"{result(targets(spot, 20), val_y)[0]:+.2f}%")
    _, actual, lagged, breakout, _, year, quarter = rows["BE"]
    test = year == 2026
    print("BE 2026: percent net at 1/2/5/10 bps round-trip + 2 bps slippage per side")
    for name, position in (("flat", np.zeros_like(year)), ("always long", np.ones_like(year)),
                           ("always short", -np.ones_like(year)), ("prior RTH high", breakout.astype(int))):
        print(format_report(name, position[test], actual[test], lagged[test], quarter[test]))
    for name in scores:
        sample = scores[name]["BE"][:, test]
        mean = sample.mean(axis=0)
        print(format_report(name, targets(mean, selections[name]), actual[test], lagged[test], quarter[test]))
        print(format_report(name + " [20]", targets(mean, 20), actual[test], lagged[test], quarter[test]))
        rmse = np.sqrt(np.mean(np.square(mean - actual[test]))) * 10000
        correlation = np.corrcoef(mean, actual[test])[0, 1]
        seed_nets = "/".join(f"{result(targets(s, 20), actual[test])[0]:+.2f}" for s in sample)
        print(f"   test RMSE {rmse:.2f} bps, correlation {correlation:+.3f}, fixed-trigger seed nets {seed_nets}")
    print(f"Zero forecast BE test RMSE: {np.sqrt(np.mean(actual[test] ** 2)) * 10000:.2f} bps")
    print("Tech 2026, net at 5 bps using fixed 20 bps trigger; all models pooled except BE-only:")
    for symbol, (_, y, _, _, _, year, _) in rows.items():
        if symbol == "BE":
            continue
        test = year == 2026
        plus, minus = result(np.ones(test.sum()), y[test])[0], result(-np.ones(test.sum()), y[test])[0]
        net = [f"{name}: {result(targets(score[symbol][:, test].mean(axis=0), 20), y[test])[0]:+.2f}"
               for name, score in scores.items() if name != "attention BE only"]
        print(f"{symbol} " + ", ".join(net) + f", long/short: {plus:+.2f}/{minus:+.2f}")


if __name__ == "__main__":
    main()
