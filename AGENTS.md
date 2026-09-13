# AGENTS.md

Instructions for agents working in price-app. [README.md](README.md) covers
what it is, building and testing; [docs/using.md](docs/using.md) running the CLI
and the viewer; [docs/design.md](docs/design.md) the implemented contracts;
[docs/experiments.md](docs/experiments.md) the measured evidence;
[docs/mcp.md](docs/mcp.md) the viewer's agent session.

## Contracts and evidence

Read [docs/design.md](docs/design.md) before changing code. It describes the
implemented position predictor, data formats, causality and evaluation rules.
When code and design disagree, fix the code or explicitly agree a contract
change; do not silently diverge.

Read [docs/experiments.md](docs/experiments.md) before proposing an improvement.
It records datasets, controls, cost sensitivity, rejected hypotheses and
engineering measurements. Add measured outcomes, including negative ones.
Keep it an experiment record, not an implementation or dependency change log.
Other Markdown describes the current system, not the steps used to build it.

## Data and prediction

- The output is a target position: short, flat or long. Do not describe it as
  a price forecast, calibrated probability or live trading system.
- Generic input is an explicitly declared OHLC/OHLCV CSV, stored as SPQB v2.
  Preserve source, currency, calendar, price basis, optional-volume availability
  and per-bar session IDs. Never invent flow, trade counts or bars in gaps.
- A calendar label is not a built-in exchange calendar. Supplied session IDs
  carry the producer's session/DST/holiday decisions. Reject malformed data;
  do not silently reinterpret timestamp units, skip bad rows or fill prices.
- Generic data uses the versioned eleven-column `ohlc-v1` feature profile.
  SPQB v1 retains the twenty-column Binance reproduction profile. Bind agents
  by feature name, not magic column offsets.
- Never automatically rewrite old bars, runs or checkpoints. Schema and
  numerical changes require explicit contracts and verification checks.

## Causality and experiments

1. Features and decisions use only information available at the decision close.
   The realised return/reward is observed after the next close, never supplied
   as an input. Streaming indicators own state, not an indexable future series.
2. No centred windows or whole-file normalisation. Keep preprocessing causal.
   Run `cli audit` on both profiles after touching feature computation.
3. Seed from configuration using `rng` in `src/common.h`. Never use
   `std::random_device` or standard distributions for reproducible experiments.
4. Report costs and sensitivity at 1, 2, 5 and 10 bps, not gross returns alone.
   Generic rewards include terminal liquidation costs. Funding, borrow and
   other unsupported market economics must remain explicit limitations.
5. Keep constants, rules, shuffled returns and the rotated timing control.
   For generic data, shuffling matches elapsed durations; the timing control
   counter-rotates returns against unchanged positions/costs. Do not manufacture
   returns across pooled fold boundaries or claim unmodelled carrying costs
   are matched.
6. Select parameters on chronological validation windows, never the test table.
   Match calendar spans when comparing intervals or instruments. Record the
   feature, data, timing and cost contracts with every result.
7. Statistical significance is not an economic edge. Pattern claims need the
   persistence/cost screen (`PAYS`), not just a t-statistic. A degenerate null is
   `UNTESTED`; a study without the required data is unavailable.
8. Earn complexity: constants, rules, tabular Q, then DQN. The recorded DQN has
   not beaten the rule rung after costs. Negative results are expected.

## Layout

| Path | What it holds |
|---|---|
| `src/cli.cpp`, `src/download.cpp`, `src/publication.cpp` | `cli`: commands, Binance downloads and their locked publication. |
| `src/bars.*`, `src/features.*`, `src/env.*`, `src/agents.*`, `src/experiment.*`, `src/metrics.*`, `src/patterns.*`, `src/run.*`, `src/common.*` | `price_core`: bars, features, environment, agents, experiments, metrics, pattern studies and run artifacts. |
| `src/mlp_adapter.*` | `price_network`: the DQN's checked binary32 adapter over libnncpu's mlp library. |
| `src/binance/` | `binance_acquisition`: the C11 Binance provider and its ZIP reader. |
| `src/app.cpp` | `app`: the viewer, a `ui::shell` application, and its agent session's tools. |
| `tests/` | The C, C++, PowerShell and Python suites, the storage benchmark and the Binance fixtures. |
| `cmake/` | The pins (`dd-dependencies.json`), the shared `dependencies.cmake` and the zlib recipe. |

## Architecture and dependencies

`cli` imports, trains, evaluates and writes. `app` only reads and draws.
Never put training or file writing in the viewer, or drawing/libdesktop in the
CLI. In `src/app.cpp`, use libdesktop - its window, input, drawing and agent
host - never system headers or calls.

