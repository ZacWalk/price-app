"""BE intraday price-action ablation; offline CSV research, not live trading."""

import argparse
import csv
from datetime import datetime
from pathlib import Path
from zoneinfo import ZoneInfo

import numpy as np
import torch
from torch import nn


WINDOW = 30
HORIZON = 15
OPEN = 9 * 60 + 30
BOUNDARIES = np.arange(10 * 60, 15 * 60 + 46, HORIZON)
SLOTS = len(BOUNDARIES) - 1
FEE_BPS = (1, 2, 5, 10)
SLIP_BPS = 2
THRESHOLDS = (0, 5, 10, 20, 30, 50, np.inf)
EXCLUDED = {20261127, 20261218}  # Scheduled half-day and known partial download.


def load_days(path):
    ny = ZoneInfo("America/New_York")
    days = {}
    last = 0
    with path.open(newline="", encoding="utf-8") as stream:
        rows = csv.reader(stream)
        if next(rows) != ["time", "open", "high", "low", "close", "volume", "session"]:
            raise ValueError("Expected canonical Alpaca BE CSV")
        for time, op, high, low, close, volume, day in rows:
            time, day = int(time), int(day)
            stamp = datetime.fromtimestamp(time / 1000, ny)
            minute = stamp.hour * 60 + stamp.minute
            o, h, l, c, v = map(float, (op, high, low, close, volume))
            if (time <= last or time % 60000 or day != int(stamp.strftime("%Y%m%d"))
                    or not np.isfinite((o, h, l, c, v)).all()
                    or not 0 < l <= min(o, c) <= max(o, c) <= h or v < 0):
                raise ValueError(f"Invalid BE bar at {time}")
            last = time
            close_minute = 13 * 60 if day == 20261127 else 16 * 60
            if OPEN <= minute < close_minute:
                days.setdefault(day, []).append((minute, o, h, l, c, v))
    return days


def candles(bars):
    minute, op, high, low, close, volume = bars.T
    o, h, l, c = np.log([op, high, low, close])
    prev = np.r_[o[0], c[:-1]]
    vol = np.log1p(volume)
    cumulative = np.r_[0.0, vol.cumsum()]
    index = np.arange(len(bars))
    left = np.maximum(0, index - 20)
    # Use only previous observed volume and record actual time gaps, never invent bars.
    relative_volume = vol - (cumulative[index] - cumulative[left]) / np.maximum(1, index - left)
    relative_volume[0] = 0
    return np.column_stack((c - prev, o - prev, c - o, h - np.maximum(o, c),
                            np.minimum(o, c) - l, relative_volume, (minute - OPEN) / 390,
                            np.diff(minute, prepend=minute[0]) - 1))


def samples(days):
    train_x, train_y, eval_x, eval_y, lagged_y, eval_dates, breakout, delays = ([] for _ in range(8))
    previous_high = None
    for day, rows in days.items():
        bars = np.asarray(rows)
        if day in EXCLUDED:
            previous_high = bars[:, 2].max()
            continue
        minute = bars[:, 0]
        features = candles(bars)
        if day <= 20260731:
            # Dense overlapping labels only in training, all contained within one session.
            decision = np.arange(WINDOW - 1, len(bars) - 1)
            enter = decision + 1
            leave = np.searchsorted(minute, minute[enter] + HORIZON)
            valid = leave < len(bars)
            decision, enter, leave = decision[valid], enter[valid], leave[valid]
            train_x.append(features[decision[:, None] - np.arange(WINDOW - 1, -1, -1)])
            train_y.append(np.log(bars[leave, 1]) - np.log(bars[enter, 1]))
        else:
            fill = np.searchsorted(minute, BOUNDARIES)
            lagged_fill = np.searchsorted(minute, BOUNDARIES + 1)
            if (fill[0] < WINDOW or lagged_fill[-1] >= len(bars)
                    or np.any(np.diff(fill) <= 0) or np.any(np.diff(lagged_fill) <= 0)):
                raise ValueError(f"Missing history or scoring interval on {day}")
            # Entry at the first observed open at or after the boundary. The signal
            # uses only completed candles strictly before the scheduled boundary.
            decision = fill[:-1] - 1
            eval_x.append(features[decision[:, None] - np.arange(WINDOW - 1, -1, -1)])
            eval_y.append(np.diff(np.log(bars[fill, 1])))
            lagged_y.append(np.diff(np.log(bars[lagged_fill, 1])))
            eval_dates.extend([day] * SLOTS)
            breakout.extend(bars[decision, 4] > previous_high)
            delays.extend(minute[fill] - BOUNDARIES)
        previous_high = bars[:, 2].max()
    return (np.concatenate(train_x), np.concatenate(train_y), np.concatenate(eval_x), np.concatenate(eval_y),
            np.concatenate(lagged_y), np.asarray(eval_dates), np.asarray(breakout), np.asarray(delays))


