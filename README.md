# Alpha Experiments

[![Build](https://github.com/ZacWalk/price-app/actions/workflows/build.yml/badge.svg)](https://github.com/ZacWalk/price-app/actions/workflows/build.yml)

**Can a reinforcement-learning agent learn to day trade from historical prices?**
Alpha Experiments trains a C17 agent to choose long, short or flat from
completed price bars, then replays its decisions against historical data.

**What we found:** No repeatable trading edge.

- **ETHUSDT, tests spread over five years:** the agent lost money before costs,
  and after them lost more than changing position at random.
- **A change to its loss function,** planned before scoring and tested on 74
  unseen days: it still lost to random, on both ETH and BTC.
- **Bloom Energy (BE):** most of the apparent gain disappeared when fills moved
  from the decision close to the next observed open. With fees and slippage,
  the retrained agent did not beat always short.

The experiment record lists [everything we tried](docs/experiments.md#what-was-tried),
from reinforcement learning to forecasts, fixed rules and options, and
[what the evidence can bear](docs/experiments.md#what-the-evidence-can-bear).

## Four ways in

| Command | What it does |
|---|---|
| `dd train fit` | Train a Deep Q-Network from a price CSV and save a reusable `.alpha` model. |
| `dd train walk` | Run a [walk-forward experiment](docs/using.md#generic-ohlcohlcv-input): train, validate and test on separate windows, against simple rules and shuffled controls. |
| `dd view` | **Load model**, **Load data**, **Run simulation**. See entries, exits, long and short positions, and net return. Only the model is saved, not the replay. |
| `dd alpaca` | Read-only [Alpaca viewer](docs/alpaca.md): your positions, watchlists and account equity beside candle charts, company filings, economic data and hedge funds' futures positions. Try `dd alpaca --demo` without credentials. |

On Windows, use `.\dd.ps1` in place of `dd`; on Linux, use `./dd`.
For a canonical BE one-minute CSV with `XNYS` session IDs:

```powershell
$data = 'data\be-1m.csv'
.\dd.ps1 train fit --in $data --out data\models\be.alpha --symbol BE --interval 1m `
    --calendar XNYS --currency USD --seed 7 --cost-bps 5 --slippage-bps 2
.\dd.ps1 view --model data\models\be.alpha --data $data --simulate
```

By default Train uses the first 80% of the rows and View replays after
the saved cutoff. Change the symbol, interval and calendar to match your CSV.
Train and View never use your Alpaca account or place orders.

![View showing synthetic candles, model positions and net log return](docs/screenshot.png)

*Synthetic data with a crossover rule, not trading results.*

## Guides

[Train and View](docs/using.md) · [C implementation and simulation contract](docs/design.md) ·
[Alpaca setup and controls](docs/alpaca.md) · [MCP](docs/mcp.md)

## Building and testing

Run `dd build` or `dd test` for Debug and Release. Tests run headless and
offline. Windows needs Visual Studio with its Desktop C++ workload; Linux
needs GCC 13+, CMake 3.21+, Ninja and the development libraries listed in
the [CI workflow](.github/workflows/build.yml). The suites also use
PowerShell 7 and Python 3.9+. Windows builds output to `exe\`; Linux keeps
the executables in `build/`.

Checkouts of libdesktop, libnncpu, libfindata and libcandledb beside this one
are built in place of their [pins](cmake/dd-dependencies.json) (`DD_SIBLINGS`).
A clone on its own, as in CI, builds the pins.

[MIT License](LICENSE) · [Third-party notices and source links](THIRD_PARTY_NOTICES.md) ·
[Development instructions](AGENTS.md)
