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
- The DQN loses to turnover. On libnncpu's mlp its ensemble nets -7.12 from a gross of -0.65, between its controls.
- Fill timing decides a result. A saved DQN on BE makes +33.18% filled at the decision bar's close and +1.33% at the
  next bar's open, which is why `fit` defaults to the next open.
- Volatility and activity are seasonal; direction is not. The hour and the weekday predict how far a price moves, not
  which way.
- Every Python study's validation chooses flat. Overnight continuation on BE is a candidate, not an edge.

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
| ETHUSDT USD-M trades, 2024-07-22 to 2024-07-26, what `cli download` fetches by default | 19,405,116 trades | [The five-day reference](#a-binary64-network) |
| BE, Alpaca SIP 1m, 2026-01-02 to 2026-12-18, extended hours included | 174,434 bars | [A saved policy on BE](#a-saved-policy-on-be) |
| BE, AAPL, MSFT, NVDA, AMD and QQQ, Alpaca SIP 5m, split-adjusted | 1,540,597 bars | [Python studies](#python-studies) |

Klines carry the trade count and taker-buy volume that the `binance-v1` profile reads. The second sample is checked
against Binance's SHA-256 sidecars and has no duplicate, missing or inconsistent row. Its data hashes are
`02d7e4649d813ad0` (ETH 1m), `9751a7b95bc4e0c5` (BTC 1m), `fbae11e44c3be301` (ETH 15m) and `5dd063aa58caf408`
(BTC 15m), and both 15m files pass the audit's eight probes.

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
windows fixed before any score: `--train 35040 --valid 8640 --gap 960 --test 8640`, seed 1, 5 bps and no slippage,
which gives 22 folds testing 2021-05-08 to 2026-10-09. They overlap the sample in which the rule is found, so this is a
re-measurement, not independent evidence; only 2026-08-01 onward is unseen.

| At 5 bps | ETH net | Sharpe | Max DD | Break-even | BTC net | Sharpe | Max DD | Break-even |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Long | -0.37 | -0.09 | 1.69 | - | +0.33 | 0.11 | 1.48 | 155.0 |
| Breakout | +0.70 | 0.46 | 0.35 | 8.6 | -0.50 | -0.41 | 0.77 | 2.6 |
| Breakout, shuffled | -1.52 | -0.89 | 1.70 | - | -0.66 | -0.52 | 1.10 | 1.9 |
| Breakout, rotated | -0.79 | -0.49 | 1.17 | 0.9 | -0.90 | -0.75 | 1.04 | 0.7 |
| Crossover | +2.94 | 0.74 | 0.74 | 19.4 | +1.41 | 0.47 | 0.72 | 11.8 |
| Crossover, rotated | -1.02 | -0.26 | 2.06 | - | -0.86 | -0.28 | 2.22 | 0.9 |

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
| 2021 | +0.04 | +0.385 | -0.326 | 20.6 | -0.23 | -0.047 | -0.135 | 3.3 |
| 2022 | -1.13 | +0.065 | -0.381 | 7.1 | -1.03 | -0.429 | -0.430 | - |
| 2023 | +0.65 | +0.048 | +0.010 | 6.5 | +0.95 | +0.217 | +0.020 | 11.7 |
| 2024 | +0.38 | +0.094 | -0.259 | 7.2 | +0.79 | +0.118 | -0.069 | 8.2 |
| 2025 | -0.12 | +0.047 | -0.040 | 6.3 | -0.07 | -0.218 | -0.264 | - |
| 2026 | -0.18 | +0.058 | -0.073 | 7.2 | -0.07 | -0.139 | -0.155 | 0.9 |

2021, a partial year, carries 55% of the ETH net. From 2022 the ETH rule nets a little every year and beats its
rotated control, with 6 to 7 bps of headroom. Crossover is lumpy: it loses 2023 and 2025 on ETH, and 2024 and 2025 on
BTC.

An ETH walk with other windows prices the cost model's remaining terms, each against its rotated control:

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
while buy and hold makes +0.289 and +0.266. With no control in a period that short, this is consistent with an edge,
not evidence of one.

The ETH breakout result reproduces and is thin; on BTC the rule does not pay. Nothing here justifies tuning the rule,
its threshold or the windows on these tables.

## The DQN

The learners in this section, including the binary64 network below and the five-day reference, were trained on Binance bars
before the training reward charged the episode-end liquidation. Their evaluation was charged it, so their policies were
trained on a reward that did not match the log. Runs recorded now carry `reward_costs=entry-switch-and-terminal`, and
`verify` refuses the earlier ones; the numbers below are those earlier runs and are not reproduced by this revision.

On libnncpu's mlp (`cmlp-f32-scalar-he-splitmix64-v1`), with the breakout rule's ETHUSDT 15m data and windows and
parameters fixed before scoring (hidden 64,64, two epochs, 3,600-bar episodes, three seeds, 5 bps):

| Variant | Net | Sharpe | Max DD | Turnover |
| --- | ---: | ---: | ---: | ---: |
| DQN seeds | -5.54 / -7.72 / -7.86 | -1.48 to -2.14 | | 0.138, median |
| DQN ensemble | -7.12 | -1.90 | 7.51 | 0.136 |
| Shuffled ensemble | -7.39 | -1.86 | 7.85 | 0.136 |
| Rotated | -6.85 | -1.87 | 8.04 | 0.136 |
| Tabular Q ensemble | -2.34 | -1.69 | 2.77 | 0.058 |
| Breakout | +0.70 | 0.46 | 0.35 | 0.020 |

The ensemble's gross is -0.65, between its controls; the seeds' grosses are +1.46, -1.14 and -0.81 against their
shuffled controls' -1.65, +3.18 and +2.91. Validation gives the same verdict, -6.37, so it indicates no parameter
choice. There is no gross signal to lose.

### A binary64 network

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
