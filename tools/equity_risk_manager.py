"""Compare forecast-only sizing with a two-stage, distribution-aware RL manager."""

import argparse
from pathlib import Path

import numpy as np
import torch

from equity_rl import FEE_BPS, SEEDS, decisions, fit, load_panel, outcome, pct, report, statistics, verify


ACTIONS = np.array([0, 0.25, -0.25, 0.50, -0.50])
FEE = 10
GATES = (5, 10, 20)


def ridge(x, y, other, penalty):
    weights = np.linalg.solve(x.T @ x + len(x) * penalty * np.eye(x.shape[1]),
                              x.T @ (y - y.mean()))
    return x @ weights + y.mean(), other @ weights + y.mean()


def horizons(prices):
    future = np.minimum(np.arange(2, prices.shape[1] + 1), prices.shape[1] - 1)
    return np.stack((np.diff(np.log(prices), axis=1),
                     np.log(prices[:, future] / prices[:, :-1])), axis=-1)


def forecasts(x, prices, other):
    """Robust conditional location, scale and empirical residual quantiles."""
    train = x.reshape(-1, x.shape[-1])
    evaluate = other.reshape(-1, other.shape[-1])
    mean, scale = train.mean(axis=0), train.std(axis=0)
    scale[scale < 1e-8] = 1
    z, new = (np.clip((a - mean) / scale, -6, 6) for a in (train, evaluate))
    output = []
    for y in horizons(prices).reshape(-1, 2).T:
        here, there = ridge(z, np.clip(y, -0.05, 0.05), new, 0.3)
        resid = y - here
        spread, later = ridge(z, np.log(np.abs(resid) + 0.001), new, 0.3)
        err = np.clip(np.exp(spread), 0.001, 0.1)
        other_err = np.clip(np.exp(later), 0.001, 0.1)
        tails = np.quantile(resid / err, (0.1, 0.9))
        output.extend((there, there + tails[0] * other_err, there + tails[1] * other_err))
    out = np.stack(output, axis=1).reshape(*other.shape[:2], 6)
    if not np.isfinite(out).all():
        raise ValueError("Non-finite return distribution")
    return out


def context(distribution, x):
    # Only the distribution, the clock and interval length reach the manager.
    return np.concatenate((distribution, x[:, :, -6:-4]), axis=2)


def stacked_inputs(year, x, prices, be):
    train, marks = [], []
    for fold in (2022, 2023):
        old = year < fold
        held = year == fold
        if not old.any() or not held.any():
            raise ValueError(f"Missing chronological forecast fold: {fold}")
        train.append(context(forecasts(x[old], prices[old], x[held]), x[held]))
        marks.append(prices[held])
    fit_on = year <= 2023
    separate = forecasts(x[fit_on], prices[fit_on], be)
    return np.concatenate(train), np.concatenate(marks), context(separate, be)


def forecast_policy(distribution, trigger):
    # The longer prediction must agree before opening; cut size in wider forecast bands.
    point = distribution[:, :, 0]
    longer = distribution[:, :, 3]
    width = distribution[:, :, 2] - distribution[:, :, 1]
    allowed = (np.abs(point) >= trigger / 10000) & (point * longer > 0)
    return np.where(allowed, np.sign(point) * np.where(width <= 0.025, 0.5, 0.25), 0)


def validate(policies, year, prices, late):
    name, bound = "flat", 0
    for label, target in policies.items():
        pnl = []
        for part in (2024, 2025):
            v = year == part
            if np.count_nonzero(np.any(target[v] != 0, axis=1)) < 30:
                break
            pnl.extend(statistics(target[v], p[v], FEE)[0] for p in (prices, late))
        if len(pnl) == 4 and min(pnl) > bound:
            name, bound = label, min(pnl)
    return name


