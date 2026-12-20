"""Offline weekly credit-spread experiment using historical QQQ quote snapshots."""

import argparse
from collections import defaultdict
from datetime import date, timedelta
from hashlib import file_digest, sha256
from pathlib import Path
from typing import NamedTuple

import duckdb
import numpy as np


WIDTH = 5
MIN_CREDIT = 0.10
FEE_PER_LEG = 0.65
RISK_UNIT = WIDTH * 100 / 50_000
MIN_LOTS_SHOWN = 2
EXTRA = (0, 0.03, 0.06)


class Quote(NamedTuple):
    strike: float
    bid: float
    ask: float
    bid_size: int
    ask_size: int
    iv: float
    delta: float
    gamma: float
    theta: float


class Week(NamedTuple):
    day: date
    signal: np.ndarray
    held: np.ndarray | None
    entry: float | None
    early: float | None
    final: float | None


def legs(chain, day, spot):
    expiries = sorted({e for e, _, _ in chain if 21 <= (e - day).days <= 35},
                      key=lambda e: (abs((e - day).days - 28), e))
    for expiry in expiries:
        selected = []
        for right, sign in (("put", -1), ("call", 1)):
            pairs = [(k, chain[expiry, right, k + sign * WIDTH])
                     for e, r, k in chain
                     if e == expiry and r == right and sign * (k - spot) > 0
                     and 0.10 <= sign * chain[e, r, k].delta <= 0.30
                     and (expiry, right, k + sign * WIDTH) in chain]
            if not pairs:
                break
            k, wing = min(pairs, key=lambda p: (abs(abs(chain[expiry, right, p[0]].delta) - 0.20), p[0]))
            selected.extend(((expiry, right, k), (expiry, right, wing.strike)))
        if len(selected) == 4:
            return selected
    return None


def marketable(chain, keys, opening):
    if any(k not in chain for k in keys):
        return None
    result = 0
    for i, key in enumerate(keys):
        q = chain[key]
        sell = (i % 2 == 0) == opening
        if (q.bid_size if sell else q.ask_size) < MIN_LOTS_SHOWN:
            return None
        result += q.bid if sell else -q.ask
    return result if opening else -result


def half_spread(chain, keys):
    return 0.5 * sum(chain[k].ask - chain[k].bid for k in keys)


def feature_row(chain, keys, day, spot, rv, recent, trend, opened, debit):
    expiry, _, _ = keys[0]
    dte = (expiry - day).days
    quotes = [chain[key] for key in keys]
    at_money = {}
    for (e, r, k), q in chain.items():
        if e == expiry or 42 <= (e - day).days <= 63:
            distance = abs(k - spot)
            if distance < at_money.get((e, r), (np.inf, 0))[0]:
                at_money[e, r] = (distance, q.iv)
    tenors = [(e, (at_money[e, "put"][1] + at_money[e, "call"][1]) / 2)
              for e, r in at_money if r == "put" and (e, "call") in at_money]
    atm = next((v for e, v in tenors if e == expiry), None)
    longer = min(((abs((e - day).days - 50), e, v) for e, v in tenors if e != expiry), default=None)
    if atm is None or longer is None:
        return None
    signs = np.array([-1, 1, -1, 1])
    return np.array([rv, recent, trend, dte / 30, (spot - keys[0][2]) / spot, (keys[2][2] - spot) / spot,
                     atm, atm - rv, longer[2] - atm, quotes[0].iv - quotes[2].iv,
                     sum(q.ask - q.bid for q in quotes) / WIDTH, opened / WIDTH, debit / WIDTH,
                     signs @ [q.delta for q in quotes], spot * (signs @ [q.gamma for q in quotes]),
                     (signs @ [q.theta for q in quotes]) / WIDTH])