def summaries(x):
    fields = [x[:, -1, :]]
    for width in (5, 15, WINDOW):
        recent = x[:, -width:, :]
        fields.extend((recent.mean(axis=1), recent.std(axis=1)))
    return np.column_stack(fields)


def ridge(x, y, other):
    mean, scale = x.mean(axis=0), x.std(axis=0)
    scale[scale < 1e-8] = 1
    x = np.clip((x - mean) / scale, -8, 8)
    other = np.clip((other - mean) / scale, -8, 8)
    # Fixed L2 regularization, in units of the mean squared loss.
    weight = np.linalg.solve(x.T @ x + len(x) * 0.05 * np.eye(x.shape[1]), x.T @ (y - y.mean()))
    return other @ weight + y.mean()


class TemporalConv(nn.Module):
    def __init__(self, channels):
        super().__init__()
        layers = []
        for kernel, dilation in ((4, 1), (3, 2), (3, 4), (3, 7)):
            layers.extend((nn.Conv1d(channels, 12, kernel, dilation=dilation), nn.ReLU()))
            channels = 12
        self.filters = nn.Sequential(*layers)
        self.output = nn.Linear(12, 1)

    def forward(self, x):
        # The final activation sees all 30 completed candles and nothing later.
        return self.output(self.filters(x.transpose(1, 2))[:, :, -1]).squeeze(1)


def neural(x, y, other, kind, seed):
    torch.manual_seed(seed)
    if kind == "lag-mlp":
        model = nn.Sequential(nn.Flatten(), nn.Linear(x.shape[1] * x.shape[2], 12),
                              nn.ReLU(), nn.Linear(12, 1), nn.Flatten(0))
    else:
        model = TemporalConv(x.shape[2])
    opt = torch.optim.AdamW(model.parameters(), lr=0.001, weight_decay=0.01)
    train, test = (torch.from_numpy(a.astype(np.float32)) for a in (x, other))
    target = torch.from_numpy((y * 100).astype(np.float32))
    for _ in range(12):
        model.train()
        for ids in torch.randperm(len(train)).split(512):
            opt.zero_grad()
            loss = nn.functional.huber_loss(model(train[ids]), target[ids], delta=1)
            loss.backward()
            opt.step()
    model.eval()
    with torch.no_grad():
        result = torch.cat([model(batch) for batch in test.split(512)]).numpy()
    return result / 100


def targets(score, threshold):
    return (score > threshold / 10000).astype(int) - (score < -threshold / 10000).astype(int)


def replay(position, underlying, fee, slots=SLOTS):
    pos = position.reshape(-1, slots)
    gross = pos * underlying.reshape(pos.shape)
    units = np.abs(np.diff(pos, prepend=0, axis=1))
    entries = int(np.count_nonzero((units != 0) & (pos != 0)))
    units[:, -1] += np.abs(pos[:, -1])  # Flat each night; charge the exit.
    net = gross - units * (fee / 2 + SLIP_BPS) / 10000
    equity = np.r_[0, net.ravel().cumsum()]
    drawdown = (np.maximum.accumulate(equity) - equity).max()
    return np.expm1(equity[-1]) * 100, -np.expm1(-drawdown) * 100, entries, int(units.sum())


def choose(score, realized):
    # Conservative tie-break (flat first); no test scores participate.
    return max(reversed(THRESHOLDS), key=lambda t: replay(targets(score, t), realized, 5)[0])