The pins are full revisions in
[cmake/dd-dependencies.json](cmake/dd-dependencies.json): libnncpu's mlp
library owns neural math; libfindata owns neutral transport/JSON/CSV/date
utilities; libcandledb is a storage benchmark dependency; libdesktop is
viewer-only; zlib, an HTTPS archive pinned by SHA-256, inflates Binance
archives. Each library's sibling checkout is built in place of its pin
(`DD_SIBLINGS`); a green local build says nothing about the pin, which CI and a
fresh clone build. The storage benchmark is SPQB v1-only: never discard v2
metadata to force parity. Do not copy shared-library math, HTTP, parsing or
storage implementations into the application.

Binance acquisition is application-owned C11 in `src/binance`, built once as
`binance_acquisition` and used by `cli download`. Keep its `fg_` contracts and
`tests/binance_tests.c` regression suite, and use only public libfindata
headers. SHA-256 verification (BCrypt on Windows, OpenSSL's libcrypto on Linux)
precedes any ZIP parsing; the ZIP reader then requires the end record, central
directory, local header and any data descriptor to agree, and the inflated
bytes to match their size and CRC. Retain archive/row limits, exact
timestamps/decimals and spot/UM/CM semantics. There is no checksum bypass or
silent fallback.

UI rules: the window, its menus, input, scale and drawing are libdesktop's
`ui::shell`'s. The chart (`price_chart`) is the content element, which the
shell's tree owns; it reads the model the application owns by reference, and
the application reaches it through `chart()` as it uses it, never keeping a
pointer. Its pointer gestures are a `ui::controller` it makes for the hit test;
command callbacks go through the application's `platform::ui_scope`. The agent
session's tools (`chart_series`, `chart_bars`, `chart_view`) read or move the
view only; documented in [docs/mcp.md](docs/mcp.md).

## Verifying a change

```powershell
.\dd.ps1 test           # Debug and Release, every suite, offline and headless
.\dd.ps1 test-debug -L price
```

On Linux, `./dd test`. Read the test output, not just the exit code. Every
first-party target builds with zero warnings: `/W4` with MSVC and
`-Wall -Wextra` with GCC, in Debug and Release. zlib, fetched third-party code,
keeps its own level.

Static analysis, from `C:\code\apps` with a Debug build present:

```powershell
pwsh -NoProfile -File tools\analyze.ps1 -Project price-app -ClangTidy "C:\Program Files\Microsoft Visual Studio\18\Enterprise\VC\Tools\Llvm\x64\bin\clang-tidy.exe"
pwsh -NoProfile -File tools\analyze.ps1 -Project price-app -Tidy -ClangTidy "C:\Program Files\Microsoft Visual Studio\18\Enterprise\VC\Tools\Llvm\x64\bin\clang-tidy.exe"
```

Both report 0 diagnostics; a genuine false positive takes a narrow
`// NOLINT(<check>)` with its reason. `.csa.psd1` names what they analyse.

**Do not launch a desktop viewer to validate a change.** The suites paint it
offscreen (`--offscreen`) and drive it as an agent does, out of sight.

Tests use project-local build/test artifacts or a temporary folder of their own,
never persistent `data/` or `runs/`, and never the network. The repository and
every dependency are public: CI uses no secrets, and pull requests from forks
run the same checks. Never add secrets or `pull_request_target` to CI.

A check must be seen to fail: inject a controlled fault, rebuild, observe the
intended failure, restore it and rerun. Keep exact legacy agent regression
gates and generic determinism/cost/schema checks. After extraction, inspect
call sites and confirm replaced logic is gone; a green build alone is not
proof that the new path is used.

## Style and scope

- C++23 for C++, C11 for `src/binance`; `snake_case`. `.clang-format` is the
  layout - tabs, Allman braces, 120 columns - and `.\dd.ps1 fmt` applies it to
  `src` and `tests`; Visual Studio installs clang-format in
  `VC\Tools\Llvm\x64\bin`. `.clang-tidy` names the checks the code is kept
  clean against.
- Windows keeps the `/MD` (`/MDd`) CRT, `/fp:precise` and Release
  `/arch:AVX2`; GCC keeps `-ffp-contract=off -fno-fast-math`.
- Use RAII and flat `std::vector` storage. No new owning raw pointers.
- Features, rewards, replay and metrics stay binary64. The DQN alone uses
  checked binary32 I/O through the mlp library and records its numerical
  contract.
- Keep comments short and limited to non-obvious reasoning.
- Return a code and stderr message at the CLI boundary; do not hide failures
  behind default values or successful-looking output.
- Paths come from arguments and are relative to the working directory, not
  hard-coded machine paths.
- Never commit `build/`, `exe/`, `.vs/`, `data/`, `runs/` or `tmp/`.