def load(folder):
    files = [folder / "underlying_prices.parquet", *(folder / f"options_{year}.parquet" for year in range(2016, 2026))]
    hashes = sha256()
    for path in files:
        with path.open("rb") as src:
            hashes.update(f"{path.name} {file_digest(src, 'sha256').hexdigest()}\n".encode("ascii"))
    print(f"Input manifest SHA-256: {hashes.hexdigest()}")
    with duckdb.connect(config={"threads": "2"}) as conn:
        rows = conn.read_parquet(str(files[0])).filter("symbol = 'QQQ'").project("date::DATE AS day, close").order("day")
        underlying = rows.fetchall()
        dates, price = zip(*underlying)
        price = np.array(price)
        if len(set(dates)) != len(dates) or np.any(~np.isfinite(price)) or np.any(price <= 0):
            raise ValueError("Expected one finite positive QQQ close per session")
        day_index = {d: i for i, d in enumerate(dates)}
        returns = np.diff(np.log(price), prepend=np.log(price[0]))
        markets = {d: (price[i], returns[i - 19:i + 1].std() * np.sqrt(252),
                       returns[i - 4:i + 1].sum(), returns[i - 19:i + 1].sum())
                   for i, d in enumerate(dates) if i >= 20}
        week_count, with_chain = defaultdict(int), defaultdict(int)
        attribution = defaultdict(list)
        output = []
        for path in files[1:]:
            year = int(path.stem[-4:])
            mondays = [d for d in dates if d.year == year and d.weekday() == 0
                       and (d + timedelta(days=4)).year == year
                       and all(d + timedelta(days=i) in day_index for i in range(1, 5))]
            week_count[year] = len(mondays)
            needed = [d + timedelta(days=i) for d in mondays for i in (0, 1, 2, 3)]
            conn.execute("""
                SELECT date::DATE, expiration::DATE, type, strike, bid, ask, bid_size, ask_size,
                       implied_volatility, delta, gamma, theta
                FROM read_parquet(?)
                WHERE symbol = 'QQQ' AND regexp_full_match(contract_id, 'QQQ[0-9]{6}[PC][0-9]{8}')
                  AND date::DATE IN (SELECT unnest(?::DATE[])) AND expiration::DATE - date::DATE BETWEEN 17 AND 63
                  AND strike > 0 AND bid > 0 AND ask >= bid AND isfinite(ask)
                  AND bid_size >= 0 AND ask_size >= 0 AND implied_volatility BETWEEN 0.01 AND 3
                  AND delta BETWEEN -1 AND 1 AND isfinite(gamma) AND isfinite(theta)
                ORDER BY date, expiration, type, strike
                """, [str(path), needed])
            chains = defaultdict(dict)
            while batch := conn.fetchmany(20000):
                for d, e, r, *row in batch:
                    key = (e, r, row[0])
                    if key in chains[d]:
                        raise ValueError(f"Ambiguous contract for {d}, {key}")
                    chains[d][key] = Quote(*row)
            for day in mondays:
                nxt, wed, thu = (day + timedelta(days=i) for i in (1, 2, 3))
                a, b = chains[day], chains[nxt]
                keys = legs(a, day, markets[day][0])
                if not keys:
                    continue
                credit = marketable(a, keys, opening=True)
                if credit is None or not MIN_CREDIT <= credit < WIDTH:
                    continue
                x = feature_row(a, keys, day, *markets[day], credit, 0)
                if x is None:
                    continue
                with_chain[year] += 1
                entry = marketable(b, keys, opening=True)
                if entry is None or not MIN_CREDIT <= entry < WIDTH:
                    output.append(Week(day, x, None, None, None, None))
                    continue
                marked = marketable(b, keys, opening=False)
                held = feature_row(b, keys, nxt, *markets[nxt], entry, marked) if marked is not None else None
                early = marketable(chains[wed], keys, opening=False)
                final = marketable(chains[thu], keys, opening=False)
                output.append(Week(day, x, held, entry, early, final))
                for name, debit, quotes in (("Wed", early, chains[wed]), ("Thu", final, chains[thu])):
                    if debit is not None:
                        crossing = half_spread(b, keys) + half_spread(quotes, keys)
                        attribution[year, name].append((entry - debit + crossing, crossing))
        for year in week_count:
            print(f"{year}: {with_chain[year]}/{week_count[year]} eligible Mondays; "
                  f"{sum(w.entry is not None for w in output if w.day.year == year)} filled, "
                  f"{sum(w.entry is not None and w.final is None for w in output if w.day.year == year)} missing forced exits")
        return output, week_count, attribution


def payoff(w, lots, early, extra=0):
    if not lots or w.entry is None or w.entry - 4 * extra < MIN_CREDIT:
        return 0.0
    debit = w.early if early and w.early is not None else w.final
    if debit is None:
        debit = WIDTH  # Worst expiry payoff reserve; not evidence of a fill.
    return lots * (w.entry - debit - 8 * (extra + FEE_PER_LEG / 100)) / WIDTH