def report(name, position, realized, lagged):
    results = [replay(position, realized, fee) for fee in FEE_BPS]
    _, dd, entries, units = results[2]
    daily = realized.reshape(-1, SLOTS)
    rng = np.random.default_rng(7)
    rotated = [replay(position, np.roll(daily, len(daily) * i // 9, axis=0), 5)[0] for i in range(1, 9)]
    shuffled = [replay(position, daily[rng.permutation(len(daily))], 5)[0] for _ in range(8)]
    slower = replay(position, lagged, 5)[0]
    gross = np.expm1(position @ realized) * 100
    print(f"{name:<22} " + " ".join(f"{r[0]:+8.3f}" for r in results)
          + f" {gross:+8.3f} {dd:7.3f} {entries:7d} {units:6d} {np.median(rotated):+8.3f} {np.median(shuffled):+8.3f}"
          + f" {slower:+8.3f}")


def verify():
    long = np.ones(SLOTS * 2, dtype=int)
    position = long.copy()
    position[1] = -1
    r = np.zeros_like(long, dtype=float)
    r[1] = -0.01
    net, dd, entries, units = replay(position, r, 5)
    assert units == 8 and entries == 4
    np.testing.assert_allclose(net, 100 * np.expm1(0.01 - 8 * 4.5 / 10000))
    np.testing.assert_allclose(dd, -100 * np.expm1(-5 * 4.5 / 10000))
    np.testing.assert_allclose(replay(long, r, 5)[0], replay(long, r[::-1], 5)[0])
    assert np.array_equal(targets(np.array([-0.1, 0, 0.1]), np.inf), [0, 0, 0])
    synthetic = np.array([[570, 10, 11, 9, 11, 20], [571, 11, 12, 10, 10, 15],
                          [574, 8, 10, 7, 9, 12]], dtype=float)
    np.testing.assert_array_equal(candles(synthetic)[:2], candles(synthetic[:2]))
    day = np.column_stack((np.arange(OPEN, 16 * 60), np.full((390, 5), 10.0)))
    changed = day.copy()
    changed[45, 1:5] = 12  # The first scheduled exit may change its label, not its input.
    base = samples({20260731: day, 20260803: day})
    later = samples({20260731: day, 20260803: changed})
    np.testing.assert_array_equal(base[2][0], later[2][0])
    np.testing.assert_allclose(later[3][0] - base[3][0], np.log(1.2))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv", type=Path)
    args = parser.parse_args()
    torch.set_num_threads(2)
    torch.use_deterministic_algorithms(True)
    verify()
    x, y, out, realized, lagged, dates, brk, delays = samples(load_days(args.csv))
    val = dates < 20261101
    test = ~val
    november = (dates >= 20261101) & (dates < 20261201)
    december = dates >= 20261201
    if not val.any() or not november.any() or not december.any():
        raise ValueError("Expected full 2026 BE training, validation and replay windows")
    print(f"Training {len(y)} labels; validation {val.sum()} slots, {dates[val][0]}..{dates[val][-1]}; "
          f"test {test.sum()} slots, {dates[test][0]}..{dates[test][-1]}; slots/day {SLOTS}")
    print(f"Observed fills delayed beyond schedule: {np.count_nonzero(delays)}/{len(delays)}, "
          f"max {delays.max():.0f} minutes")
    scores = {
        "summary-ridge": ridge(summaries(x), y, summaries(out)),
        "lag-ridge": ridge(x.reshape(len(x), -1), y, out.reshape(len(out), -1)),
    }
    mean, scale = x.mean(axis=(0, 1)), x.std(axis=(0, 1))
    scale[scale < 1e-8] = 1
    x = np.clip((x - mean) / scale, -8, 8)
    out = np.clip((out - mean) / scale, -8, 8)
    seeds = (7, 8, 9)
    variants = {}
    for name in ("lag-mlp", "temporal-conv"):
        variants[name] = [neural(x, y, out, name, seed) for seed in seeds]
        scores[name] = np.mean(variants[name], axis=0)
    # Freeze all thresholds and the validation winner before presenting any test score.
    selected = {name: choose(score[val], realized[val]) for name, score in scores.items()}
    val_nets = {name: replay(targets(score[val], selected[name]), realized[val], 5)[0]
                for name, score in scores.items()}
    winner = max(val_nets, key=val_nets.get)
    print(f"Validation selection: {winner}" if val_nets[winner] > 0 else "Validation selection: flat")
    for name, family in variants.items():
        for seed, score in zip(seeds, family):
            print(f"{name} seed {seed}, fixed 10 bps trigger: "
                  f"val {replay(targets(score[val], 10), realized[val], 5)[0]:+.3f}%, "
                  f"test {replay(targets(score[test], 10), realized[test], 5)[0]:+.3f}%")
    for name, score in scores.items():
        fixed_val_net = replay(targets(score[val], 10), realized[val], 5)[0]
        rmse = np.sqrt(np.mean(np.square(score[test] - realized[test]))) * 10000
        ic = np.corrcoef(score[test], realized[test])[0, 1]
        print(f"{name:<16} trigger {selected[name]:>4g} bps | val net {val_nets[name]:+.3f}%, "
              f"fixed 10 bps {fixed_val_net:+.3f}% "
              f"| test RMSE {rmse:.2f} bps, Pearson {ic:+.4f}")
    print(f"Zero forecast test RMSE: {np.sqrt(np.mean(realized[test] ** 2)) * 10000:.2f} bps")
    print(f"{'Policy':<22} {'1 bps':>8} {'2 bps':>8} {'5 bps':>8} {'10 bps':>8} "
          f"{'Gross':>8} {'Max DD':>7} {'Entries':>7} {'Units':>6} {'Rotated':>8} {'Shuffle':>8} {'+1 min':>8}")
    for name, position in (("flat", np.zeros_like(dates)), ("always long", np.ones_like(dates)),
                           ("always short", -np.ones_like(dates)), ("prior RTH high", brk.astype(int))):
        report(name, position[test], realized[test], lagged[test])
        print(f"  Validation at 5 bps: {replay(position[val], realized[val], 5)[0]:+.3f}%")
    for name, score in scores.items():
        report(name, targets(score[test], selected[name]), realized[test], lagged[test])
        report(name + " (fixed 10)", targets(score[test], 10), realized[test], lagged[test])
    for part in (november, december):
        nets = [f"{name} {replay(targets(score[part], 10), realized[part], 5)[0]:+.3f}%"
                for name, score in scores.items()]
        print(f"Fixed 10 bps triggers, {dates[part][0]}..{dates[part][-1]}: " + ", ".join(nets))


if __name__ == "__main__":
    main()
