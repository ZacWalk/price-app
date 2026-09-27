# price-app

price-app is a C17 historical-price research suite for Windows x64 and Linux, prefix `pa_`: the `cli` trainer,
experiment viewer `app`, and read-only account and research viewer `alpaca`. Follow [dd's docs](../dd/README.md).

## Commands

Run from the repository root: `.\dd.ps1 <command>` on Windows, `./dd <command>` on Linux.

| Task | Command |
| --- | --- |
| Build Debug and Release | `.\dd.ps1 build` (`debug` or `release` for one) |
| Test, headless | `.\dd.ps1 test-debug` (`test-release`, `test` for both); later arguments go to `ctest` |
| One CTest test | `.\dd.ps1 test-debug -R agents_causality`; `-L alpaca` runs the Alpaca viewer's four |
| One case | `build\debug\price_tests.exe --data tests\fixtures\binance market.next_open` (`--list` names them all) |
| Sanitizers | `.\dd.ps1 asan` (AddressSanitizer, with fatal UBSan on Linux) |
| Format | `.\dd.ps1 fmt` (`src` and `tests`) |
| Run the experiment CLI | `.\dd.ps1 train <command> [options]` (alias `run`); `.\dd.ps1 train help` lists them |
| Open the experiment viewer | `.\dd.ps1 view --model <file.alpha> --data <file.csv> --simulate` (alias `app`) |
| Open the Alpaca viewer | `.\dd.ps1 alpaca` (`--demo` needs no keys; `--live`, `--env <file>`, `--symbol <ticker>`) |
| Check the keys | `.\dd.ps1 alpaca --check-providers` (or `--check-account`): a console report, no window |
| Delete the build trees | `.\dd.ps1 clean` |
| Load MSVC into this shell | `.\dd.ps1 env` (Windows only) |

Both viewers render on the CPU; `-gpu` selects a GPU. On Linux the presets are `linux-*`, the C runner is
`build/linux-debug/price_tests`, and the programs stay in the build tree; on Windows they are `exe\cli.exe`,
`exe\app.exe` and `exe\alpaca.exe` (`-d` for Debug). The test drivers need PowerShell 7 (`pwsh`); `viewer_mcp` runs
where CMake finds Python 3.9 or later. CI runs `test-release` on Windows and Linux.

## Layout

- `cli.c` and `app.c` link `price_core`; `alpaca_app.c` uses `alpaca.c` and `common.c`, not the trainer.
- `src/*_win.c` and `src/*_posix.c` fence system calls for hashing and publication locks.
- `price_tests` runs `price-app-{market,network,binance}`; PowerShell drivers and `test_mcp_session.py` cover the CLI
  and viewer. `tests/no_network_transport.c` refuses requests rather than falling back to live input.
- `tools/` holds standalone studies and the icon generator. `DD_SIBLINGS` normally builds sibling checkouts.

## Rules

- **Causality**: the decision at bar t reads nothing after t's close, and earns the t to t+1 return (`env.h`);
  indicators stream and never index forwards (`features.h`). After a feature change, `cli audit` must pass on both
  profiles; `agents_causality` and `generic_predictor` run it.
- **Randomness**: every draw comes from `pa_rng` (`common.h`) seeded from the configuration; never `rand`, the clock or
  system entropy.
- **Evidence**: keep baselines, costs, shuffled/rotated controls and the all-seed headline; tune on `--valid` only,
  whose windows never overlap a test (`pa_make_folds`). Record the plan before scoring, and score an unseen period once.
  Report net returns ([experiments.md](docs/experiments.md#recording-protocol)).
- **Publication**: only a download with `--force` may replace its destination, through `pa_publish_download`.
- **Verify before parsing**: `pa_binance_download` (`binance.c`) checks the archive against its `.CHECKSUM` before
  reading the ZIP. `cli download` refuses any option it does not know; add no bypass and no fallback.
- **The network** is reached by `cli download` and the Alpaca viewer alone, and by no test.
- **Keys** come from a local `.env` alone (`load_env` in `alpaca_app.c`), into an arena freed after each fetch; they
  never reach source, the cache, the log or an agent session. The Filings tab's SEC contact is a setting, not a key.
- **The viewer only reads**: `app.c` loads and replays, and writes no bars, runs or models. The CLI links no UI layer.
- **Numbers**: features, rewards, replay and metrics are binary64; the DQN alone runs in binary32, through the checked
  conversion in `network.c`. Keep `/fp:precise` and `-ffp-contract=off -fno-fast-math` (`price_options` in
  `CMakeLists.txt`), so a run reproduces.
- **Recorded runs**: a manifest records the pinned revisions, so a run to be reproduced is built with
  `-DDD_SIBLINGS=OFF`. `cli verify` re-runs it and compares byte for byte.
- **Threads**: the viewers post one job at a time to a strand and receive one result block; the CLI starts no thread.
- Follow dd's shared [memory, thread, view and test rules](../dd/README.md#the-documents).

## Boundaries

- **Always:** keep [docs/mcp.md](docs/mcp.md) in step with the tools in `app.c`; record an experiment that decides
  something, negative or not, in [docs/experiments.md](docs/experiments.md).
- **Ask first:** changing a format or contract: SPQB (`bars.c`), the `.alpha` header (`model.c`), a manifest key or the
  evaluation contract (`experiment.c`, read back by `cli verify`); a pin in `cmake/dd-dependencies.json`;
  `include/dd.h` or `tests/dd_test.h`, which are dd's ([dd-h.md](../dd/docs/dd-h.md#changing-it)); a new provider,
  host or credential.
- **Never:** reach the network from a test; use `tests/fixtures/binance` or `no_network_transport.c`.
- **Never:** put a key in source, a test or CI; read it from `.env`.
- **Never:** open a desktop window to check a change; use `--offscreen` and the agent tests.
- **Never:** rewrite recorded bars, runs, models or checkpoints in place; write new ones beside them.
- **Never:** commit `build/`, `exe/`, `data/` or `runs/`.

## Before finishing

1. Build: `.\dd.ps1 build`. Warnings are errors.
2. Run the affected suite or case first, then the full headless `.\dd.ps1 test`.
3. Sanitizers, which CI does not run: `.\dd.ps1 asan`, and `./dd asan` on Linux or in WSL. Then `.\dd.ps1 fmt`.
4. Run the analyzers over the Debug build: `pwsh ..\tools\analyze.ps1 -Project price-app`, then with `-Tidy`
   ([build.md](../dd/docs/build.md#analysis)); `.csa.psd1` names `src` and `tests`.
5. Report the commands you ran, what failed, and the platforms you did not check.

## Documents

| Read | When |
| --- | --- |
| [docs/design.md](docs/design.md) | before changing how the parts fit together, a format, or the evaluation contract |
| [docs/using.md](docs/using.md) | before changing a CLI command or the experiment viewer |
| [docs/experiments.md](docs/experiments.md) | before proposing a feature, an agent or a study |
| [docs/alpaca.md](docs/alpaca.md) | before changing the Alpaca viewer, its providers or its cache |
| [docs/mcp.md](docs/mcp.md) | before changing the experiment viewer's agent tools |
| [../libfindata/docs/usage.md](../libfindata/docs/usage.md) | before changing a request to SEC, FRED or the CFTC |
| [../libdesktop/docs/mcp.md](../libdesktop/docs/mcp.md) | before changing agent mode: the session, tiers and tools |
| [../dd/docs/apps.md](../dd/docs/apps.md) | before changing a view, a command or background work in a viewer |
| [../dd/docs/memory.md](../dd/docs/memory.md) | before allocating, or handing data to another thread |
| [../dd/docs/threads.md](../dd/docs/threads.md) | before posting work to the pool |
| [../dd/docs/testing.md](../dd/docs/testing.md) | before adding or changing a test |
| [../dd/docs/build.md](../dd/docs/build.md) | before changing CMake, the presets or a dependency |