def utility(pnl):
    return pnl - 0.5 * min(pnl, 0) ** 2


def ridge(x, y):
    if len(x) < 30:
        raise ValueError(f"Too few observations to fit: {len(x)}")
    x, y = np.stack(x), np.asarray(y)
    mean, scale = x.mean(axis=0), x.std(axis=0)
    scale[scale < 1e-8] = 1
    z = np.clip((x - mean) / scale, -4, 4)
    beta = np.linalg.solve(z.T @ z + 0.30 * len(x) * np.eye(z.shape[1]), z.T @ (y - y.mean(axis=0)))
    center = y.mean(axis=0)
    return lambda a: np.clip((a - mean) / scale, -4, 4) @ beta + center


def model(weeks, feature_count, adaptive):
    def fit_exit(history):
        states = [w for w in history if w.held is not None]
        return ridge([w.held[:feature_count] for w in states],
                     [[utility(payoff(w, size, True)) - utility(payoff(w, size, False)) for size in (1, 2)]
                      for w in states])

    def exit_early(w, size, fitted):
        return adaptive and w.held is not None and fitted(w.held[:feature_count])[size - 1] > 0

    x, y = [], []
    for fold in range(2018, 2023):
        fitted = fit_exit([w for w in weeks if w.day.year < fold]) if adaptive else None
        for w in weeks:
            if w.day.year == fold:
                x.append(w.signal[:feature_count])
                y.append([utility(payoff(w, size, exit_early(w, size, fitted))) for size in (1, 2)])
    entry = ridge(x, y)
    exit_fit = fit_exit(weeks) if adaptive else None

    def policy(w):
        size = int(np.argmax(np.r_[0, entry(w.signal[:feature_count])]))
        return size, bool(size and exit_early(w, size, exit_fit))

    return policy


def evaluate(weeks, choices, extra=0):
    cash = np.array([payoff(w, size, early, extra) for w, (size, early) in zip(weeks, choices)])
    traded = sum(w.entry is not None and w.entry - 4 * extra >= MIN_CREDIT and size > 0
                 for w, (size, _) in zip(weeks, choices))
    return cash, traded


def report(name, weeks, choices):
    cash, n = evaluate(weeks, choices)
    equity = np.r_[0, cash.cumsum() * RISK_UNIT]
    net = [evaluate(weeks, choices, extra)[0].sum() * RISK_UNIT for extra in EXTRA]
    early = sum(w.entry is not None and w.early is not None and size > 0 and e for w, (size, e) in zip(weeks, choices))
    lots = sum(size for w, (size, _) in zip(weeks, choices) if w.entry is not None)
    print(f"{name:<24} {net[0]:+7.2%} {net[1]:+7.2%} {net[2]:+7.2%} "
          f"trades {n:3d} lots {lots:3d} early {early:3d} "
          f"DD {-(equity - np.maximum.accumulate(equity)).min():.2%} worst {cash.min() * RISK_UNIT:+.2%}")
    return cash


