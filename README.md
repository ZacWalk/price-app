# price-app

[![Build](https://github.com/ZacWalk/price-app/actions/workflows/build.yml/badge.svg)](https://github.com/ZacWalk/price-app/actions/workflows/build.yml)

**price-app uses a multilayer perceptron (a small neural network) in a Deep
Q-Network (DQN) reinforcement learning (RL) agent to try to predict price
action: after each bar it decides whether to be short, flat or long.**

It is an offline research bench. Given historical OHLC data, walk-forward
experiments measure whether those decisions beat simple rules, baselines and
controls after transaction costs.

The generic input path accepts positive-price OHLC or OHLCV CSVs, with explicit
instrument, currency and session conventions. It does not require crypto trade
flow. Binance trades and klines also have a dedicated acquisition/import path.
This is position prediction, not a future-price, return-probability or live
trading service.

![Price App viewer showing price, position bands, equity and the overview strip](docs/screenshot.png)

*Synthetic bars and illustrative positions/equity, not investment results.*

- [Design](docs/design.md): the implemented data, prediction and evaluation
  contracts, including limitations.
- [Using it](docs/using.md): importing bars, running and verifying
  experiments, reading their outputs and downloading Binance archives.
- [Experiments](docs/experiments.md): measured results, controls, rejected
  hypotheses and reproducible validation experiments. Not a change log.
- [MCP](docs/mcp.md): driving the viewer as an agent's MCP server.
- [Agent instructions](AGENTS.md): repository development rules.

The recorded market evidence is still limited to ETHUSDT/BTCUSDT perpetuals.
The breakout effect is thin, decaying and underwater at retail fees; on BTC
it loses even at 5 bps. Sadly, the neural network (a DQN) does not beat the
simple rule after costs. Generic input support is **not** evidence of an edge
on another market.

## Two programs

| Program | Responsibility |
|---|---|
| `cli` | Import bars, audit features, train/evaluate agents and write experiment artifacts. |
| `app` | Read-only viewing of bars, positions and equity. Never trains or writes research artifacts. |

The CLI never links libdesktop. Experiments and tests are offline;
`cli download` is the only market-data network command.

## Building and testing

### Windows

Visual Studio with the Desktop C++ workload; `dd.ps1` finds it and the CMake
and Ninja it ships. The test suites need PowerShell 7 (`pwsh`), and the
viewer's agent-session tests Python 3.9 or later.

```powershell
.\dd.ps1 build                  # Debug and Release
.\dd.ps1 test                   # build and test both configurations
.\dd.ps1 run walk --bars data\bars\EXAMPLE-15m.bin --agent breakout   # build Release, run the CLI
.\dd.ps1 app --bars data\bars\EXAMPLE-15m.bin --run runs\<id>         # build Release, open the viewer
```

Binaries land in `exe\` as `cli.exe` and `app.exe`, with a `-d` suffix for
Debug.

### Linux

GCC 13+, CMake 3.21+, Ninja, OpenSSL's and libcurl's development packages
(`libssl-dev`, `libcurl4-openssl-dev`), PowerShell 7 and Python 3, and for the
viewer libdesktop's own packages, as
[the CI workflow](.github/workflows/build.yml) installs them.
`-DPRICE_BUILD_VIEWER=OFF` builds the CLI alone, without libdesktop.

```sh
./dd test                       # build and test both configurations, offscreen
./dd run audit --bars data/bars/EXAMPLE-15m.bin
./dd app --bars data/bars/EXAMPLE-15m.bin
```

The executables stay in the build tree (`build/linux-release/cli`). The
viewer's tests run on SDL's offscreen video driver.

### The suite

`dd test` runs every suite in Debug and Release; all are offline, use
synthetic fixtures, and show no window:

| Test | What it checks |
|---|---|
| `network` | The DQN's adapter over libnncpu's mlp library: seeds, checked binary32 conversions, exact parity with the C API, checkpoints. |
| `market_contract` | Bar formats, features and metrics contracts. |
| `generic_predictor` | Generic OHLC/OHLCV import, determinism, costs and schema checks through `cli`. |
| `publication_concurrency` | Locked, atomic publication of downloads by several processes. |
| `acquisition` | `cli download` against fixture archives, and a CLI whose transport refuses every request. |
| `agents_causality` | Every agent end to end, reproduction and causality audits, exact legacy baselines, refused configurations. |
| `binance` | The Binance provider: names, schemas, checksums, stored/deflated/ZIP64 archives, unsafe members, limits. |
| `storage_parity` | SPQB against libcandledb, byte for byte. |
| `viewer_offscreen`, `viewer_inputs` | The viewer offscreen: diagnostics, alignment of a run's rows, non-finite prices. |
| `viewer_agent`, `viewer_mcp` | The viewer's agent session: libdesktop's smoke test, and its chart tools ([docs/mcp.md](docs/mcp.md)). |

`ctest --preset debug -L price` reruns them without building (`release`,
`linux-debug` or `linux-release` for the others). `.\dd.ps1 fmt` formats `src`
and `tests` with clang-format.

## Using it

[docs/using.md](docs/using.md) shows how to run the CLI and the viewer: generic
OHLC/OHLCV input and its conventions, costs, outputs and limitations, and
Binance acquisition and reproduction.

## Dependencies

The pins are in [cmake/dd-dependencies.json](cmake/dd-dependencies.json):
full commits for the libraries, an HTTPS archive and its SHA-256 for zlib.
CMake fetches each at configure time and builds it with the project. Where a
library's checkout sits beside this one (`../libnncpu` and so on), that
checkout is built instead (`DD_SIBLINGS`, on by default); configure with
`-DDD_SIBLINGS=OFF` to build the pins, as CI and a fresh clone do, and for runs
meant as a record.

| Dependency | Linked into | Purpose | Licence |
|---|---|---|---|
| [libnncpu](https://github.com/ZacWalk/libnncpu)'s mlp library | CLI | Multilayer-perceptron math for the DQN agent: scalar binary32 kernels, Adam and checkpoints. | MIT |
| [libfindata](https://github.com/ZacWalk/libfindata) | CLI | Neutral C transport (WinHTTP, or libcurl on Linux), JSON/CSV, exact numbers and calendar helpers used by app-owned acquisition. | MIT |
| [libcandledb](https://github.com/ZacWalk/libcandledb) | Storage benchmark only | Time-series store compared with SPQB bar files. | MIT |
| [libdesktop](https://github.com/ZacWalk/libdesktop) | Viewer only | Windows and Linux window, drawing, text, input, scale and agent session. | MPL-2.0 |
| [zlib](https://zlib.net) 1.4 | CLI | Inflating Binance ZIP members, and deflating the tests' archives. | Zlib |
| OpenSSL's libcrypto (Linux's own) | CLI, Linux | SHA-256 of Binance archives; Windows uses its own BCrypt. | Apache-2.0 |

Binance acquisition lives in [src/binance](src/binance) as the C11
`binance_acquisition` target, linked by `cli download`, never the viewer
([design](docs/design.md#23-binance-data)).

Operating-system libraries: the Windows CLI links WinHTTP (through libfindata)
and BCrypt (SHA-256, and libnncpu's seed entropy), and the storage benchmark
PSAPI; the viewer links what libdesktop requires.

## CI and repository layout

[The workflow](.github/workflows/build.yml) runs `.\dd.ps1 test` on Windows and
`./dd test` on Ubuntu. CI needs no repository secrets: every dependency is
public and fetched at its pinned commit or archive hash, so pull requests from
forks run the same checks. Do not use `pull_request_target`.

`src/` contains the predictor and viewer, `tests/` contains offline validation,
and `cmake/` contains the dependency pins and recipes. `build/`, `exe/`,
`data/`, `runs/` and `tmp/` are ignored artifacts. Only source and
documentation belong in commits.

## Licence

price-app is released under the [MIT License](LICENSE). External dependencies
and market data are covered in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
The viewer includes [libdesktop](https://github.com/ZacWalk/libdesktop), which
is licensed under the Mozilla Public License 2.0: anyone distributing the
viewer must tell its recipients where to get libdesktop's source code,
including any changes made to it. The CLI does not include it.
