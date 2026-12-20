"""Fit a finite-horizon portfolio agent to intraday equities, offline."""

import argparse
import csv
from datetime import date, datetime
from itertools import chain
from pathlib import Path
from zoneinfo import ZoneInfo

import numpy as np
import torch
from torch import nn

from be_price_action import FEE_BPS, SLIP_BPS
from equity_context import EARLY_CLOSE, OPEN, SYMBOLS, candle, data_path, load_days


GRID = np.array([585, 600, 615, 630, *range(660, 931, 30), 945])
SLOTS = len(GRID) - 1
SIZE = np.array([0, 0.25, -0.25, 0.50, -0.50, 1.0, -1.0])
STEPS = np.diff(GRID)
SEEDS = (7, 8, 9)
ZONE = ZoneInfo("America/New_York")


def eth_hours(folder):
    time, price = [], []
    for year in range(2021, 2027):
        for month in range(1, 12 if year == 2026 else 13):
            path = folder / f"ETHUSDT-1h-{year}-{month:02}.csv"
            with path.open(newline="", encoding="utf-8") as stream:
                rows = csv.reader(stream)
                first = next(rows, [])
                if not first:
                    raise ValueError(f"Empty crypto file: {path.name}")
                if first[0] == "open_time":
                    indices = [first.index(name) for name in ("open_time", "close_time", "close")]
                else:
                    indices = [0, 6, 4]
                    rows = chain([first], rows)
                for row in rows:
                    start, end, close = (row[i] for i in indices)
                    start, end, close = int(start), int(end) + 1, float(close)
                    if (end - start != 3600000 or start % 3600000
                            or (time and end != time[-1] + 3600000)
                            or not np.isfinite(close) or close <= 0):
                        raise ValueError(f"Missing or invalid ETH hour in {path.name}: {start}")
                    time.append(end)
                    price.append(close)
    if not time:
        raise ValueError("No hourly Binance ETH candles")
    return np.array(time), np.log(price)