def compare(years, test, choices, baseline):
    rng = np.random.default_rng(7)
    overlapping = []
    rotated, shuffled = [], []
    indices = [np.array([i for i, w in enumerate(test) if w.day.year == year]) for year in years]
    for ids in indices:
        weeks = [test[i] for i in ids]
        actual = evaluate(weeks, [choices[i] for i in ids])[0]
        other = evaluate(weeks, [baseline[i] for i in ids])[0]
        delta = actual - other
        starts = rng.integers(len(delta) - 3, size=(4000, (len(delta) + 3) // 4))
        draws = (starts[:, :, None] + np.arange(4)).reshape(len(starts), -1)[:, :len(delta)]
        overlapping.append(delta[draws].sum(axis=1))
    for k in range(1, 9):
        control = [np.concatenate([np.roll(ids, len(ids) * k // 9) for ids in indices]),
                   np.concatenate([rng.permutation(ids) for ids in indices])]
        for stats, ids in zip((rotated, shuffled), control):
            stats.append(evaluate(test, [choices[i] for i in ids])[0].sum() * RISK_UNIT)
    low, high = np.quantile(np.sum(overlapping, axis=0) * RISK_UNIT, [0.025, 0.975])
    delta = (evaluate(test, choices)[0] - evaluate(test, baseline)[0]).sum() * RISK_UNIT
    timing = (f"timing median rotated/shuffled {np.median(rotated):+.2%}/{np.median(shuffled):+.2%}"
              if len(set(choices)) > 1 else "timing UNTESTED (constant action)")
    print(f"   {timing}; net difference vs always 2 / Thu {delta:+.2%} "
          f"(95% paired blocks {low:+.2%} to {high:+.2%})")


def report_execution(attribution):
    print("2024-25 fixed-schedule execution attribution (both snapshots present only, dollars per condor):")
    for exit_day in ("Wed", "Thu"):
        pairs = [p for year in (2024, 2025) for p in attribution[year, exit_day]]
        if not pairs:
            raise ValueError(f"No paired quote snapshots for {exit_day}")
        midpoint, crossing = 100 * np.mean(pairs, axis=0)
        fees = 8 * FEE_PER_LEG
        print(f"   {exit_day}: {len(pairs)} trades, midpoint {midpoint:+.2f}, SPREAD -{crossing:.2f}, "
              f"fees -{fees:.2f}, net {midpoint - crossing - fees:+.2f}")


def verify():
    state = Week(date(2025, 1, 6), np.zeros(16), None, 1.25, 0.75, 2.25)
    np.testing.assert_allclose(payoff(state, 2, True), 2 * (0.50 - 0.052) / 5)
    np.testing.assert_allclose(payoff(state._replace(early=None), 1, True), (-1 - 0.052) / 5)
    np.testing.assert_allclose(payoff(state._replace(final=None), 1, False), (1.25 - 5 - 0.052) / 5)
    assert payoff(state._replace(entry=0.20), 1, True, 0.03) == 0
    key = (date(2025, 1, 31), "call", 100)
    other = (key[0], "call", 105)
    chain = {key: Quote(100, 2, 2.4, 2, 2, .2, .20, .01, -.05),
             other: Quote(105, .5, .8, 2, 2, .2, .10, .01, -.05)}
    np.testing.assert_allclose([marketable(chain, [key, other], opening=o) for o in (True, False)], [1.2, 1.9])
    np.testing.assert_allclose(half_spread(chain, [key, other]), 0.35)
    assert marketable({**chain, key: chain[key]._replace(bid_size=1)}, [key, other], True) is None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("data", type=Path)
    args = parser.parse_args()
    verify()
    rows, weeks_by_year, attribution = load(args.data)
    train = [w for w in rows if w.day.year <= 2022]
    val = [w for w in rows if w.day.year == 2023]
    test = [w for w in rows if w.day.year >= 2024]
    if not val or not test:
        raise ValueError("Missing validation or test episodes")
    policies = {"flat": lambda w: (0, False), "always 1 / Thu": lambda w: (1, False),
                "always 2 / Wed": lambda w: (2, True), "always 2 / Thu": lambda w: (2, False),
                "IV > realized / Thu": lambda w: (2 * (w.signal[7] > 0), False),
                "underlying-only agent": model(train, 3, True), "options entry only": model(train, 16, False),
                "options entry + exit": model(train, 16, True)}
    chosen, score = "flat", 0
    print("2023 validation: natural / +$0.03 / +$0.06 per leg per side")
    for name, policy in policies.items():
        choices = [policy(w) for w in val]
        natural = report(name, val, choices)
        stress, n = evaluate(val, choices, EXTRA[1])
        if n >= 10 and natural.sum() > 0 and stress.sum() > score:
            chosen, score = name, stress.sum()
    print(f"Validation selected {chosen}; test results are fixed, not retuned")
    choices = {name: [policy(w) for w in test] for name, policy in policies.items()}
    for year in (2024, 2025, None):
        ids = [i for i, w in enumerate(test) if year is None or w.day.year == year]
        days = [test[i] for i in ids]
        print(f"{year or '2024-25'}: {len(days)} eligible of {sum(weeks_by_year[y] for y in (2024, 2025) if year in (None, y))} full weeks")
        for name, pick in choices.items():
            report(name, days, [pick[i] for i in ids])
    for name in ("options entry only", "options entry + exit"):
        print(f"{name}: 2024-25 controls")
        compare((2024, 2025), test, choices[name], choices["always 2 / Thu"])
    report_execution(attribution)


if __name__ == "__main__":
    main()
