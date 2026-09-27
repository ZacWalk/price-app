# Experiments

price-app asks whether an agent can learn to trade from what is known at each decision, and earn more than it pays to
trade. This document records the answers measured so far, what each decided, and the protocol a new experiment
follows. Every run is held to the [evaluation contract](design.md#the-evaluation-contract); the commands are in
[using.md](using.md).

A walk's net, gross and drawdown are log returns pooled over all its test windows: a net of +0.70 multiplies the stake
by e^0.70, about 2.0, across them together. `simulate` and the equity studies report compounded percentages. Costs are
round trips; slippage is charged a side, on top of the cost.

## Conclusions

- No result here is a tradable edge. Each fails on its cost, its controls, a second asset or another period.
- Long above the previous session's high nets +0.70 on ETHUSDT at 5 bps and breaks even at 8.6 bps; on BTCUSDT it nets
  -0.50 and breaks even at 2.6 bps. An estimate of retail all-in cost, 11 to 12 bps, puts it under water on both.
  Funding takes about 8% of the ETH net.
- The crossover rule breaks even at 19.4 bps on ETH and 11.8 on BTC, but its gains rest on a few years: it loses 2023
  and 2025 on ETH, and 2024 and 2025 on BTC.
- The DQN has no signal to pay its turnover with. On ETHUSDT its ensemble nets -4.06 from a gross of -1.10, and it
  loses more than changing position at random, which nets -1.92.
- A larger Huber threshold does not rescue the DQN. It loses less, by trading less, but on 74 unseen days it loses
  before costs on both ETH and BTC, and loses more than random.
- Fill timing decides a result. A saved DQN on BE makes +33.18% filled at the decision bar's close and +1.33% at the
  next bar's open, which is why `fit` defaults to the next open.
- Volatility and activity are seasonal; direction is not. The hour and the weekday predict how far a price moves, not
  which way.
- Every Python study's validation chooses flat. Overnight continuation on BE is a candidate, not an edge.

## What was tried

Only the rows marked reinforcement learning learn by trial: an agent acts in a replayed market and learns from its
own rewards. Fitted Q-iteration learns values too, but from data in which every action's outcome is known, so it does
not explore. The rest are forecasts, regressions, rules and statistics.

| Experiment | Kind | Market | Result | Status |
| --- | --- | --- | --- | --- |
| [DQN walk](#the-dqn) | Reinforcement learning | ETHUSDT 15m, 10 folds, 3 seeds | Ensemble -4.06 at 5 bps; does not beat its controls | Reproduces |
| [Tabular Q walk](#the-dqn) | Reinforcement learning | The same | Ensemble -2.45; does not beat its controls | Reproduces |
| [DQN, larger Huber threshold](#a-larger-huber-threshold) | Reinforcement learning | ETHUSDT and BTCUSDT 15m, 74 unseen days | Fails its test: -0.54 on ETH and -0.50 on BTC, below random on both | Reproduces |
| [Saved DQN](#a-saved-policy-on-be) | Reinforcement learning | BE 1m and ETHUSDT 1m, one split, 1 seed | BE +0.93%, six trades, below always short; ETH is always short | Recorded; not re-run |
| [Binary64 DQN, switching margin, discount](#a-binary64-network) | Reinforcement learning | ETHUSDT | Gross signal, lost to turnover at every setting | Earlier revision; cannot be re-run |
| [DQN on 1m and 5m bars](#recording-protocol) | Reinforcement learning | ETHUSDT | Best of three base seeds +0.355; the others +0.12 and -0.86 | Earlier revision |
| [Five-day DQN](#a-binary64-network) | Reinforcement learning | ETHUSDT 10s, 7 folds, 5 seeds | Ensemble -0.09; no better than its shuffled control | Earlier revision |
| [equity_rl.py](#python-studies) | Fitted Q-iteration | BE 5m with ETH, 3 seeds | Validation chooses flat | Script; needs its data |
| [equity_risk_manager.py](#python-studies) | Forecast bands, then fitted Q-iteration | BE 5m with ETH, 3 seeds | Validation chooses flat | Script; needs its data |
| [be_price_action.py](#python-studies) | Supervised forecast | BE 1m | Flat; no model beats a zero forecast | Script; needs its data |
| [equity_context.py](#python-studies) | Supervised forecast | BE and five others, 5m | Flat; no model beats a zero forecast | Script; needs its data |
| [equity_events.py](#python-studies) | Event rules and forecasts | BE 5m | Fading fails; overnight continuation is a candidate | Script; needs its data |
| [qqq_option_agent.py](#python-studies) | Staged regression | QQQ weekly options | No learned policy trades; always entering loses | Script; needs its data |
| [Breakout and crossover](#the-breakout-rule-and-costs) | Fixed rules | ETHUSDT and BTCUSDT 15m | Breakout fails on BTC; crossover's gains rest on a few years | Reproduces, but for slippage and funding |
| [Patterns](#patterns), [bar width](#bar-width) | Statistics | ETHUSDT and BTCUSDT | Volatility is seasonal, direction is not | Recorded; not re-run |

*Reproduces* means that this revision, given the archives and options in this document, prints the numbers here.

## What the evidence can bear

These limits apply to every table below. Most of them flatter a strategy, so they weaken a claim of an edge more than
a finding that there is none.

- **A pooled choice looks ahead.** No validation bar is ever a test bar. But one setting chosen on validation pooled
  over every fold is chosen partly on data later than the early tests, so only a period after all of the validation
  tests the choice cleanly. The switching margin of the [binary64 network](#a-binary64-network) is weaker still: its
  validation windows lay mostly on other folds' tests.
- **The test periods are not blind.** The same 2021 to 2026 crypto windows and the same 2026 BE prices serve several
  studies, and the symbols were chosen knowing how they had moved. Only a new period can confirm a result: for ETHUSDT
  and BTCUSDT, bars after 2026-12-29, since the studies here draw on the earlier ones.
- **The shuffled control is evaluation only.** It scores the policy trained on real returns against shuffled ones; it
  does not retrain on noise. There is one shuffle a seed, so its value is itself noisy: the DQN's three grosses are
  -2.42, +0.53 and +1.35 where a perfect null would give about zero.
- **The cost curve is evaluation only.** A learner trains at the main cost, and its decisions are repriced at the
  others. An agent trained at 1 bps may trade differently.
- **Folds are not independent trials.** A learner keeps its weights from one fold to the next, and training windows
  overlap. Three seeds measure how far the initial weights matter, not how far the market does.
- **One seed is an anecdote.** The saved policies are seed 7 alone, and trade six times and once.
- **The DQN's loss is close to linear.** Rewards are scaled to basis points and the Huber loss turns linear at an
  error of 1, where the median 15m move is 16, so the network fits something nearer a median than a mean. Thresholds
  of [16 and 100](#a-larger-huber-threshold) lose too. These results reject the DQNs tried, not every DQN.
- **Shorts are approximate.** A short earns minus the log return in the C program and in the three supervised studies
  of equities, which understates its loss on a large rise. The Q-iteration studies account in wealth.

## Recording protocol

Before any test window is scored, an experiment records:

- the hypothesis, the instrument and source, the date range, the bar format and data hash, the calendar, the price
  basis, the feature profile and the DQN numerics;
- the bar interval and the calendar horizons it implies, since lookbacks count bars;
- the train, validation and test windows, the gap between them, the seeds and every parameter;
- the baselines and controls, the cost curve at 1, 2, 5 and 10 bps, and any other execution or carry assumption.

After scoring, it records each fold's behaviour and the latest period's, the attempts made, how one is chosen, and a
conclusion, including when the answer is no.

- Never tune on a test table: parameters are chosen on `--valid`, and the saved policy is the first seed's, never the
  best on test.
- A long-biased rule needs the rotated control. It keeps the rule's exposure, holding periods and costs and destroys
  only their alignment with returns, so it asks whether being long part of a rising market explains the result.
- Quote `PAYS`, not a t statistic alone ([Patterns](#patterns)).

Four results that looked like edges and are not:

| Claim | What rejects it |
| --- | --- |
| A 5m DQN ensemble nets +0.355 | It is the best of three base seeds; replications give +0.12 and -0.86. |
| Coarser bars fix the DQN | The 1m and 5m runs cover different windows: `long` makes -0.225 in one and +0.174 in the other. |
| A switching margin of 10 nets +1.53 | It is the best of a five-point sweep; replications average +0.37. |
| Momentum rises steadily across the previous day's range | The effect lies wholly in the first half of the sample, which holds the crash of 5 August 2024. |

None of them licenses searching the same test windows again.

## Data

| Sample | Size | Used by |
| --- | --- | --- |
| ETHUSDT and BTCUSDT, Binance USD-M 1m klines, 2020-01-01 to 2026-07-31 | 2,404 days, 3,461,760 bars a symbol | [Patterns](#patterns), [Bar width](#bar-width) |
| The same, 2020-01-01 to 2026-10-15 | 3,571,200 rows a symbol | [The breakout rule](#the-breakout-rule-and-costs), [the DQN](#the-dqn) |
| The same, 2020-05-27 to 2026-12-29 | 3,467,520 rows a symbol | [The Huber threshold](#a-larger-huber-threshold) |
| ETHUSDT USD-M trades, 2024-07-22 to 2024-07-26, what `cli download` fetches by default | 19,405,116 trades | [The five-day reference](#a-binary64-network) |
| BE, Alpaca SIP 1m, 2026-01-02 to 2026-12-18, extended hours included | 174,434 bars | [A saved policy on BE](#a-saved-policy-on-be) |
| BE, AAPL, MSFT, NVDA, AMD and QQQ, Alpaca SIP 5m, split-adjusted | 1,540,597 bars | [Python studies](#python-studies) |

Klines carry the trade count and taker-buy volume that the `binance-v1` profile reads. The second sample is checked
against Binance's SHA-256 sidecars and has no duplicate, missing or inconsistent row. Its data hashes are
`02d7e4649d813ad0` (ETH 1m), `9751a7b95bc4e0c5` (BTC 1m), `fbae11e44c3be301` (ETH 15m) and `5dd063aa58caf408`
(BTC 15m). The third's are `0224e43e59ddf174` (ETH 15m) and `194eb1fb396f563f` (BTC 15m). All four 15m files pass the
audit's eight probes.

Klines stand in for trades because they agree with them. Over the 132,480 bars of one quarter, time, OHLC and the
filled flag are bit-identical; base, quote and buy volume differ by a median relative 3e-15, and materially on 4, 38
and 4 bars; trade counts differ on 12 bars, where trades fall exactly on a minute boundary. 92 days of ETH trades take
15.5 GB against about 5 MB of 1m klines, and the whole ETH and BTC kline sample is about 740 MB of CSV. The check
covers Binance's two paths, not any other provider.

## Patterns

`cli patterns` groups bars by the hour, the weekday, the distance to the previous day's high, low and close and the
position in its range, and on Binance data by activity surprise, trade size, close against VWAP and impact. It tests
each grouping's drift and momentum against a permutation null for the largest t that any of its buckets reaches. A
bucket `PAYS` only when its t passes that null, it holds at least 200 bars, and the position it implies lasts longer
than the bars its mean return needs to cover the cost.

On 92 days of ETH, no grouping beats its null:

| Grouping | Largest absolute t | Shuffled 95% |
| --- | ---: | ---: |
| Hour of day | 1.70 | 2.84 |
| Day of week | 2.04 | 2.55 |
| Previous day's high | 1.44 | 2.73 |
| Previous day's low | 1.55 | 2.50 |
| Previous day's close | 2.56 | 2.71 |
| Previous day's range position | 1.50 | 2.65 |

An hourly effect has about as many independent samples as days, not bars: 92 days detect only about 0.25% an hour,
far above any intraday seasonality. The remaining studies use the whole sample.

There, volatility and activity are seasonal:

| Measure | Peak | Trough | Ratio |
| --- | --- | --- | ---: |
| Absolute return by hour | 20.3 bps at 14:00 UTC | 9.5 bps at 11:00 | 2.1 |
| Trades by hour | 21,751 at 14:00 UTC | 8,627 at 23:00 | 2.5 |
| Absolute return by weekday | 17.4 bps on Monday | 8.6 bps on Saturday | 2.0 |

Direction is not. 16 of the 20 tests clear their null, but significance is not value: close against VWAP reaches
t=6.13 on a mean of 0.092 bps over 688,396 samples. Requiring persistence removes 21 of the 23 flagged rows, among
them Saturday reversion at t=-6.46. Hour and weekday direction, activity surprise, trade size, close against VWAP and
impact all fail; drift above the previous session's high survives, and becomes
[the breakout rule](#the-breakout-rule-and-costs). Against a null that moves, the largest hour-of-day t is 2.24 against
3.34, and the largest weekday t 1.75 against 2.75. Five-minute momentum is real and too small to use: pooled, t=-7.58
on a mean of -0.240 bps, about a twentieth of a 5 bps round trip.

On regular data a shuffle in whole-day blocks keeps every hour bucket's returns, so its null never moves: the observed
and shuffled maxima are 2.48 and 2.48 on a synthetic 15m fixture, 2.17 and 2.17 on ETHUSDT 1m, and 1.87 and 1.87 on
5m bars of July 2024. `patterns` reports such a null as `UNTESTED` and asks for a `--block` of part of a day. Part-day
blocks move the hour null to 3.16 and 2.91 on the same data, and nothing survives.

## Bar width

The drift of ETHUSDT above the previous day's high, by bar width. Hold is how long the position lasts, in bars; an
episode's edge is the mean times the hold.

| Width | Mean, bps | t | Hold | Edge an episode, bps | Net of 5 bps |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1m | 0.132 | 4.13 | 53.4 | 7.0 | +2.0 |
| 5m | 0.683 | 4.51 | 22.7 | 15.5 | +10.5 |
| 7m | 0.902 | 4.33 | 19.1 | 17.2 | +12.2 |
| 11m | 1.523 | 4.77 | 15.0 | 22.8 | +17.8 |
| 13m | 1.732 | 4.69 | 13.4 | 23.2 | +18.2 |
| 14m | 1.994 | 5.06 | 13.2 | 26.3 | +21.3 |
| 15m | 2.322 | 5.37 | 12.5 | 29.0 | +24.0 |
| 16m | 2.365 | 5.20 | 12.0 | 28.4 | +23.4 |
| 17m | 2.467 | 5.09 | 11.6 | 28.6 | +23.6 |
| 19m | 2.643 | 4.99 | 11.0 | 29.1 | +24.1 |
| 23m | 3.211 | 5.05 | 10.0 | 32.1 | +27.1 |
| 1h | 7.966 | 4.83 | 5.4 | 43.0 | +38.0 |

No width stands out: the edge grows smoothly, with no spike at 15m. At 1m the threshold flickers and splits one move
into several round trips. The decision for this data is to store 1m bars and study about 13 to 17 minutes, which says
nothing of the best width for another market. BTCUSDT at 15m replicates the drift: 1.140 bps, t=3.11, a hold of 11.3
bars against a need of 4. The widths and the threshold are chosen from these results, so they carry selection bias.

## The breakout rule and costs

The rule is long above the previous completed session's high, and flat otherwise. It is measured on 15m bars with
windows fixed before any score: `--train 35040 --valid 0 --gap 10560 --test 8640`, seed 1, 5 bps and no slippage. A
fixed rule chooses nothing, so it has no validation window, and its 22 folds test every bar from 2021-05-08 to
2026-10-09. They overlap the sample in which the rule is found, so this is a re-measurement, not independent evidence;
only 2026-08-01 onward is unseen.

| At 5 bps | ETH net | Sharpe | Max DD | Break-even | BTC net | Sharpe | Max DD | Break-even |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Long | -0.37 | -0.09 | 1.69 | - | +0.33 | 0.11 | 1.48 | 155.0 |
| Breakout | +0.70 | 0.46 | 0.35 | 8.6 | -0.50 | -0.41 | 0.77 | 2.6 |
| Breakout, shuffled | -1.52 | -0.89 | 1.70 | - | -0.66 | -0.52 | 1.10 | 1.9 |
| Breakout, rotated | -0.71 | -0.47 | 1.01 | 1.3 | -0.78 | -0.69 | 0.89 | 1.3 |
| Crossover | +2.94 | 0.74 | 0.74 | 19.4 | +1.41 | 0.47 | 0.72 | 11.8 |
| Crossover, shuffled | +0.20 | 0.05 | 2.96 | 6.0 | +0.27 | 0.08 | 2.44 | 6.3 |
| Crossover, rotated | -1.03 | -0.26 | 2.42 | - | -0.73 | -0.24 | 1.50 | 1.5 |

On BTC the rule's timing beats both controls, but its gross covers only 2.6 bps. Net is linear in cost:

| Net by round trip | 1 bps | 2 bps | 5 bps | 10 bps |
| --- | ---: | ---: | ---: | ---: |
| ETH breakout | +1.471 | +1.277 | +0.696 | -0.273 |
| BTC breakout | +0.342 | +0.132 | -0.498 | -1.548 |
| ETH crossover | +3.761 | +3.556 | +2.943 | +1.920 |
| BTC crossover | +2.243 | +2.035 | +1.412 | +0.373 |

The breakout rule by year, with the market's log return and a rotated control inside each year:

| Year | ETH market | ETH net | Rotated | Break-even | BTC market | BTC net | Rotated | Break-even |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 2021 | +0.04 | +0.385 | -0.303 | 20.6 | -0.23 | -0.047 | -0.135 | 3.3 |
| 2022 | -1.13 | +0.065 | -0.322 | 7.1 | -1.03 | -0.429 | -0.245 | - |
| 2023 | +0.65 | +0.048 | +0.030 | 6.5 | +0.95 | +0.217 | +0.001 | 11.7 |
| 2024 | +0.38 | +0.094 | -0.218 | 7.2 | +0.79 | +0.118 | -0.162 | 8.2 |
| 2025 | -0.12 | +0.047 | -0.060 | 6.3 | -0.07 | -0.218 | -0.284 | - |
| 2026 | -0.18 | +0.058 | -0.088 | 7.2 | -0.07 | -0.139 | -0.152 | 0.9 |

2021, a partial year, carries 55% of the ETH net. From 2022 the ETH rule nets a little every year and beats its
rotated control, with 6 to 7 bps of headroom. Crossover is lumpy: it loses 2023 and 2025 on ETH, and 2024 and 2025 on
BTC.

An ETH walk with other windows, recorded by an earlier revision whose rotated control differs slightly, prices the
cost model's remaining terms:

| Cost model | Breakout | Rotated |
| --- | ---: | ---: |
| 5 bps | +0.635 | -0.869 |
| 5 bps and 1 bp of slippage a side (`--slippage-bps 1`) | +0.282 | -1.222 |
| 5 bps scaled by activity (`--cost-activity`) | +0.641 | -0.864 |
| 10 bps | -0.247 | -1.751 |

One basis point of slippage halves the result; scaling the cost by activity barely changes it.

Funding is measured outside the program: each recorded test position pays Binance's archived USD-M rate at every
8-hour settlement. Which side of a settlement a position is charged on changes the totals by at most 0.0007.

| Rule | Long / short time | Funding paid | Net at 5 bps | With funding |
| --- | --- | ---: | ---: | ---: |
| ETH breakout | 14.9% / 0% | 0.057 | +0.696 | +0.639 |
| BTC breakout | 14.4% / 0% | 0.046 | -0.498 | -0.544 |
| ETH crossover | 46.3% / 53.5% | 0.035 | +2.943 | +2.907 |
| BTC crossover | 46.7% / 53.2% | 0.005 | +1.412 | +1.407 |

Funding falls in bull years: ETH breakout pays 0.029 in 2024, about a third of that year's net. It costs less than one
basis point of slippage and overturns no verdict. The environment does not model it; `cli download --kind fundingRate`
fetches the rates.

On the 69 unseen days from 2026-08-01, ETH and BTC breakout net +0.088 and +0.118, and crossover +0.179 and +0.140,
while buy and hold makes +0.289 and +0.266. On the [74 days after them](#a-larger-huber-threshold), when buy and hold
loses 0.438 and 0.519, breakout loses 0.283 and 0.165 while crossover makes +0.181 and +0.153. Periods this short
neither confirm nor reject a rule, but the breakout's gain did not continue.

The ETH breakout result reproduces and is thin; on BTC the rule does not pay. Nothing here justifies tuning the rule,
its threshold or the windows on these tables.

## The DQN

On libnncpu's mlp (`cmlp-f32-scalar-he-splitmix64-v1`), with the breakout rule's ETHUSDT 15m data: `--train 35040
--valid 8640 --gap 960 --test 8640`, hidden 64,64, two epochs, 3,600-bar episodes, three seeds from base seed 1, 5 bps
and no slippage. The tabular learner takes the same windows, epochs, episodes and seeds. No validation window overlaps
a test, so there are 10 folds, testing 90 days in every 200 from 2021-05-08 to 2026-07-11. The rules below are scored
on those same tests, so their figures differ from those of the section above.

| Variant | Net | Gross | Sharpe | Max DD | Turnover |
| --- | ---: | ---: | ---: | ---: | ---: |
| DQN ensemble | -4.06 | -1.10 | -2.10 | 4.35 | 0.137 |
| Shuffled ensemble | -4.02 | -1.05 | -2.19 | 4.18 | 0.137 |
| Rotated | -2.97 | +0.00 | -1.61 | 4.34 | 0.137 |
| Tabular Q ensemble | -2.45 | -0.12 | -2.53 | 2.83 | 0.108 |
| Shuffled ensemble | -2.74 | -0.42 | -3.86 | 2.76 | 0.108 |
| Rotated | -1.95 | +0.37 | -3.24 | 1.98 | 0.108 |
| Random | -1.92 | -1.52 | -1.15 | 2.10 | 0.019 |
| Long | -0.43 | -0.42 | -0.21 | 1.46 | 0.000 |
| Breakout | +0.35 | +0.79 | 0.48 | 0.32 | 0.020 |
| Crossover | +1.88 | +2.34 | 0.94 | 0.43 | 0.021 |

| Seed | DQN net | DQN gross | Shuffled gross | Tabular Q net | Tabular Q gross | Shuffled gross |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | -3.53 | -0.75 | -2.42 | -5.06 | +0.58 | +0.15 |
| 7920 | -4.23 | -1.03 | +0.53 | -4.88 | -0.11 | +0.29 |
| 15839 | -5.20 | -1.86 | +1.35 | -4.91 | -0.65 | +0.04 |

Every DQN seed loses before costs, and the ensemble's gross is below both of its controls: there is no signal for the
costs to consume. Validation agrees, at -2.79. The tabular ensemble also loses before costs, and its gross lies
between its two controls. To repeat the DQN walk, with the archives of 2020-01-01 to 2026-10-15 in `<eth-1m>`:

```powershell
.\dd.ps1 train bars --in <eth-1m> --out eth-15m.bin --interval 15m --symbol ETHUSDT
.\dd.ps1 train walk --bars eth-15m.bin --agent dqn --train 35040 --valid 8640 --gap 960 --test 8640 `
    --hidden 64,64 --epochs 2 --episode 3600 --seeds 3 --seed 1 --cost-bps 5 --out runs
```

### A larger Huber threshold

This plan was recorded before any of its windows was scored:

- **Hypothesis**: rewards are in basis points and the default Huber loss turns linear at an error of 1, where the
  median 15m move is 16, so the network fits something near a median. A larger threshold (`--huber-delta`) fits
  something nearer a mean, and may find a gross signal that the default misses.
- **Fixed**: ETHUSDT 15m from Binance USD-M 1m klines, `binance-v1` features, hidden 64,64, two epochs, 3,600-bar
  episodes, three seeds from base seed 1, 5 bps, no slippage, `--train 35040 --valid 8640 --gap 960`.
- **Choice**: thresholds of 1, 16 and 100 on the bars of 2020-01-01 to 2026-10-15, `--test 8640`. The candidate is
  whichever of 16 and 100 has the higher pooled validation net of the ensemble at 5 bps; 1 is the control. The test
  tables of these walks decide nothing.
- **Unseen period**: 74 days, 7,104 bars, from 2026-10-16 03:00 UTC. The candidate and the control are each walked
  once with `--test 7104` over bars that start on 2020-05-27, so that the last fold's test is that period and its
  learner has carried its weights through the folds before, as in the choice. Only the last fold counts.
- **Judgement**: the hypothesis passes if the candidate's ensemble nets more than zero, more than the control and more
  than `random` in the unseen fold. A secondary question is whether its gross is above zero. The same thresholds on
  BTCUSDT over the same dates are a replication, and choose nothing.
- **Power**: a position held for 74 days of 15m bars earns noise with a deviation of roughly 0.25. A pass would be
  consistent with an edge, not evidence of one; a failure rejects this change.

Validation chooses 100:

| Threshold | Validation net | Test net | Test gross | Shuffled gross | Rotated gross | Turnover |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | -2.79 | -4.06 | -1.10 | -1.05 | +0.00 | 0.137 |
| 16 | -3.26 | -3.69 | -0.69 | -1.56 | +0.67 | 0.139 |
| 100 | -1.35 | -1.35 | +0.41 | -0.30 | -0.25 | 0.081 |

On the unseen 74 days, at 5 bps:

| Variant | ETH net | ETH gross | BTC net | BTC gross |
| --- | ---: | ---: | ---: | ---: |
| DQN, threshold 100 | -0.544 | -0.359 | -0.497 | -0.364 |
| DQN, threshold 1 | -0.848 | -0.635 | -0.821 | -0.707 |
| Random | -0.173 | -0.132 | -0.184 | -0.142 |
| Long | -0.438 | -0.437 | -0.519 | -0.519 |
| Breakout | -0.283 | -0.239 | -0.165 | -0.120 |
| Crossover | +0.181 | +0.220 | +0.153 | +0.195 |

**The hypothesis fails.** The candidate beats the control but not zero, and not random, on either symbol, and it loses
before costs. All three of its seeds lose before costs on both. The gross of +0.41 that the earlier tests show is not
there. A larger threshold makes the agent trade less and so lose less; it does not find a signal. The period is now
seen, and cannot judge another change. Its gross is about one and a half deviations of noise below zero, so it does not
show an agent that is reliably wrong, either.

To repeat the unseen score, with the archives of 2020-05-27 to 2026-12-29 in `<eth-1m-late>`, read fold 10 of
`metrics.csv` after:

```powershell
.\dd.ps1 train bars --in <eth-1m-late> --out eth-late.bin --interval 15m --symbol ETHUSDT
.\dd.ps1 train walk --bars eth-late.bin --agent dqn --huber-delta 100 --train 35040 --valid 8640 --gap 960 `
    --test 7104 --hidden 64,64 --epochs 2 --episode 3600 --seeds 3 --seed 1 --cost-bps 5 --out runs
```

### A binary64 network

The results in this section come from an earlier revision and are not reproduced by this one. Their learners trained
on a reward that left out the liquidation at an episode's end, which their evaluation charged. Runs now record
`reward_costs=entry-switch-and-terminal`, and `verify` refuses those without it.

A binary64 DQN, whose SPQN checkpoints this build refuses, finds gross signal and loses it to turnover. Its seeds'
grosses against their shuffled controls:

| Seed | DQN gross | Control gross |
| --- | ---: | ---: |
| 1 | +4.47 | -0.67 |
| 7920 | +5.65 | -2.87 |
| 15839 | +6.27 | -0.63 |
| 23758 | +4.01 | +0.52 |
| 31677 | +6.51 | -1.64 |

| At 5 bps | Turnover | Trades | Gross | Cost | Net |
| --- | ---: | ---: | ---: | ---: | ---: |
| Breakout | 0.012 | 3,338 | +2.07 | 1.67 | +0.40 |
| DQN | 0.095 | 26,601 | +5.65 | 13.30 | -7.66 |

It finds 2.6 times the rule's gross and pays eight times its cost. A switching margin (`--switch-margin`), chosen on
validation, cuts the trading and the signal together:

| Margin | Validation | Test | Turnover |
| --- | ---: | ---: | ---: |
| 0 | -6.05 | -7.59 | 0.133 |
| 2.5 | -1.88 | -3.87 | 0.072 |
| 5 | -1.46 | -3.33 | 0.036 |
| 10 | -0.62 | -2.61 | 0.004 |
| 20 | -0.33 | -0.87 | 0.000 |

Validation chooses the setting that trades least, and it still loses. Between margins 2.5 and 5 the gross falls 72%
while the cost falls 63%. A discount (`--gamma`) of 0.999 instead of 0.99 changes turnover by about 4%: 0.127 against
0.133, and a test net of -6.85 against -7.59, or -2.74 against -3.33 at margin 5. The horizon is not the constraint.

The five-day reference is the trades `cli download` fetches by default, as 43,200 ten-second bars in seven folds:
`--train 12000 --gap 500 --test 4000 --seeds 5`, 5 bps.

| Variant | Net | Sharpe | Max DD | Turnover |
| --- | ---: | ---: | ---: | ---: |
| Flat | 0.0000 | 0.00 | 0.0000 | 0.000 |
| Long | -0.0570 | -9.70 | 0.1266 | 0.000 |
| Random | -0.1117 | -25.88 | 0.1172 | 0.018 |
| Crossover | -0.1584 | -26.72 | 0.1834 | 0.024 |
| DQN median | -0.0668 | -12.07 | 0.1045 | 0.009 |
| DQN ensemble | -0.0895 | -16.01 | 0.1146 | 0.005 |
| Shuffled median | -0.0615 | -11.75 | 0.0793 | 0.008 |
| Shuffled ensemble | -0.0708 | -14.03 | 0.0886 | 0.005 |

Voting cuts turnover but does not separate the learner from noise, and five days are too few for annualised figures
to forecast anything. The tabular Q-learner settles on flat in 183 of the 210 states it visits. On one-second bars,
crossover's gross of +10.6% pays about 200% in costs.

The DQN has not earned its complexity: each form of it loses more than the rules beside it.

## A saved policy on BE

`fit` trains one DQN on earlier BE prices, and `simulate` replays it on later ones. The data is 174,434 Alpaca SIP 1m
bars of Bloom Energy (BE, USD), 2026-01-02 to 2026-12-18, extended hours included, with XNYS session ids on New York
dates and gaps left as gaps. The preset, fixed before scoring, is `fit`'s defaults with `--seed 7 --epsilon-decay
100000`: one epoch, hidden 16,16, batches of 16, a target sync every 500 updates, 3,600-bar episodes and 5 bps. It
trains on the first 139,547 bars (hash `463685cb5cb0ddf2`), through 2026-10-28 17:41 UTC, and makes 34,885 decisions
after them.

Filled at the decision bar's close (`--fill same-close`):

| Round trip | DQN | Buy and hold |
| --- | ---: | ---: |
| 1 bps | +42.27% | -5.26% |
| 2 bps | +39.94% | -5.27% |
| 5 bps | +33.18% | -5.29% |
| 10 bps | +22.64% | -5.34% |

At 5 bps always short makes +5.49%, and the DQN draws down 19.30%. With its positions and costs kept, the median of
eight rotations is -5.36% and of eight duration-matched shuffles -18.10%. Repriced without retraining, the same
decisions make +1.33% filled at the next open and -1.29% at the next close.

Refit with next-open fills and 2 bps of slippage a side (`--slippage-bps 2`) in training and replay, on BE and on
ETHUSDT 1m from Binance, January and February 2026, on UTC sessions. ETH trains on 67,968 of 84,960 rows (hash
`c9b32decfaa91c21`).

| Fee, plus 2 bps a side | BE DQN | BE breakout | ETH DQN | ETH breakout |
| --- | ---: | ---: | ---: | ---: |
| 1 bps | +1.18% | +12.01% | +1.23% | +7.04% |
| 2 bps | +1.12% | +11.21% | +1.22% | +6.89% |
| 5 bps | +0.93% | +8.87% | +1.19% | +6.44% |
| 10 bps | +0.63% | +5.07% | +1.14% | +5.70% |

| At 5 bps, plus 2 bps a side | Net | Max DD | Median rotated | Median shuffled |
| --- | ---: | ---: | ---: | ---: |
| BE DQN | +0.93% | 9.57% | -1.16% | +2.57% |
| BE breakout | +8.87% | 19.54% | -26.52% | +3.05% |
| BE crossover | +29.44% | 41.80% | -12.12% | -23.53% |
| ETH DQN | +1.19% | 15.80% | +1.19% | +1.19% |
| ETH breakout | +6.44% | 4.82% | -3.56% | -1.26% |
| ETH crossover | -10.52% | 18.95% | -17.25% | -12.91% |

BE's DQN trades six times, and loses to always short, which makes +5.36% with a 41.71% drawdown; always long makes
-5.26%. ETH's DQN trades once and is always short. The breakout rule on the four quarters of 2025 ETHUSDT 1m, each
warmed up and liquidated alone, with 2 bps of slippage a side:

| Quarter | Gross | 1 bps | 2 bps | 5 bps | 10 bps |
| --- | ---: | ---: | ---: | ---: | ---: |
| Q1 | +7.73% | -6.20% | -8.77% | -16.04% | -26.90% |
| Q2 | +21.21% | +3.13% | -0.15% | -9.37% | -22.89% |
| Q3 | +35.51% | +12.57% | +8.47% | -2.96% | -19.39% |
| Q4 | -5.67% | -18.97% | -21.40% | -28.25% | -38.37% |

At 5 bps it beats both timing medians in Q1 to Q3 and loses money in all four. The DQN shows no edge, and the
breakout's better timing does not survive its costs. A next-open trade print is not an executable quote: spread,
latency, liquidity, short availability, borrow and crypto funding are not modelled.

## Python studies

Six scripts in `tools/` test more context, sizing and options outside the program. The five equity studies share a
protocol: positions fill at a bar's open with 2 bps of slippage a side and fees of 1, 2, 5 and 10 bps; each replays
its signals one candle late, one minute for `be_price_action.py` and five for the rest; timing controls rotate and
shuffle whole sessions; and validation chooses a policy, flat when nothing qualifies. None models bid and ask, impact
or borrow, and the late-2026 BE period overlaps earlier studies, so none is a blind test.

| Script | Question | Data and split | Result |
| --- | --- | --- | --- |
| [be_price_action.py](../tools/be_price_action.py) | Do the last 30 BE candles predict the next 15 minutes? Ridge, lag ridge, an MLP and a CNN | BE 1m (SHA-256 `b9368a66…a94d`); train 2 January to 31 July, validate 3 August to 30 October, test 2 November to 17 December 2026 | All four choose flat; none beats the zero forecast's RMSE of 85.23 bps (the MLP's is 85.52). Always short's +43.06% at 5 bps is the market's direction. |
| [equity_context.py](../tools/equity_context.py) | Does attention over long history beat an MLP? BE scored; AAPL, MSFT, NVDA and AMD share its weights; QQQ is context | 5m (`62ae34a1…617a`); train 2022 to 2024, choose on 2025, test 2026 | Every model chooses flat; none beats the zero forecast's RMSE of 125.98 bps. A multiscale MLP at a fixed 20 bps trigger makes +86.65% in 2026 but -40.72% in 2025; its seeds make -14.37% and +94.85%, it falls to +28.38% without its five best days, and it loses on all four tech symbols. |
| [equity_events.py](../tools/equity_events.py) | Fade the opening move, or follow it overnight? | 5m; train 2021 to 2023, choose on 2024 and 2025, test 2026; 2018 to 2020 with `--prehistory` | Fading fails: -6.56% at 5 bps in 2026, -16.85% late at 10 bps. Overnight continuation makes +87.57% at 5 bps and +63.05% late at 10 bps (95% interval -40.1% to +347.8%; -22.27% without the five best nights), and +30.20% over 148 trades in 2018 to 2020 (-53.3% to +273.8%): a candidate. |
| [equity_rl.py](../tools/equity_rl.py) | Does a sized, multi-step policy beat scoring the next interval? Fitted Q-iteration, with ETH context | 5m and ETHUSDT 1h; train 2021 to 2023, choose on 2024 and 2025, test 2026 to November | Every policy chooses flat. With ETH context the multi-step policy loses 11.71% at 5 bps; its seeds make -43.20%, +2.03% and -39.35%. |
| [equity_risk_manager.py](../tools/equity_risk_manager.py) | Do forecast bands let a manager time entries and size them? | As `equity_rl.py` | Validation chooses flat. The bands rank the size of the next move, not its direction (below); sizing by band width cuts volatility and worsens the net in every year. |
| [qqq_option_agent.py](../tools/qqq_option_agent.py) | Can volatility, premium and liquidity time a weekly iron condor? | [Dubach QQQ end-of-day options](https://github.com/anahatsingh-ui/options-dataset-hist/tree/4b8be62fb9bfa8463f49d82639ba39bb22c95478/qqq), 2016 to 2025-12-15 (manifest `3850d3c4…a06c`); choose on 2023, test 2024 and 2025 | No learned policy enters a trade, and always entering loses: -7.21% for one lot held to Thursday. Over 73 Thursday round trips a condor loses $7.07 at the midpoint, $26.53 crossing the quotes and $5.20 in fees, $38.80 in all. |

The option study fills at the displayed bid and ask, charges $0.65 a contract a leg, and replays the same orders
$0.03 and $0.06 a share worse. The risk manager's bands, against a clock that knows only the time of day (lower
quantile loss is better):

| BE year | Quantile loss, model / clock | Mean absolute move, narrow / wide band |
| --- | ---: | ---: |
| 2024 | 16.84 / 16.64 bps | 56.5 / 93.4 bps |
| 2025 | 19.96 / 21.10 bps | 51.5 / 103.4 bps |
| 2026 to November | 21.32 / 22.62 bps | 45.2 / 97.9 bps |

The scripts need Python 3.11 or later with NumPy and PyTorch, DuckDB for the option study, and `tzdata` on Windows.
Only the downloader reaches the network, with the Alpaca keys ([design.md](design.md#network-and-credentials)); the
studies read local files.

```powershell
python tools\be_price_action.py <be-1m.csv>
python tools\download_equity_context.py --env <.env> --out <data> [--prehistory]
python tools\equity_context.py <data>
python tools\equity_events.py <data> [--prehistory]
.\dd.ps1 train download --kind klines --symbol ETHUSDT --market um --source 1h --period monthly `
    --from 2021-01-01 --to 2026-11-30 --out <eth-hourly>
python tools\equity_rl.py <data> <eth-hourly>
python tools\equity_risk_manager.py <data> <eth-hourly>
python tools\qqq_option_agent.py <options>
```

## Storage

Bars stay in the SPQB file because libcandledb does not scan them enough faster to replace it. Over 3,461,760
synthetic bars with a warm cache, the median time of a full scan and its peak memory:

| Store | Materialise | Stream |
| --- | ---: | ---: |
| SPQB | 469.773 ms, 242.05 MiB | 431.647 ms, 4.32 MiB |
| libcandledb, 4 MiB cache | 389.426 ms, 246.28 MiB | 360.296 ms, 8.59 MiB |
| libcandledb, 64 MiB cache | 404.962 ms, 306.34 MiB | 379.614 ms, 68.63 MiB |

The SPQB file takes 249,246,755 bytes and libcandledb's 293,208,064, 17.6% more. Some 70 to 80 ms saved on a scan of
under half a second does not pay for a second format. `storage_bench create ROOT` writes a series both ways, and
`storage_bench scan ROOT spqb|spike CACHE_PAGES materialize|stream` scans one, `spike` being libcandledb's file and
`CACHE_PAGES` counting its 64 KiB pages; it reads SPQB version 1 alone. The `storage_parity` test runs it.

## Where this lives

| Subject | Files and symbols |
| --- | --- |
| Walks and their controls | `src/experiment.c` `pa_run_experiment`, `pa_replay_controls`; `src/cli.c` `pa_command_walk` |
| Metrics and break-even | `src/metrics.c` `pa_compute_metrics`, `pa_breakeven_cost_bps` |
| Patterns | `src/patterns.c` `pa_run_patterns`; `src/cli.c` `pa_command_patterns` |
| Saved policies | `src/model.c` `pa_model_train`, `pa_model_replay`; `src/cli.c` `pa_command_fit`, `pa_command_simulate` |
| Data | `src/cli.c` `pa_command_download`, `pa_command_bars`, `pa_command_audit` |
| Python studies | `tools/be_price_action.py`, `tools/download_equity_context.py`, `tools/equity_context.py`, `tools/equity_events.py`, `tools/equity_rl.py`, `tools/equity_risk_manager.py`, `tools/qqq_option_agent.py` |
| Storage | `tests/storage_bench.c`, `tests/storage.ps1` |