def paired_interval(steps):
    # Sample overlapping contiguous blocks so multi-session streaks stay together.
    daily = steps.sum(axis=1)
    length = 5
    rng = np.random.default_rng(7)
    ids = rng.integers(len(daily) - length + 1, size=(4000, (len(daily) + length - 1) // length))
    draws = daily[(ids[:, :, None] + np.arange(length)).reshape(len(ids), -1)[:, :len(daily)]]
    return pct(np.quantile(draws.sum(axis=1), (0.025, 0.975)))


def paired_manager(p, reference, price):
    gross, cost = outcome(price, p, FEE)
    baseline, base_cost = outcome(price, reference, FEE)
    delta = gross + cost - baseline - base_cost
    low, high = paired_interval(delta)
    days = (gross + cost).sum(axis=1)
    print(f"   relative wealth vs forecast-only: {pct(delta.sum()):+.2f}% [{low:+.2f}, {high:+.2f}]; "
          f"net excluding its five best days {pct(np.sort(days)[:-5].sum()):+.2f}%")


def risk_diagnostics(year, prices, late, forecast):
    realized = horizons(prices)
    # Use a BE-specific time-of-day baseline, with no outcomes from evaluation years.
    old = year <= 2023
    baseline = np.quantile(realized[old, :, 0], (0.1, 0.9), axis=0)
    bands = forecast[:, :, 1:3]
    width = bands[:, :, 1] - bands[:, :, 0]
    clock_width = np.median(width[old], axis=0)
    relative_width = width / clock_width
    low, high = np.quantile(relative_width[old], (0.25, 0.75), axis=0)
    size = np.clip(0.5 / relative_width, 0.25, 0.75)
    clock_size = size[old].mean(axis=0)

    def loss(observed, lower, upper):
        # Pinball loss jointly scores both tails, not simply a wide interval's coverage.
        l, u = observed - lower, observed - upper
        return 5000 * np.mean(np.maximum(0.1 * l, -0.9 * l) + np.maximum(0.9 * u, -0.1 * u))

    for part in (2024, 2025, 2026):
        mask = year == part
        y = realized[mask, :, 0]
        l, u = bands[mask].transpose(2, 0, 1)
        pin = loss(y, l, u)
        clock = loss(y, *baseline)
        w = relative_width[mask]
        quiet, active = np.abs(y[w <= low]), np.abs(y[w >= high])
        groups = (f"{quiet.mean() * 10000:.1f}/{active.mean() * 10000:.1f} bps"
                  if len(quiet) and len(active) else "unavailable")
        print(f"{part} one-step risk: pinball {pin:.2f} bps vs clock {clock:.2f}; "
              f"mean absolute move in narrow/wide groups {groups}")
        for sign in (1, -1):
            scaled = sign * size[mask]
            constant = sign * np.broadcast_to(clock_size, scaled.shape)
            # Equalize mean exposure for attribution only, not as a tradable control.
            matched = constant * (scaled.mean() / constant.mean())
            results = []
            for p in (scaled, constant, matched):
                gross, cost = outcome(late[mask], p, FEE)
                daily = (gross + cost).sum(axis=1)
                results.append(f"exposure {np.abs(p).mean():.1%}, daily volatility {np.expm1(daily).std():.2%}, "
                               f"net {pct(daily.sum()):+.2f}%")
            print(f"   {'long' if sign > 0 else 'short'} delayed10 inverse-width / clock-only / exposure-matched: "
                  + "; ".join(results))


def verify_forecasts():
    rng = np.random.default_rng(7)
    x = rng.normal(0, 1, size=(180, 5, 2))
    prices = 100 * np.exp(np.c_[np.zeros(len(x)), (x[:, :, 0] / 100).cumsum(axis=1)])
    predictions = forecasts(x[:150], prices[:150], x[150:])
    assert np.corrcoef(predictions[:, :, 0].ravel(), x[150:, :, 0].ravel())[0, 1] > 0.95
    assert np.all(predictions[:, :, 1] < predictions[:, :, 2])
    np.testing.assert_allclose(horizons(prices)[:, -1, 0], horizons(prices)[:, -1, 1])
    simple = np.repeat(x[:1], 180, axis=0)
    year = np.repeat([2021, 2022, 2023, 2024], 45)
    normal = stacked_inputs(year, simple, prices, simple[:1])
    mutated = prices.copy()
    mutated[year == 2022, -1] *= 5
    changed = stacked_inputs(year, simple, mutated, simple[:1])
    np.testing.assert_array_equal(normal[0][:45], changed[0][:45])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("data", type=Path)
    parser.add_argument("eth_hourly", type=Path)
    args = parser.parse_args()
    torch.set_num_threads(2)
    torch.use_deterministic_algorithms(True)
    verify()
    verify_forecasts()
    rows = load_panel(args.data, args.eth_hourly)
    year, be, prices, late = rows["BE"]
    yrs = np.concatenate([r[0] for r in rows.values()])
    x = np.concatenate([r[1] for r in rows.values()])
    px = np.concatenate([r[2] for r in rows.values()])
    tr, marks, evaluation = stacked_inputs(yrs, x, px, be)
    outcome_split = year == 2026
    if not all(np.any(year == part) for part in (2024, 2025, 2026)):
        raise ValueError("Missing BE evaluation year")
    print(f"Manager trains on {len(tr)} pooled sessions with earlier-year forecasts only; "
          f"BE 2024/25/26: {[int((year == y).sum()) for y in (2024, 2025, 2026)]}")
    flat = np.zeros_like(prices[:, :-1])
    simple = {f"forecast {t}bps": forecast_policy(evaluation, t) for t in GATES}
    trained, fixed, seeds = {}, {}, {}
    for name, multi in (("one-step manager", False), ("multi-step manager", True)):
        models = [fit(tr, marks, evaluation, seed, multi, sizes=ACTIONS, fee=FEE) for seed in SEEDS]
        if not all(np.isfinite(s).all() for s in models):
            raise ValueError(f"Non-finite manager scores: {name}")
        ensemble = np.mean(models, axis=0)
        for m in (0, 5, 10):
            trained[f"{name} {m}bps"] = decisions(ensemble, m, ACTIONS, actions=ACTIONS, fee=FEE)
        fixed[name] = decisions(ensemble, 0, ACTIONS, actions=ACTIONS, fee=FEE)
        seeds[name] = models
    eligible = {"flat": flat} | simple | trained
    selected = validate(eligible, year, prices, late)
    print(f"Selected policy: {selected}; 2026 net fees: {FEE_BPS}, 2 bps slippage per side")
    report("selected", eligible[selected], year, prices, late)
    report("half long", flat + 0.5, year, prices, late)
    report("half short", flat - 0.5, year, prices, late)
    for name, p in (simple | fixed).items():
        report(name, p, year, prices, late)
        if name in fixed:
            paired_manager(p[outcome_split], simple["forecast 10bps"][outcome_split], late[outcome_split])
            print(f"   fixed seed net5: " + "/".join(
                f"{statistics(decisions(s[outcome_split], 0, ACTIONS, actions=ACTIONS, fee=FEE), prices[outcome_split], 5)[0]:+.2f}"
                for s in seeds[name]))
    for half in (0, 1):
        values = evaluation[outcome_split, :, half * 3:half * 3 + 3]
        actual = horizons(prices[outcome_split])[:, :, half]
        hits = (actual >= values[:, :, 1]) & (actual <= values[:, :, 2])
        print(f"Horizon {half + 1}: interval coverage {hits.mean():.1%} (nominal 80%); "
              f"median width {np.median(values[:, :, 2] - values[:, :, 1]) * 10000:.1f} bps; "
              f"point RMSE {np.sqrt(np.mean(np.square(values[:, :, 0] - actual))) * 10000:.1f} versus "
              f"zero {np.sqrt(np.mean(np.square(actual))) * 10000:.1f} bps")
    risk_diagnostics(year, prices, late, evaluation)


if __name__ == "__main__":
    main()
