"""Test daily relative-move reversal and continuation on the BE/tech SIP panel."""

import argparse
from datetime import date
from hashlib import file_digest
from pathlib import Path

import numpy as np
import torch
from torch import nn

from be_price_action import FEE_BPS, SLIP_BPS, replay
from equity_context import CLOSE, EARLY_CLOSE, OPEN, SYMBOLS, candle, data_path, load_days


ENTRY = {"intraday": 600, "overnight": 945}
EXIT = {"intraday": 945, "overnight": 585}
SEEDS = (7, 8, 9)


def observed(days, mode):
    """Build causal day features separately from fill prices and labels."""
    entry = ENTRY[mode]
    entries, history = {}, []
    for day, rows in days.items():
        bars = np.asarray(rows)
        minutes = bars[:, 0]
        if (not np.isfinite(bars).all() or np.any(bars[:, 3] <= 0) or np.any(bars[:, 5] < 0)
                or np.any(bars[:, 3] > np.minimum(bars[:, 1], bars[:, 4]))
                or np.any(bars[:, 2] < np.maximum(bars[:, 1], bars[:, 4]))):
            raise ValueError(f"Invalid OHLCV on {day}")
        past = bars[minutes < entry]
        yesterday = history[-1][2] if history else bars[0, 1]
        if len(history) >= 21 and len(past) >= 3 and past[0, 0] == OPEN:
            previous = np.asarray(history[-21:])
            normal = previous[-20:, 3].mean()
            now = candle(past, yesterday, (entry - OPEN) // 5, normal)
            levels = np.log(previous[:, 2])
            x = np.r_[now[:6], now[0] + now[3], levels[-1] - levels[-6],
                      levels[-1] - levels[0], np.std(np.diff(levels)),
                      np.log(past[-1, 4] / previous[-1, 0]), np.log(past[-1, 4] / previous[-1, 1])]
        else:
            x = None
        expected = ((780 if int(day.strftime("%Y%m%d")) in EARLY_CLOSE else CLOSE) - OPEN) // 5
        history.append((bars[:, 2].max(), bars[:, 3].min(), bars[-1, 4], bars[:, 5].sum() / expected))
        entries[day] = (x, dict(zip(minutes, bars[:, 1])))
    return entries


def assemble(asset, market, mode):
    dates = sorted(market)
    rows = []
    for day, next_day in zip(dates, dates[1:] + [None]):
        settle = day if mode == "intraday" else next_day
        if day not in asset or settle not in asset or int(day.strftime("%Y%m%d")) in EARLY_CLOSE:
            continue
        if day.year != settle.year:
            continue  # The label cannot cross a train/validation/test boundary.
        x, before = asset[day]
        m, _ = market[day]
        _, after = asset[settle]
        start, end = ENTRY[mode], EXIT[mode]
        if x is None or m is None or any(t not in before for t in (start, start + 5)):
            continue
        if any(t not in after for t in (end, end + 5)):
            continue
        r = np.log(after[end] / before[start])
        lag = np.log(after[end + 5] / before[start + 5])
        z = (x[6] - m[6]) / max(x[9], 0.005)
        weekday = day.weekday() / 5 * 2 * np.pi
        features = np.r_[x, m, x[:9] - m[:9], z, np.sin(weekday), np.cos(weekday)]
        rows.append((day.year, day.toordinal(), (settle - day).days, features, r, lag))
    if not rows:
        raise ValueError(f"No matched {mode} samples")
    return tuple(np.asarray(col) for col in zip(*rows))


def predict(kind, x, y, other):
    center, scale = x.mean(axis=0), x.std(axis=0)
    scale[scale < 1e-8] = 1
    x, other = (np.clip((a - center) / scale, -6, 6) for a in (x, other))
    if kind in ("ridge", "kernel"):
        if kind == "kernel":
            rng = np.random.default_rng(7)
            directions = rng.standard_normal((x.shape[1], 256)) / np.sqrt(x.shape[1])
            phase = rng.uniform(0, 2 * np.pi, size=256)
            x, other = (np.c_[a, np.sqrt(2) * np.cos(a @ directions + phase)] for a in (x, other))
        yc = np.clip(y, -0.07, 0.07)
        weights = np.linalg.solve(x.T @ x + len(x) * 0.3 * np.eye(x.shape[1]), x.T @ (yc - yc.mean()))
        return other @ weights + yc.mean()

    scores = []
    tr, ev, label = (torch.from_numpy(a.astype(np.float32)) for a in (x, other, 100 * y))
    for seed in SEEDS:
        torch.manual_seed(seed)
        model = nn.Sequential(nn.Linear(x.shape[1], 16), nn.Tanh(), nn.Linear(16, 1))
        opt = torch.optim.AdamW(model.parameters(), lr=0.002, weight_decay=0.02)
        for _ in range(12):
            for ids in torch.randperm(len(tr)).split(128):
                opt.zero_grad()
                loss = nn.functional.huber_loss(model(tr[ids]).squeeze(1), label[ids], delta=1)
                loss.backward()
                opt.step()
        with torch.no_grad():
            scores.append(model(ev).squeeze(1).numpy() / 100)
    return np.mean(scores, axis=0)


def net_steps(position, returned, fee):
    # One complete round trip per nonzero row; no overlapping exposure.
    return position * returned - np.abs(position) * (fee + 2 * SLIP_BPS) / 10000


def select(choices, year, ret, lag):
    validation = (year == 2024, year == 2025)
    best = ("flat", 0)
    for name, position in choices.items():
        if any(np.count_nonzero(position[v]) < 20 for v in validation):
            continue
        # A candidate must make money in both validation years at the higher
        # cost and the later fill, and add timing beyond its directional bias.
        scores = []
        for v in validation:
            for returns in (ret, lag):
                p, r = position[v], returns[v]
                daily = net_steps(p, r, 10).mean()
                excess = (p * (r - r.mean())).mean()
                scores.extend((daily, excess))
        if min(scores) > best[1]:
            best = (name, min(scores))
    return best[0]


def timing(position, ret, gaps, years=None):
    rng = np.random.default_rng(7)
    groups = gaps if years is None else np.column_stack((years, gaps))
    _, group_id = np.unique(groups, axis=0, return_inverse=True)
    shifts, shuffles = [], []
    for step in range(1, 9):
        shifted, shuffled = ret.copy(), ret.copy()
        for group in np.unique(group_id):
            idx = np.flatnonzero(group_id == group)
            shifted[idx] = np.roll(ret[idx], len(idx) * step // 9)
            shuffled[idx] = ret[rng.permutation(idx)]
        shifts.append(net_steps(position, shifted, 10).sum())
        shuffles.append(net_steps(position, shuffled, 10).sum())
    return pct(np.median(shifts)), pct(np.median(shuffles))


def weekly_bounds(daily, dates):
    # Bootstrap weeks, not individual trades, to retain within-week dependence.
    _, inverse = np.unique((dates - 1) // 7, return_inverse=True)
    weekly = np.bincount(inverse, weights=daily)
    rng = np.random.default_rng(7)
    return pct(np.quantile(rng.choice(weekly, (4000, len(weekly))).sum(axis=1), (0.025, 0.975)))


def pct(log):
    return np.expm1(log) * 100


def event_rule(z, threshold, fade=False, long_only=False):
    position = np.where(np.abs(z) >= threshold, np.sign(z), 0)
    if fade:
        position = -position
    return np.maximum(position, 0) if long_only else position


def diagnostics(name, p, year, dates, gaps, ret, lag):
    val = [pct(net_steps(p[q], lag[q], 10).sum()) for q in (year == 2024, year == 2025)]
    q = year == 2026
    p, dates, gaps, ret, lag = (a[q] for a in (p, dates, gaps, ret, lag))
    n = [pct(net_steps(p, ret, fee).sum()) for fee in FEE_BPS]
    delay = net_steps(p, lag, 10)
    ci = weekly_bounds(delay, dates)
    rot, shuf = timing(p, lag, gaps)
    dd = replay(p, ret, 5, slots=1)[1]
    exposure = (p * (ret - ret.mean())).sum()
    active = delay[p != 0]
    trimmed = pct(delay.sum() - np.sort(active)[-5:].sum()) if len(active) > 5 else 0
    edge = np.mean(p[p != 0] * ret[p != 0]) * 10000 if len(active) else 0
    print(f"{name:<24} {val[0]:+7.2f}/{val[1]:+7.2f} "
          + " ".join(f"{v:+7.2f}" for v in n)
          + f"  delay10 {pct(delay.sum()):+7.2f} [{ci[0]:+.1f},{ci[1]:+.1f}]"
          + f"  n {len(active):3}  DD {dd:5.2f}  excess {pct(exposure):+7.2f}"
          + f"  delay rot/shuf10 {rot:+.2f}/{shuf:+.2f}  trim {trimmed:+.2f}  gross/trade {edge:+.1f}")


def verify():
    np.testing.assert_allclose(net_steps(np.array([1, -1, 0]), np.array([0.01, -0.02, 0.5]), 10),
                               [0.0086, 0.0186, 0])
    p = np.ones(18)
    r = np.arange(18) / 1000
    np.testing.assert_allclose(timing(p, r, np.tile([1, 3], 9)), [pct(net_steps(p, r, 10).sum())] * 2)
    year = np.repeat([2024, 2025, 2026], 25)
    p = np.tile(np.r_[np.ones(20), np.zeros(5)], 3)
    r = p * 0.02
    assert select({"perfect": p}, year, r, r) == "perfect"
    r[year == 2026] = -1
    assert select({"perfect": p}, year, r, r) == "perfect"
    bars = np.column_stack((np.arange(OPEN, CLOSE, 5), np.full((78, 5), 10.0)))
    days = {date(2024, 1, i): bars for i in range(1, 24)}
    unchanged = observed(days, "overnight")
    changed = bars.copy()
    changed[changed[:, 0] >= ENTRY["overnight"], 1:5] *= 1.2
    days[date(2024, 1, 22)] = changed
    varied = observed(days, "overnight")
    np.testing.assert_array_equal(unchanged[date(2024, 1, 22)][0], varied[date(2024, 1, 22)][0])
    _, _, _, _, labels, _ = assemble(varied, unchanged, "overnight")
    np.testing.assert_allclose(labels, [-np.log(1.2)])
    np.testing.assert_array_equal(event_rule(np.array([-1, 0.4, 0.5]), 0.5, long_only=True), [0, 0, 1])


def prehistory(folder):
    days = {}
    for symbol in ("BE", "QQQ"):
        path = data_path(folder, symbol, prehistory=True)
        with path.open("rb") as stream:
            print(f"{symbol} older CSV sha256 {file_digest(stream, 'sha256').hexdigest()}")
        days[symbol] = load_days(path)
    for mode in ENTRY:
        year, dates, gaps, x, ret, lag = assemble(observed(days["BE"], mode),
                                                 observed(days["QQQ"], mode), mode)
        # Carry the 2024-2025 selections over unchanged; do not rank rules on these years.
        position = (event_rule(x[:, -3], 1, fade=True) if mode == "intraday"
                    else event_rule(x[:, -3], 0.5, long_only=True))
        for part in (2018, 2019, 2020, None):
            mask = year == part if part is not None else np.ones_like(year, dtype=bool)
            if not mask.any():
                raise ValueError(f"Missing BE {mode} prehistory for {part}")
            p, t, g, r, late = (a[mask] for a in (position, dates, gaps, ret, lag))
            net = "/".join(f"{pct(net_steps(p, r, fee).sum()):+.2f}" for fee in FEE_BPS)
            delayed = net_steps(p, late, 10)
            lower, upper = weekly_bounds(delayed, t)
            rot, shuf = timing(p, late, g, year[mask])
            exposed = pct(np.sum(p * (late - late.mean())))
            print(f"{mode:<10} {str(part or 'pooled'):<6} {np.count_nonzero(p)}/{len(p)} trades; "
                  f"net 1/2/5/10 {net}; delay10 {pct(delayed.sum()):+.2f} [{lower:+.1f},{upper:+.1f}]; "
                  f"delay timing excess {exposed:+.2f}; delay rot/shuf10 {rot:+.2f}/{shuf:+.2f}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("data", type=Path)
    parser.add_argument("--prehistory", action="store_true", help="Replay only the frozen rules on 2018-2020")
    args = parser.parse_args()
    torch.set_num_threads(2)
    torch.use_deterministic_algorithms(True)
    verify()
    if args.prehistory:
        prehistory(args.data)
        return
    days = {s: load_days(data_path(args.data, s)) for s in SYMBOLS}
    for mode in ENTRY:
        panel = {s: observed(data, mode) for s, data in days.items()}
        rows = {s: assemble(panel[s], panel["QQQ"], mode) for s in SYMBOLS if s != "QQQ"}
        year, dates, gaps, x, ret, lag = rows["BE"]
        train_x = np.concatenate([r[3][r[0] <= 2023] for r in rows.values()])
        train_y = np.concatenate([r[4][r[0] <= 2023] for r in rows.values()])
        if not all(np.any(year == part) for part in (2024, 2025, 2026)):
            raise ValueError("Expected all three evaluation years")
        z = x[:, -3]
        choices = {"flat": np.zeros_like(year)}
        for threshold in (0.5, 1.0):
            for direction, fade in (("follow", False), ("fade", True)):
                choices[f"{direction} {threshold:g} sigma"] = event_rule(z, threshold, fade)
                choices[f"{direction} long {threshold:g} sigma"] = event_rule(z, threshold, fade, True)
        for kind in ("ridge", "kernel", "tanh MLP"):
            score = predict(kind, train_x, train_y, x)
            if not np.isfinite(score).all():
                raise ValueError(f"Non-finite {kind} score")
            for t in (20, 45):
                choices[f"{kind} {t}bps"] = np.where(np.abs(score) >= t / 10000, np.sign(score), 0)
        winner = select(choices, year, ret, lag)
        print(f"{mode}: selected {winner}; {len(train_y)} pooled train labels; "
              f"BE rows 2024/25/26: {[(year == y).sum().item() for y in (2024, 2025, 2026)]}")
        print(f"{'Policy':<24} {'val delay10':>15} {'net 1':>7} {'net 2':>7} {'net 5':>7} {'net 10':>7}")
        baselines = {"always long": np.ones_like(year), "always short": -np.ones_like(year)}
        for name, pos in (baselines | choices).items():
            diagnostics(name, pos, year, dates, gaps, ret, lag)
        if winner != "flat" and "sigma" in winner:
            print("Same frozen rule on 2026 peers, delayed 10 bps:")
            for symbol, row in rows.items():
                if symbol == "BE":
                    continue
                peer_z = row[3][:, -3]
                threshold = float(winner.split()[-2])
                p = event_rule(peer_z, threshold, winner.startswith("fade"), "long" in winner)
                mask = row[0] == 2026
                print(f"{symbol} {pct(net_steps(p[mask], row[5][mask], 10).sum()):+.2f}%")


if __name__ == "__main__":
    main()