def epoch(day, minute):
    return int(datetime(day.year, day.month, day.day, minute // 60, minute % 60, tzinfo=ZONE).timestamp()) * 1000


def crypto_features(hourly, day, previous, previous_close):
    hours, price = hourly
    now = np.searchsorted(hours, [epoch(day, int(t)) for t in GRID[:-1]], side="left") - 1
    prior = np.searchsorted(hours, epoch(previous, previous_close), side="right") - 1
    if prior < 0 or now[0] < 24:
        return None
    if epoch(day, int(GRID[-2])) - hours[now[-1]] > 3600000:
        raise ValueError(f"ETH history is stale on {day}")
    return np.column_stack((price[now] - price[prior], price[now] - price[now - 3],
                            price[now] - price[now - 12], price[now] - price[now - 24]))


def equity_features(days):
    result, history = {}, []
    for day, rows in days.items():
        bars = np.asarray(rows)
        minute = bars[:, 0]
        if (not np.isfinite(bars).all() or np.any(bars[:, 3] <= 0) or np.any(bars[:, 5] < 0)
                or np.any(bars[:, 3] > np.minimum(bars[:, 1], bars[:, 4]))
                or np.any(bars[:, 2] < np.maximum(bars[:, 1], bars[:, 4]))):
            raise ValueError(f"Invalid OHLCV on {day}")
        early = int(day.strftime("%Y%m%d")) in EARLY_CLOSE
        close_minute = 780 if early else 960
        if len(history) >= 20 and not early and minute[0] == OPEN:
            i = np.searchsorted(minute, GRID)
            late = np.searchsorted(minute, GRID + 5)
            if late[-1] < len(bars) and np.array_equal(minute[i], GRID) and np.array_equal(minute[late], GRID + 5):
                levels = np.asarray(history[-20:])[:, :3]
                features = []
                for boundary, stop in zip(GRID[:-1], i[:-1]):
                    start = np.searchsorted(minute, boundary - 15)
                    if stop == start:
                        break
                    daily = candle(bars[:stop], levels[-1, 0], (boundary - OPEN) // 5, levels[:, 1].mean())
                    recent = candle(bars[start:stop], bars[start - 1, 4] if start else levels[-1, 0],
                                    3, levels[:, 1].mean())
                    features.append(np.r_[daily, recent, np.log(levels[-1, 0] / levels[-5, 0]),
                                          np.log(levels[-1, 0] / levels[0, 0]), levels[:, 2].mean()])
                if len(features) == SLOTS:
                    result[day] = (np.asarray(features), bars[i, 1], bars[late, 1])
        history.append((bars[-1, 4], bars[:, 5].sum() / ((close_minute - OPEN) // 5),
                        np.log(bars[:, 2].max() / bars[:, 3].min())))
    return result


def load_panel(folder, eth):
    market_days = load_days(data_path(folder, "QQQ"))
    market = equity_features(market_days)
    hourly = eth_hours(eth)
    calendar = list(market_days)
    clocks = np.column_stack(((GRID[:-1] - OPEN) / 390, STEPS / 30))
    crypto = {}
    for old, day in zip(calendar, calendar[1:]):
        if day >= date(2026, 12, 1):
            break
        if day in market:
            close = 780 if int(old.strftime("%Y%m%d")) in EARLY_CLOSE else 960
            features = crypto_features(hourly, day, old, close)
            if features is not None:
                crypto[day] = features
    rows = {}
    for symbol in SYMBOLS:
        if symbol == "QQQ":
            continue
        asset = equity_features(load_days(data_path(folder, symbol)))
        days = sorted(asset.keys() & market.keys() & crypto.keys())
        x = np.stack([np.c_[asset[d][0], market[d][0], clocks, crypto[d]] for d in days])
        price = np.stack([asset[d][1] for d in days])
        late = np.stack([asset[d][2] for d in days])
        rows[symbol] = np.array([d.year for d in days]), x, price, late
    return rows


def fee_factor(previous, target, fee):
    commission = (fee / 2 + SLIP_BPS) / 10000
    direction = np.sign(target - previous)
    return (1 + commission * direction * previous) / (1 + commission * direction * target)


def drift(target, relative):
    return target * relative / (1 + target * (relative - 1))


def outcome(prices, target, fee):
    relative = prices[:, 1:] / prices[:, :-1]
    wealth = 1 + target * (relative - 1)
    if np.any(wealth <= 0):
        raise ValueError("Portfolio insolvent at the requested exposure")
    after = drift(target, relative)
    before = np.concatenate([np.zeros_like(after[:, :1]), after[:, :-1]], axis=1)
    cost = np.log(fee_factor(before, target, fee))
    cost[:, -1] += np.log(fee_factor(after[:, -1], 0, fee))
    return np.log(wealth), cost


def training_targets(prices, fitness, future_weight, sizes=SIZE, fee=5):
    returns = prices[:, 1:] / prices[:, :-1]
    gross = np.log1p((returns[:, :, None] - 1) * sizes)
    after = drift(sizes, returns[:, :, None])
    # Modest downside aversion in training only; all reported returns are actual simulated P&L.
    reward = gross - 25 * np.minimum(gross, 0) ** 2
    reward[:, -1] += np.log(fee_factor(after[:, -1], 0, fee))
    if future_weight:
        switch = np.log(fee_factor(after[:, :-1, :, None], sizes, fee))
        continuation = np.max(fitness[:, 1:, None, :] + switch, axis=-1)
        reward[:, :-1] += future_weight * continuation
    return reward


class Scores(nn.Module):
    def __init__(self, width, actions):
        super().__init__()
        self.net = nn.Sequential(nn.Linear(width, 48), nn.Tanh(), nn.Linear(48, actions))

    def forward(self, x):
        return self.net(x)


def fit(x, prices, other, seed, multi_step, sizes=SIZE, fee=5):
    torch.manual_seed(seed)
    center, scale = x.mean(axis=(0, 1)), x.std(axis=(0, 1))
    scale[scale < 1e-8] = 1
    tr, ev = (torch.from_numpy(np.clip((a - center) / scale, -6, 6).astype(np.float32))
              for a in (x, other))
    model = Scores(x.shape[-1], len(sizes))
    optimizer = torch.optim.AdamW(model.parameters(), lr=0.002, weight_decay=0.04)
    fitness = np.zeros((*x.shape[:2], len(sizes)))
    flat = tr.flatten(0, 1)
    for _ in range(9):
        target = torch.from_numpy((100 * training_targets(prices, fitness, 0.95 if multi_step else 0,
                                                          sizes, fee))
                                  .astype(np.float32)).flatten(0, 1)
        for _ in range(2):
            for ids in torch.randperm(len(flat)).split(512):
                optimizer.zero_grad()
                loss = nn.functional.huber_loss(model(flat[ids]), target[ids], delta=1)
                loss.backward()
                optimizer.step()
        with torch.no_grad():
            # Common value cancels across actions and keeps the Bellman targets centered.
            fitness = model(tr).numpy() / 100
            fitness -= fitness[:, :, :1].copy()
    with torch.no_grad():
        return model(ev).numpy() / 100


def decisions(scores, margin, sizes=SIZE, *, actions=SIZE, fee=5):
    chosen = np.zeros(scores.shape[:2])
    previous = np.zeros(len(scores))
    for s, q in enumerate(scores.transpose(1, 0, 2)):
        q = q + np.log(fee_factor(previous[:, None], actions, fee))
        q -= margin * np.abs(previous[:, None] - actions) / 10000
        q[:, ~np.isin(actions, sizes)] = -np.inf
        chosen[:, s] = actions[np.argmax(q, axis=1)]
        previous = chosen[:, s]
    return chosen


def statistics(target, prices, fee):
    gross, cost = outcome(prices, target, fee)
    equity = np.r_[0, (gross + cost).ravel().cumsum()]
    return pct(equity[-1]), pct((equity - np.maximum.accumulate(equity)).min()) * -1


def pct(log):
    return 100 * np.expm1(log)


def timing(target, prices):
    relative = prices[:, 1:] / prices[:, :-1]
    _, cost = outcome(prices, target, 5)
    rng = np.random.default_rng(7)
    rotated, shuffled = [], []
    for k in range(1, 9):
        rotated.append(np.log1p(target * (np.roll(relative, len(relative) * k // 9, axis=0) - 1)).sum())
        shuffled.append(np.log1p(target * (relative[rng.permutation(len(relative))] - 1)).sum())
    return pct(np.median(rotated) + cost.sum()), pct(np.median(shuffled) + cost.sum())


def choose(score, year, prices, late):
    best, value = np.zeros(score.shape[:2]), 0
    selected = "flat"
    for margin in (0, 2, 5, 10):
        target = decisions(score, margin)
        clips = []
        for part in (2024, 2025):
            v = year == part
            if np.count_nonzero(np.any(target[v] != 0, axis=1)) < 30:
                break
            for marks in (prices, late):
                clips.append(statistics(target[v], marks[v], 10)[0])
        if len(clips) == 4 and min(clips) > value:
            best, value, selected = target, min(clips), f"{margin} bps"
    return selected, best


def report(name, target, year, prices, late):
    valid = [statistics(target[year == y], late[year == y], 10)[0] for y in (2024, 2025)]
    use = year == 2026
    target, prices, late = target[use], prices[use], late[use]
    net = [statistics(target, prices, fee)[0] for fee in FEE_BPS]
    rot, perm = timing(target, prices)
    changes = np.diff(target, prepend=0, axis=1)
    entries = np.count_nonzero((target != 0) & ((target - changes) * target <= 0))
    signed = target.mean()
    active = np.count_nonzero(target)
    early = np.count_nonzero(target[:, :3])
    print(f"{name:<24} val {valid[0]:+6.2f}/{valid[1]:+6.2f} "
          + " ".join(f"{n:+7.2f}" for n in net)
          + f"  late10 {statistics(target, late, 10)[0]:+7.2f} DD5 {statistics(target, prices, 5)[1]:5.2f}"
          + f"  timing {rot:+.2f}/{perm:+.2f} entries {entries:3d} active {active:4d} early {early:3d}"
          + f"  signed/gross {signed:+.2f}/{np.abs(target).mean():.2f}"
          + f"  size .25/.50/1 {[int(np.count_nonzero(np.abs(target) == s)) for s in (0.25, 0.5, 1)]}")


def verify():
    prices = np.array([[100., 110., 99.]])
    gross, cost = outcome(prices, np.array([[0.5, -1.]]), 10)
    np.testing.assert_allclose(gross, np.log([[1.05, 1.1]]))
    c = 0.0007
    before = 0.5 * 1.1 / 1.05
    after = -0.9 / 1.1
    np.testing.assert_allclose(np.exp(cost), [[1 / (1 + c / 2), (1 - c * before) / (1 + c) * (1 + c * after)]])
    np.testing.assert_allclose(outcome(prices, np.zeros((1, 2)), 5), 0)
    target = training_targets(np.array([[100., 100., 101.]]), np.zeros((1, 2, len(SIZE))), 0)
    assert np.argmax(target[0, 1]) == list(SIZE).index(1) and np.all(target[0, 0] == 0)
    # No return can leak into the decision features for the bar whose open is changed.
    bars = np.column_stack((np.arange(OPEN, 960, 5), np.full((78, 5), 10.0)))
    days = {date(2024, 1, i): bars for i in range(1, 22)}
    earlier = equity_features(days)
    changed = bars.copy()
    changed[(GRID[0] - OPEN) // 5, 1:5] = 20
    days[date(2024, 1, 21)] = changed
    later = equity_features(days)
    np.testing.assert_array_equal(earlier[date(2024, 1, 21)][0][0], later[date(2024, 1, 21)][0][0])
    day = date(2024, 1, 3)
    hours = np.arange(epoch(date(2024, 1, 1), 0), epoch(day, 23 * 60), 3600000)
    series = np.arange(len(hours), dtype=float)
    before = crypto_features((hours, series), day, date(2024, 1, 2), 960)
    series[hours >= epoch(day, 600)] += 100
    after = crypto_features((hours, series), day, date(2024, 1, 2), 960)
    np.testing.assert_array_equal(before[:2], after[:2])
    rng = np.random.default_rng(7)
    cue = rng.choice([-1, 1], (300, SLOTS, 1))
    synthetic = 100 * np.cumprod(np.c_[np.ones(len(cue)), 1 + 0.01 * cue[:, :, 0]], axis=1)
    action = decisions(fit(cue[:200], synthetic[:200], cue[200:], 7, True), 0)
    assert np.mean(np.sign(action) == cue[200:, :, 0]) > 0.95


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("data", type=Path)
    parser.add_argument("eth_hourly", type=Path)
    args = parser.parse_args()
    torch.set_num_threads(2)
    torch.use_deterministic_algorithms(True)
    verify()
    rows = load_panel(args.data, args.eth_hourly)
    year, be, prices, late = rows["BE"]
    if not all(np.any(year == part) for part in (2024, 2025, 2026)):
        raise ValueError("Missing BE validation or test sessions")
    tr = np.concatenate([x[y <= 2023] for y, x, _, _ in rows.values()])
    labels = np.concatenate([p[y <= 2023] for y, _, p, _ in rows.values()])
    print(f"{len(tr)} pooled training sessions, {SLOTS} decisions/session; "
          f"BE 2024/25/26 {[int((year == y).sum()) for y in (2024, 2025, 2026)]}")
    variants = {}
    for name, multi, width in (("one-step equity", False, -4), ("one-step equity + ETH", False, None),
                               ("RL equity", True, -4), ("RL equity + ETH", True, None)):
        models = [fit(tr[:, :, :width], labels, be[:, :, :width], s, multi) for s in SEEDS]
        if not all(np.isfinite(s).all() for s in models):
            raise ValueError(f"Non-finite fitted scores for {name}")
        avg = np.mean(models, axis=0)
        margin, selected = choose(avg, year, prices, late)
        variants[name] = (models, avg, margin, selected)
    print("2026 net 1 / 2 / 5 / 10 bps fees, plus 2 bps slippage per side")
    shape = prices[:, :-1].shape
    rng = np.random.default_rng(7)
    random = np.repeat(rng.choice([0, 0, 0.5, -0.5], (len(year), 3)), [3, 6, SLOTS - 9], axis=1)
    breakout = 0.5 * (be[:, :, 0] + be[:, :, 3] > 0)
    for name, target in (("flat", np.zeros(shape)), ("long half", np.full(shape, 0.5)),
                         ("short half", np.full(shape, -0.5)), ("random (seed 7)", random),
                         ("half above prior close", breakout)):
        report(name, target, year, prices, late)
    for name, (models, avg, margin, selected) in variants.items():
        print(f"{name} validation selected {margin}")
        report(name + " [selected]", selected, year, prices, late)
        report(name + " [fixed]", decisions(avg, 0), year, prices, late)
        if name.startswith("RL"):
            report(name + " [unit only]", decisions(avg, 0, [0, 1, -1]), year, prices, late)
        test = year == 2026
        print("   fixed seed net5: " + "/".join(f"{statistics(decisions(s[test], 0), prices[test], 5)[0]:+.2f}"
                                               for s in models))


if __name__ == "__main__":
    main()
