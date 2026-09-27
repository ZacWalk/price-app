/* market_tests.c - the market-data contract: SPQB v1 and v2 files, session-aware shuffles, levels, features, agents,
   the terminal reward, the metrics and the run writer. The files go in a folder of each test's own, under the folder
   --out names. */

#include "agents.h"
#include "bars.h"
#include "env.h"
#include "experiment.h"
#include "features.h"
#include "metrics.h"
#include "run.h"

#include "pa_test.h"

#include "libdesktop/sys/file.h"

#include <inttypes.h>

static pa_bar candle(int64_t time, double close)
{
	pa_bar b;
	memset(&b, 0, sizeof b);
	b.time = time;
	b.open = close;
	b.close = close;
	b.high = close + 1.0;
	b.low = close - 1.0;
	return b;
}

static const int64_t market_times[4] = {INT64_C(1709933400000), INT64_C(1709934300000), INT64_C(1710181800000),
                                        INT64_C(1710182700000)};
static const double market_closes[4] = {100, 102, 104, 103};
static const int64_t market_sessions[4] = {1, 1, 2, 2};

/* Four bars over two supplied sessions, a weekend between them; generic, or as SPQB v1 when not. */
static bool test_series(dd_test* t, pa_series* s, bool generic)
{
	bool ok = true;
	pa_series_init(s, t->alloc);
	s->generic = generic;
	(void)snprintf(s->symbol, sizeof s->symbol, "%s", "TEST");
	s->interval_ms = 900000;
	if (generic)
	{
		(void)snprintf(s->market.source, sizeof s->market.source, "%s", "synthetic");
		(void)snprintf(s->market.currency, sizeof s->market.currency, "%s", "USD");
		(void)snprintf(s->market.calendar, sizeof s->market.calendar, "%s", "supplied-sessions");
		(void)snprintf(s->market.price_basis, sizeof s->market.price_basis, "%s", "raw");
		s->market.volume_available = false;
	}
	for (size_t i = 0; i < 4 && ok; ++i)
	{
		const pa_bar b = candle(market_times[i], market_closes[i]);
		ok = pa_series_push(s, &b) && (!generic || pa_series_push_session(s, market_sessions[i]));
	}
	return DD_EXPECT(t, ok);
}

static bool copy_file(const char* from, const char* to, const dd_allocator* alloc)
{
	uint8_t* bytes = NULL;
	size_t size = 0;
	dd_error err = {DD_OK, {0}};
	bool ok = false;
	if (pa_read_file(from, alloc, &bytes, &size, &err) != DD_OK)
	{
		return false;
	}
	ok = pa_write_file(to, (dd_view_u8){bytes, size}, &err) == DD_OK;
	dd_free(alloc, bytes, size + 1);
	return ok;
}

static void market_generic_bars(dd_test* t)
{
	char folder[PA_PATH];
	char path[PA_PATH];
	char invalid[PA_PATH];
	char trailing[PA_PATH];
	pa_series series;
	pa_series restored;
	dd_error err = {DD_OK, {0}};
	if (!pa_test_folder(t, folder) || !pa_test_path(t, folder, "bars.bin", path) ||
	    !pa_test_path(t, folder, "invalid.bin", invalid) || !pa_test_path(t, folder, "trailing.bin", trailing))
	{
		return;
	}
	if (test_series(t, &series, true))
	{
		DD_EXPECT_OK(t, pa_write_bars(path, &series, &err));
		pa_series_init(&restored, t->alloc);
		if (DD_EXPECT_OK(t, pa_read_bars(path, &restored, &err)))
		{
			/* Session gaps survive without fabricated bars. */
			DD_EXPECT(t, restored.count == 4 && restored.generic && restored.sessions != NULL &&
			                 memcmp(restored.sessions, series.sessions, 4 * sizeof(int64_t)) == 0);
			DD_EXPECT_EQ_U64(t, pa_hash_bars(&series), pa_hash_bars(&restored));
			/* The currency takes part in the data hash. */
			(void)snprintf(restored.market.currency, sizeof restored.market.currency, "%s", "EUR");
			DD_EXPECT(t, pa_hash_bars(&series) != pa_hash_bars(&restored));
		}
		pa_series_free(&restored);

		/* So do the session boundaries. */
		if (test_series(t, &restored, true))
		{
			restored.sessions[1] = 2;
			DD_EXPECT(t, pa_hash_bars(&series) != pa_hash_bars(&restored));
		}
		pa_series_free(&restored);

		/* A gapped timestamp is found; a lookup is exact, and a closed interval has no bar. */
		DD_EXPECT_EQ_U64(t, 2, pa_bar_index_at_time(&series, series.bars[2].time));
		DD_EXPECT_EQ_U64(t, series.count, pa_bar_index_at_time(&series, series.bars[0].time + 1));
		DD_EXPECT_EQ_U64(t, series.count, pa_bar_index_at_time(&series, series.bars[1].time + series.interval_ms));

		/* Missing sessions are refused before anything is written. */
		if (test_series(t, &restored, true))
		{
			dd_free(t->alloc, restored.sessions, restored.sessions_cap * sizeof(int64_t));
			restored.sessions = NULL;
			restored.sessions_cap = 0;
			DD_EXPECT(t, pa_write_bars(invalid, &restored, &err) != DD_OK);
			DD_EXPECT(t, !pa_path_exists(invalid));
		}
		pa_series_free(&restored);

		/* An existing bar file is refused and left as it is. */
		if (test_series(t, &restored, true))
		{
			(void)snprintf(restored.market.currency, sizeof restored.market.currency, "%s", "EUR");
			DD_EXPECT(t, pa_write_bars(path, &restored, &err) == DD_EXISTS);
		}
		pa_series_free(&restored);
		pa_series_init(&restored, t->alloc);
		if (DD_EXPECT_OK(t, pa_read_bars(path, &restored, &err)))
		{
			DD_EXPECT_EQ_U64(t, pa_hash_bars(&series), pa_hash_bars(&restored));
		}
		pa_series_free(&restored);

		/* SPQB v2 refuses a file whose size does not match its records. */
		if (DD_EXPECT(t, copy_file(path, trailing, t->alloc)))
		{
			DD_EXPECT_OK(t, pa_append_file(trailing, pa_bytes("x", 1), &err));
			pa_series_init(&restored, t->alloc);
			DD_EXPECT(t, pa_read_bars(trailing, &restored, &err) != DD_OK);
			pa_series_free(&restored);
		}
	}
	pa_series_free(&series);
	pa_test_folder_remove(t, folder);
}

static void market_shuffled_returns(dd_test* t)
{
	static const double returns[3] = {0.1, 2.0, 0.3};
	double shuffled[3] = {0};
	double again[3] = {0};
	pa_series series;
	dd_error err = {DD_OK, {0}};
	if (test_series(t, &series, true))
	{
		DD_EXPECT_OK(t, pa_shuffled_returns(returns, 3, &series, 7, shuffled, &err));
		/* The overnight return never trades places with an intraday one. */
		DD_EXPECT(t, shuffled[1] == 2.0 && fabs(shuffled[0] + shuffled[2] - 0.4) < 1e-12);
		DD_EXPECT_OK(t, pa_shuffled_returns(returns, 3, &series, 7, again, &err));
		DD_EXPECT(t, memcmp(shuffled, again, sizeof shuffled) == 0);
	}
	pa_series_free(&series);
}

static void market_daily_levels(dd_test* t)
{
	const int64_t midnight = INT64_C(1704153600000);
	pa_daily_levels levels;
	pa_bar b;
	pa_daily_levels_init(&levels);
	b = candle(midnight - 900000, 100);
	pa_daily_levels_push(&levels, &b, 10);
	b = candle(midnight, 110);
	pa_daily_levels_push(&levels, &b, 10);
	/* UTC midnight does not split an explicitly supplied session. */
	DD_EXPECT(t, !levels.has_previous);
	b = candle(midnight + 900000, 120);
	pa_daily_levels_push(&levels, &b, 11);
	/* Only a completed session publishes its high, and it keeps its whole range. */
	DD_EXPECT(t, levels.has_previous && levels.previous_high == 111);
	DD_EXPECT(t, levels.previous_low == 99);
}

static bool act(dd_test* t, pa_agent* agent, const double* state, int32_t expected)
{
	int32_t action = -1;
	dd_error err = {DD_OK, {0}};
	return DD_EXPECT_OK(t, pa_agent_act(agent, state, 14, true, &action, &err)) &&
	       DD_EXPECT_EQ_I64(t, expected, action);
}

static void market_price_only_agents(dd_test* t)
{
	pa_series series;
	pa_features features;
	const pa_dqn_config dqn = pa_dqn_config_default();
	const pa_tabular_config tabular = pa_tabular_config_default();
	pa_agent* breakout = NULL;
	pa_agent* crossover = NULL;
	double state[14] = {0};
	dd_error err = {DD_OK, {0}};
	memset(&features, 0, sizeof features);
	if (test_series(t, &series, true) && DD_EXPECT_OK(t, pa_build_features(&series, &features, &err)))
	{
		/* The price-only schema, bound by name. */
		DD_EXPECT(t, features.columns == 11 && strcmp(features.names[features.columns - 1], "pd_high_dist") == 0);
		DD_EXPECT_EQ_I64(t, 10, pa_features_column(&features, "pd_high_dist", &err));
		if (DD_EXPECT_OK(t, pa_make_agent("breakout", &features, &dqn, &tabular, 7, t->alloc, &breakout, &err)))
		{
			/* Breakout reads the price-only high distance, and goes flat below the level. */
			state[10] = 0.5;
			act(t, breakout, state, pa_position_to_action(1));
			state[10] = -0.5;
			act(t, breakout, state, pa_position_to_action(0));
		}
		if (DD_EXPECT_OK(t, pa_make_agent("crossover", &features, &dqn, &tabular, 7, t->alloc, &crossover, &err)))
		{
			const int32_t fast = pa_features_column(&features, "trend_fast", &err);
			if (DD_EXPECT(t, fast >= 0))
			{
				state[fast] = -2.0;
				act(t, crossover, state, pa_position_to_action(-1));
			}
		}
		pa_agent_destroy(breakout);
		pa_agent_destroy(crossover);

		{
			/* A learner without its configuration is refused rather than read through null. */
			pa_agent* missing = NULL;
			dd_error refused = {DD_OK, {0}};
			DD_EXPECT_EQ_I64(t, DD_INVALID_ARGUMENT,
			                 pa_make_agent("qtable", &features, &dqn, NULL, 7, t->alloc, &missing, &refused));
			DD_EXPECT_EQ_I64(t, DD_INVALID_ARGUMENT,
			                 pa_make_agent("dqn", &features, NULL, &tabular, 7, t->alloc, &missing, &refused));
			DD_EXPECT(t, missing == NULL);
		}

		{
			/* A generic terminal reward includes the liquidation cost it reports, and both units are charged. */
			pa_features usable = features;
			pa_env terminal;
			const pa_env_config config = pa_env_config_default();
			bool done = false;
			usable.warmup = 0;
			if (DD_EXPECT_OK(t, pa_env_init(&terminal, &series, &usable, &config, &err)))
			{
				double reward = 0.0;
				pa_env_reset(&terminal, 0, 1);
				reward = pa_env_step(&terminal, pa_position_to_action(1), &done);
				DD_EXPECT(t, done && fabs(reward - (terminal.last_gross - terminal.last_cost)) < 1e-14);
				DD_EXPECT(t, terminal.last_units == 2.0 && terminal.last_cost == terminal.cost_per_unit * 2.0);
				pa_env_free(&terminal);
			}
		}
	}
	pa_features_free(&features);
	pa_series_free(&series);
}

static void market_next_open(dd_test* t)
{
	pa_bar bars[] = {
		candle(0, 100.0),
		candle(60000, 121.0),
		candle(120000, 120.0),
		candle(240000, 108.0),
	};
	bars[1].open = 110.0;
	bars[2].open = 132.0;
	pa_series series = {.bars = bars, .count = 4, .generic = true, .alloc = t->alloc};
	double inputs[4] = {0};
	pa_features features = {.columns = 1, .data = inputs};
	pa_env env;
	dd_error err = {0};
	const pa_env_config config = {.cost_bps = 5.0, .slippage_bps = 2.0, .next_open = true};
	if (DD_EXPECT_OK(t, pa_env_init(&env, &series, &features, &config, &err)))
	{
		bool done = false;
		const double one_way = 0.00045;
		pa_env_reset(&env, 0, 2);
		const double entry = pa_env_step(&env, pa_position_to_action(1), &done);
		DD_EXPECT(t, !done && env.position == 1 && env.entry_price == 110.0);
		DD_EXPECT(t, fabs(entry - (log(121.0 / 110.0) - one_way)) < 1e-14);
		const double reverse = pa_env_step(&env, pa_position_to_action(-1), &done);
		const double expected = log(132.0 / 110.0) - log(108.0 / 132.0) - 4.0 * one_way;
		DD_EXPECT(t, done && env.position == 0 && env.last_units == 3.0);
		DD_EXPECT(t, fabs(entry + reverse - expected) < 1e-14);

		pa_agent* baseline = NULL;
		pa_trade_log logbook;
		pa_trade_log_init(&logbook, t->alloc);
		if (DD_EXPECT_OK(t, pa_make_agent("long", &features, NULL, NULL, 0, t->alloc, &baseline, &err)) &&
		    DD_EXPECT_OK(t, pa_evaluate(baseline, &env, &series, 0, 2, &logbook, &err)) &&
		    DD_EXPECT(t, logbook.count == 2))
		{
			DD_EXPECT(t, logbook.time[0] == 60000 && logbook.price[0] == 110.0 && logbook.elapsed_ms[1] == 120000 &&
			                 logbook.terminal[1]);
			DD_EXPECT(t, fabs(logbook.equity[0] - (log(132.0 / 110.0) - one_way)) < 1e-14);
			DD_EXPECT(t, fabs(logbook.equity[1] - (log(108.0 / 110.0) - 2.0 * one_way)) < 1e-14);
		}
		pa_trade_log_free(&logbook);
		pa_agent_destroy(baseline);
		pa_env_free(&env);
	}
}

static void costed_log(pa_trade_log* log)
{
	pa_trade_log_add(log, 0, 100, 1, 0.003, 0.0005, 0, 0.003, 1.0, 0, false);
	pa_trade_log_add(log, 900000, 100, 0, 0.0, 0.0005, 0, 0.001, 1.0, 1, true);
}

static void market_breakeven(dd_test* t)
{
	pa_trade_log costed;
	pa_metrics paid;
	pa_trade_log_init(&costed, t->alloc);
	costed_log(&costed);
	paid = pa_compute_metrics(&costed, 900000);
	/* Units and the market return are pooled. */
	DD_EXPECT(t, paid.cost_units == 2.0 && fabs(paid.market_return - 0.004) < 1e-15);
	DD_EXPECT_NEAR(t, 0.002, paid.average_win, 1e-15);
	/* The break-even is linear in the units charged, and slippage takes its share. */
	DD_EXPECT_NEAR(t, 30.0, pa_breakeven_cost_bps(&paid, 0.0), 1e-9);
	DD_EXPECT_NEAR(t, 28.0, pa_breakeven_cost_bps(&paid, 1.0), 1e-9);
	/* No nonnegative cost pays once slippage consumes the gross, and a losing gross has none. */
	DD_EXPECT(t, isnan(pa_breakeven_cost_bps(&paid, 16.0)));
	pa_trade_log_add(&costed, 1800000, 100, 1, -0.01, 0.0, 0, -0.01, 0.0, 0, true);
	paid = pa_compute_metrics(&costed, 900000);
	DD_EXPECT(t, isnan(pa_breakeven_cost_bps(&paid, 0.0)));
	DD_EXPECT(t, !costed.failed);
	pa_trade_log_free(&costed);
}

static void market_refused_append(dd_test* t)
{
	char folder[PA_PATH];
	char metrics[PA_PATH];
	pa_trade_log costed;
	pa_metrics paid;
	pa_run_writer failing;
	dd_error err = {DD_OK, {0}};
	if (!pa_test_folder(t, folder))
	{
		return;
	}
	pa_trade_log_init(&costed, t->alloc);
	costed_log(&costed);
	paid = pa_compute_metrics(&costed, 900000);
	pa_trade_log_free(&costed);
	pa_run_writer_init(&failing, t->alloc);
	if (DD_EXPECT_OK(t, pa_run_writer_open(&failing, folder, "write-failure", &err)) &&
	    DD_EXPECT(t, pa_run_writer_write_metrics_header(&failing) && pa_run_writer_ok(&failing)) &&
	    DD_EXPECT(t, pa_run_writer_path(&failing, "metrics.csv", metrics)) &&
	    DD_EXPECT_OK(t, sys_path_set_attributes(dd_string_cstr(metrics), SYS_ATTR_READ_ONLY, &err)))
	{
		const sys_open_mode mode = {SYS_ACCESS_WRITE, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, false};
		sys_file probe = {0};
		/* A privileged account can still write a read-only file; there is no fault to inject then. */
		if (sys_file_open(dd_string_cstr(metrics), mode, &probe, &err) != DD_OK)
		{
			DD_EXPECT(t, !pa_run_writer_append_metrics(&failing, "ensemble", 0, 5.0, -1, &paid));
			/* The run remembers a failed write. */
			DD_EXPECT(t, pa_run_writer_append_learning(&failing, 1, 0.0, 0.0, 0.0) && !pa_run_writer_ok(&failing));
		}
		else
		{
			sys_file_close(&probe);
			dd_test_note(t, "a read-only file is writable here: no refused append to check");
		}
		DD_EXPECT_OK(t, sys_path_set_attributes(dd_string_cstr(metrics), 0, &err));
	}
	pa_run_writer_free(&failing);
	pa_test_folder_remove(t, folder);
}

static void market_elapsed_time(dd_test* t)
{
	pa_trade_log regular;
	pa_trade_log gapped;
	pa_metrics a;
	pa_metrics b;
	pa_trade_log_init(&regular, t->alloc);
	pa_trade_log_init(&gapped, t->alloc);
	for (int32_t i = 0; i < 4; ++i)
	{
		const double gross = i % 2 != 0 ? 0.001 : 0.003;
		pa_trade_log_add(&regular, (int64_t)i * 900000, 100, 1, gross, 0.0001, 0, 0.0, 0.0, i == 0 ? 0 : 1, i == 3);
		pa_trade_log_add(&gapped, (int64_t)i * 900000, 100, 1, gross, 0.0001, 1800000, gross, 0.0, i == 0 ? 0 : 1,
		                 i == 3);
	}
	a = pa_compute_metrics(&regular, 900000);
	b = pa_compute_metrics(&gapped, 900000);
	/* Elapsed time does not change the realised returns; the annual return and Sharpe use the scored time. */
	DD_EXPECT(t, a.net_return == b.net_return);
	DD_EXPECT(t, fabs(b.annual_return * 2.0 - a.annual_return) < 1e-12);
	DD_EXPECT(t, fabs(b.sharpe * sqrt(2.0) - a.sharpe) < 1e-12);
	pa_trade_log_free(&regular);
	pa_trade_log_free(&gapped);
}

static void market_trade_boundaries(dd_test* t)
{
	pa_trade_log log;
	pa_trade_log_init(&log, t->alloc);
	for (int32_t i = 0; i < 3; i += 1)
	{
		pa_trade_log_add(&log, (int64_t)i * 900000, 100, 1, -0.01, 0.002, 900000, -0.01, 4.0, 0, true);
	}
	pa_metrics m = pa_compute_metrics(&log, 900000);
	DD_EXPECT_EQ_I64(t, 3, m.trades);
	DD_EXPECT_NEAR(t, 2.0, m.turnover, 1e-15);
	DD_EXPECT_NEAR(t, 0.036, m.max_drawdown, 1e-15);
	DD_EXPECT_NEAR(t, 0.012, m.average_loss, 1e-15);
	pa_trade_log_clear(&log);
	pa_trade_log_add(&log, 0, 100, 1, 0.003, 0.001, 0, 0.003, 1.0, 0, false);
	pa_trade_log_add(&log, 900000, 100, -1, -0.002, 0.002, 0, 0.002, 2.0, 1, false);
	pa_trade_log_add(&log, 1800000, 100, 0, 0.0, 0.001, 0, 0.0, 1.0, -1, true);
	m = pa_compute_metrics(&log, 900000);
	DD_EXPECT_EQ_I64(t, 2, m.trades);
	DD_EXPECT_NEAR(t, 0.5, m.hit_rate, 1e-15);
	DD_EXPECT_NEAR(t, 0.001, m.average_win, 1e-15);
	DD_EXPECT_NEAR(t, 0.004, m.average_loss, 1e-15);
	DD_EXPECT_NEAR(t, 4.0 / 3.0, m.turnover, 1e-15);
	DD_EXPECT(t, !log.failed);
	pa_trade_log_free(&log);
}

static void market_manifest_precision(dd_test* t)
{
	const double values[] = {12.345678945, 0.123456789012345, 1e-200};
	pa_manifest manifest;
	pa_manifest_init(&manifest, t->alloc);
	for (size_t i = 0; i < sizeof values / sizeof values[0]; i += 1)
	{
		double restored = 0.0;
		pa_manifest_set_real(&manifest, "value", values[i]);
		DD_EXPECT(t, !manifest.failed &&
		                 pa_parse_real(dd_string_cstr(pa_manifest_get(&manifest, "value")), &restored) &&
		                 restored == values[i]);
	}
	pa_manifest_free(&manifest);
}

/* 2200 generic bars, fifteen minutes apart, each with its session: a walk of two folds at 20 bars each. */
static bool write_walk_bars(dd_test* t, const char* path)
{
	pa_series series;
	pa_series_init(&series, t->alloc);
	series.interval_ms = 900000;
	series.generic = true;
	snprintf(series.symbol, sizeof series.symbol, "%s", "OOM");
	bool ready = true;
	for (int32_t i = 0; ready && i < 2200; i += 1)
	{
		const pa_bar bar = candle(INT64_C(1577836800000) + (int64_t)i * 900000, 100.0);
		ready = pa_series_push(&series, &bar) && pa_series_push_session(&series, bar.time / 86400000);
	}
	dd_error err = {DD_OK, {0}};
	ready = DD_EXPECT(t, ready) && DD_EXPECT_OK(t, pa_write_bars(path, &series, &err));
	pa_series_free(&series);
	return ready;
}

static void market_experiment_allocation(dd_test* t)
{
	char folder[PA_PATH];
	char path[PA_PATH];
	if (!pa_test_folder(t, folder) || !pa_test_path(t, folder, "bars.bin", path))
	{
		return;
	}
	if (write_walk_bars(t, path))
	{
		pa_experiment_config config = pa_experiment_config_default();
		snprintf(config.bars_path, sizeof config.bars_path, "%s", path);
		snprintf(config.runs_root, sizeof config.runs_root, "%s", folder);
		snprintf(config.agent, sizeof config.agent, "%s", "long");
		config.train_bars = 20;
		config.test_bars = 20;
		config.gap_bars = 1;
		config.seeds = 1;
		bool reached_seeds = false;
		const uint64_t live = t->tally.live_count;
		for (uint64_t nth = 1; !reached_seeds && nth <= 64; nth += 1)
		{
			dd_tally_refuse_nth(&t->tally, nth);
			dd_error err = {DD_OK, {0}};
			const int32_t code = pa_run_experiment(&config, t->alloc, &err, NULL);
			t->tally.refuse_at = 0;
			DD_EXPECT_EQ_U64(t, live, t->tally.live_count);
			reached_seeds = strstr(err.text, "preparing seeds") != NULL;
			if (reached_seeds)
			{
				DD_EXPECT_EQ_I64(t, 2, code);
				DD_EXPECT_STATUS(t, DD_NO_MEMORY, err.status);
			}
		}
		DD_EXPECT(t, reached_seeds);
	}
	pa_test_folder_remove(t, folder);
}

static void market_run_equity(dd_test* t)
{
	char folder[PA_PATH];
	char path[PA_PATH];
	if (!pa_test_folder(t, folder))
	{
		return;
	}
	pa_series series;
	if (test_series(t, &series, true))
	{
		char hash[17];
		char manifest[64];
		double equity[4];
		int8_t positions[4];
		dd_error err = {DD_OK, {0}};
		pa_hex64(pa_hash_bars(&series), hash);
		snprintf(manifest, sizeof manifest, "data_hash=%s\n", hash);
		if (pa_test_path(t, folder, "manifest.txt", path))
		{
			DD_EXPECT_OK(t, pa_write_file(path, pa_bytes(manifest, strlen(manifest)), &err));
		}
		const char* rows[] = {
			"time,price,position,gross,cost,equity\n1710181800000,104,1,0.001,0,0.001\n",
			"wrong,header\n1710181800000,104,1,0.001,0,0.001\n",
			"time,price,position,gross,cost,equity\n1710181800000junk,104,256,0,0,nonsense\n",
			"time,price,position,gross,cost,equity\n1710181800000,104,1,0,0,NaN\n",
			"time,price,position,gross,cost,equity\n1710181800000,104,256,0,0,0\n",
			"time,price,position,gross,cost,equity\n1710181800000,104,1,0,0,nonsense\n",
			"time,price,position,gross,cost,equity\n1710181800000,104,1,0,0,0\nbad\n",
			"time,price,position,gross,cost,equity\n1710181800001,104,1,0,0,0\n",
			"time,price,position,gross,cost,equity\n1710181800000,104,1,0,0,0\n1710181800000,104,1,0,0,0\n",
			"time,price,position,gross,cost,equity\n",
		};
		for (size_t i = 0; i < sizeof rows / sizeof rows[0]; i += 1)
		{
			if (pa_test_path(t, folder, "equity.csv", path))
			{
				DD_EXPECT_OK(t, pa_write_file(path, pa_bytes(rows[i], strlen(rows[i])), &err));
				if (i == 0)
				{
					DD_EXPECT_OK(t, pa_read_run_equity(folder, &series, equity, positions, &err));
					DD_EXPECT(t, isnan(equity[0]) && positions[0] == -2 && equity[2] == 0.001 && positions[2] == 1);
					snprintf(series.market.currency, sizeof series.market.currency, "%s", "EUR");
					DD_EXPECT_STATUS(t, DD_CHANGED, pa_read_run_equity(folder, &series, equity, positions, &err));
					snprintf(series.market.currency, sizeof series.market.currency, "%s", "USD");
				}
				else
				{
					DD_EXPECT_STATUS(t, DD_MALFORMED, pa_read_run_equity(folder, &series, equity, positions, &err));
				}
			}
		}
		/* A second data_hash, even an equal one, makes the record ambiguous. */
		char repeated[96];
		snprintf(repeated, sizeof repeated, "data_hash=%s\n data_hash = %s\n", hash, hash);
		if (pa_test_path(t, folder, "manifest.txt", path) &&
		    DD_EXPECT_OK(t, pa_write_file(path, pa_bytes(repeated, strlen(repeated)), &err)) &&
		    pa_test_path(t, folder, "equity.csv", path) &&
		    DD_EXPECT_OK(t, pa_write_file(path, pa_bytes(rows[0], strlen(rows[0])), &err)))
		{
			DD_EXPECT_STATUS(t, DD_MALFORMED, pa_read_run_equity(folder, &series, equity, positions, &err));
			DD_EXPECT(t, strstr(err.text, "repeats the key data_hash") != NULL);
		}
	}
	pa_series_free(&series);
	pa_test_folder_remove(t, folder);
}

static void market_binance_csv(dd_test* t)
{
	char folder[PA_PATH];
	char path[PA_PATH];
	if (!pa_test_folder(t, folder) || !pa_test_path(t, folder, "input.csv", path))
	{
		return;
	}
	const char* klines[] = {
		"1577836800000,100,101,99,100,10,1577836859999,1000,10,5,0\n",
		"1577836860000,100,101,99,nan,10,1577836919999,1000,10,5,0\n",
		"1577836860000,100,101,99,100junk,10,1577836919999,1000,10,5,0\n",
		"1577836860000,100,99,101,100,10,1577836919999,1000,10,5,0\n",
		"1577836860000,100,101,99,100,10,1577836919999,1000,2147483648,5,0\n",
		"1577836860000.5,100,101,99,100,10,1577836919999,1000,10,5,0\n",
		"1577836860000,100,101,99,100,10,1577836919999,1000,10,5,\n",
		/* A ten-minute kline, and a one-minute kline opening half a minute late, would each be credited whole to
	       the one-minute bar they open in. */
		"1577836860000,100,101,99,100,10,1577837459999,1000,10,5,0\n",
		"1577836890000,100,101,99,100,10,1577836949999,1000,10,5,0\n",
	};
	dd_error err = {DD_OK, {0}};
	for (size_t i = 0; i < sizeof klines / sizeof klines[0]; i += 1)
	{
		pa_text csv;
		pa_text_init(&csv, t->alloc);
		pa_text_cstr(&csv, klines[0]);
		if (i != 0)
		{
			pa_text_cstr(&csv, klines[i]);
		}
		DD_EXPECT_OK(t, pa_write_file(path, pa_bytes(csv.p, csv.len), &err));
		pa_text_free(&csv);
		pa_builder builder;
		pa_builder_init(&builder, 60000, t->alloc);
		size_t rows = 0;
		DD_EXPECT_STATUS(t, i == 0 ? DD_OK : DD_INVALID_ARGUMENT, pa_load_klines_csv(path, &builder, &rows, &err));
		DD_EXPECT_EQ_U64(t, 1, rows);
		pa_builder_free(&builder);
	}
	const char* trades[] = {
		"1,100,1,100,1577836800000,false\n",     "1,NaN,1,100,1577836800000,false\n",
		"1,100,1,100,1577836800000,maybe\n",     "1,100,-1,100,1577836800000,false\n",
		"1,100,1,100,1577836800000junk,false\n",
	};
	for (size_t i = 0; i < sizeof trades / sizeof trades[0]; i += 1)
	{
		DD_EXPECT_OK(t, pa_write_file(path, pa_bytes(trades[i], strlen(trades[i])), &err));
		pa_builder builder;
		pa_builder_init(&builder, 60000, t->alloc);
		size_t rows = 0;
		DD_EXPECT_STATUS(t, i == 0 ? DD_OK : DD_INVALID_ARGUMENT, pa_load_trades_csv(path, &builder, &rows, &err));
		DD_EXPECT_EQ_U64(t, i == 0 ? 1 : 0, rows);
		pa_builder_free(&builder);
	}
	/* Inside an hour bar a ten-minute kline would fit, but a file's klines all span what its first one does. */
	const char* mixed = "1577836800000,100,101,99,100,10,1577836859999,1000,10,5,0\n"
						"1577836860000,100,101,99,100,10,1577837459999,1000,10,5,0\n";
	DD_EXPECT_OK(t, pa_write_file(path, pa_bytes(mixed, strlen(mixed)), &err));
	pa_builder hourly;
	pa_builder_init(&hourly, 3600000, t->alloc);
	size_t mixed_rows = 0;
	if (DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pa_load_klines_csv(path, &hourly, &mixed_rows, &err)))
	{
		DD_EXPECT(t, strstr(err.text, "unlike the file's first kline") != NULL);
	}
	DD_EXPECT_EQ_U64(t, 1, mixed_rows);
	pa_builder_free(&hourly);
	/* Two klines in one two-minute bar whose trades together pass an int32 are refused, not wrapped. */
	const char* crowded = "1577836800000,100,101,99,100,10,1577836859999,1000,2147483647,5,0\n"
						  "1577836860000,100,101,99,100,10,1577836919999,1000,1,5,0\n";
	DD_EXPECT_OK(t, pa_write_file(path, pa_bytes(crowded, strlen(crowded)), &err));
	pa_builder builder;
	pa_builder_init(&builder, 120000, t->alloc);
	size_t rows = 0;
	DD_EXPECT_STATUS(t, DD_TOO_LARGE, pa_load_klines_csv(path, &builder, &rows, &err));
	pa_builder_free(&builder);
	pa_test_folder_remove(t, folder);
}

/* Whether two builders hold the same bars, bit for bit. */
static bool same_bars(const pa_builder* a, const pa_builder* b)
{
	return a->count == b->count && (a->count == 0 || memcmp(a->bars, b->bars, a->count * sizeof(pa_bar)) == 0);
}

/* Writes text as the file at path, then loads it into b as klines or as trades. */
static dd_status load_text(const char* path, const char* text, bool klines, pa_builder* b, size_t* rows, dd_error* err)
{
	const dd_status st = pa_write_file(path, pa_bytes(text, strlen(text)), err);
	if (st != DD_OK)
	{
		return st;
	}
	return klines ? pa_load_klines_csv(path, b, rows, err) : pa_load_trades_csv(path, b, rows, err);
}

/* Binance's spot archives from 2025 state microseconds, and the importer reads every archive in the milliseconds the bar
   builder counts in. The same instants in either unit make the same bars, a daily archive in microseconds joins a monthly
   one in milliseconds, and a file whose stamps are in neither unit, or in both, is refused by name. */
static void market_binance_units(dd_test* t)
{
	char folder[PA_PATH];
	char path[PA_PATH];
	if (!pa_test_folder(t, folder) || !pa_test_path(t, folder, "input.csv", path))
	{
		return;
	}
	static const char trades_us[] = "id,price,qty,quoteQty,time,isBuyerMaker,isBestMatch\n"
									"1,100,1,100,1735689600123456,false,true\n"
									"2,101,2,202,1735689600999999,true,false\n"
									"3,102,1,102,1735689660000000,false,true\n";
	static const char trades_ms[] = "1,100,1,100,1735689600123,false,true\n"
									"2,101,2,202,1735689600999,true,false\n"
									"3,102,1,102,1735689660000,false,true\n";
	static const char klines_us[] = "1735689600000000,100,101,99,100,10,1735689659999999,1000,10,5,500,0\n"
									"1735689660000000,100,101,99,100,10,1735689719999999,1000,10,5,500,0\n";
	static const char klines_ms[] = "1735689600000,100,101,99,100,10,1735689659999,1000,10,5,500,0\n"
									"1735689660000,100,101,99,100,10,1735689719999,1000,10,5,500,0\n";
	static const char monthly_ms[] = "1735603200000,100,101,99,100,10,1735603259999,1000,10,5,500,0\n"
									 "1735603260000,100,101,99,100,10,1735603319999,1000,10,5,500,0\n";
	dd_error err = {DD_OK, {0}};
	size_t rows = 0;
	pa_builder us;
	pa_builder ms;
	pa_builder_init(&us, 60000, t->alloc);
	pa_builder_init(&ms, 60000, t->alloc);
	if (DD_EXPECT_OK(t, load_text(path, trades_us, false, &us, &rows, &err)) && DD_EXPECT_EQ_U64(t, 3, rows) &&
	    DD_EXPECT_OK(t, load_text(path, trades_ms, false, &ms, &rows, &err)) && DD_EXPECT_EQ_U64(t, 3, rows))
	{
		pa_builder_finish(&us);
		pa_builder_finish(&ms);
		DD_EXPECT_EQ_U64(t, 2, us.count);
		DD_EXPECT(t, same_bars(&us, &ms));
	}
	pa_builder_free(&us);
	pa_builder_free(&ms);

	/* Klines in microseconds keep their native interval in milliseconds, and make the bars of the same klines in ms. */
	pa_builder_init(&us, 60000, t->alloc);
	pa_builder_init(&ms, 60000, t->alloc);
	if (DD_EXPECT_OK(t, load_text(path, klines_us, true, &us, &rows, &err)))
	{
		DD_EXPECT_EQ_I64(t, 60000, pa_kline_interval_ms(path, t->alloc));
	}
	if (DD_EXPECT_OK(t, load_text(path, klines_ms, true, &ms, &rows, &err)))
	{
		DD_EXPECT_EQ_I64(t, 60000, pa_kline_interval_ms(path, t->alloc));
		pa_builder_finish(&us);
		pa_builder_finish(&ms);
		DD_EXPECT(t, same_bars(&us, &ms) && us.count == 2);
	}
	pa_builder_free(&us);
	pa_builder_free(&ms);

	/* A monthly archive in milliseconds, then a daily one in microseconds, is the same series as both in milliseconds; the
	   1438 minutes between them are filled as any hole inside the limit is. */
	pa_builder mixed;
	pa_builder plain;
	pa_builder_init(&mixed, 60000, t->alloc);
	pa_builder_init(&plain, 60000, t->alloc);
	if (DD_EXPECT_OK(t, load_text(path, monthly_ms, true, &mixed, &rows, &err)) &&
	    DD_EXPECT_OK(t, load_text(path, klines_us, true, &mixed, &rows, &err)) &&
	    DD_EXPECT_OK(t, load_text(path, monthly_ms, true, &plain, &rows, &err)) &&
	    DD_EXPECT_OK(t, load_text(path, klines_ms, true, &plain, &rows, &err)))
	{
		pa_builder_finish(&mixed);
		pa_builder_finish(&plain);
		DD_EXPECT_EQ_U64(t, 1442, mixed.count);
		DD_EXPECT(t, same_bars(&mixed, &plain));
	}
	pa_builder_free(&mixed);
	pa_builder_free(&plain);

	/* A file that mixes the units, and a timestamp that is neither 13 nor 16 digits, are refused by name. The first row
	   sets the file's unit; a seconds or nanosecond stamp is never read as a millisecond one shifted by 1000 or 1e6. */
	static const char* const refused_trades[] = {
		"1,100,1,100,1735689600123,false,true\n2,101,2,202,1735689600999999,true,false\n",
		"1,100,1,100,1735689600,false,true\n",
		"1,100,1,100,1735689600123456789,false,true\n",
		"1,100,1,100,1735689600123.5,false,true\n",
	};
	for (size_t i = 0; i < sizeof refused_trades / sizeof refused_trades[0]; i += 1)
	{
		pa_builder_init(&us, 60000, t->alloc);
		rows = 0;
		if (DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, load_text(path, refused_trades[i], false, &us, &rows, &err)))
		{
			DD_EXPECT(t, strstr(err.text, "neither 13-digit milliseconds nor 16-digit microseconds") != NULL);
		}
		DD_EXPECT_EQ_U64(t, i == 0 ? 1 : 0, rows);
		pa_builder_free(&us);
	}
	const char* refused_klines[] = {
		"1735689600000000,100,101,99,100,10,1735689659999,1000,10,5,500,0\n",
		"1735689600,100,101,99,100,10,1735689659,1000,10,5,500,0\n",
	};
	for (size_t i = 0; i < sizeof refused_klines / sizeof refused_klines[0]; i += 1)
	{
		pa_builder_init(&us, 60000, t->alloc);
		rows = 0;
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, load_text(path, refused_klines[i], true, &us, &rows, &err));
		DD_EXPECT_EQ_U64(t, 0, rows);
		pa_builder_free(&us);
	}
	pa_test_folder_remove(t, folder);
}

/* A hole of 400000 bars or more is refused with DD_LIMIT, where a shorter one is filled with flat bars; it is never joined
   as one step, which would credit a return across the hole to a single bar. */
static void market_binance_gap(dd_test* t)
{
	char folder[PA_PATH];
	char path[PA_PATH];
	if (!pa_test_folder(t, folder) || !pa_test_path(t, folder, "gap.csv", path))
	{
		return;
	}
	const int64_t start = INT64_C(1735689600000);
	const int64_t minute = INT64_C(60000);
	char text[256];
	dd_error err = {DD_OK, {0}};
	size_t rows = 0;
	pa_builder b;

	snprintf(text, sizeof text, "1,100,1,100,%" PRId64 ",false\n2,101,1,101,%" PRId64 ",false\n", start,
	         start + 400000 * minute);
	pa_builder_init(&b, minute, t->alloc);
	if (DD_EXPECT_OK(t, load_text(path, text, false, &b, &rows, &err)))
	{
		pa_builder_finish(&b);
		DD_EXPECT(t, rows == 2 && b.count == 400001 && b.bars[400000].filled == 0 && b.bars[1].filled == 1);
	}
	pa_builder_free(&b);

	snprintf(text, sizeof text, "1,100,1,100,%" PRId64 ",false\n2,101,1,101,%" PRId64 ",false\n", start,
	         start + 400001 * minute);
	pa_builder_init(&b, minute, t->alloc);
	if (DD_EXPECT_STATUS(t, DD_LIMIT, load_text(path, text, false, &b, &rows, &err)))
	{
		DD_EXPECT(t, strstr(err.text, "reaches the 400000-bar fill limit") != NULL);
	}
	pa_builder_free(&b);

	snprintf(text, sizeof text,
	         "1735689600000,100,101,99,100,10,1735689659999,1000,10,5,500,0\n"
	         "%" PRId64 ",100,101,99,100,10,%" PRId64 ",1000,10,5,500,0\n",
	         start + 400001 * minute, start + 400002 * minute - 1);
	pa_builder_init(&b, minute, t->alloc);
	DD_EXPECT_STATUS(t, DD_LIMIT, load_text(path, text, true, &b, &rows, &err));
	pa_builder_free(&b);
	pa_test_folder_remove(t, folder);
}

/* The episode's liquidation is charged in the reward and in the cost log for every bar format. A learner holding into the
   end of an episode is charged what the log records, so the reward and the log agree for Binance as for generic data. */
static void market_terminal_reward(dd_test* t)
{
	for (int32_t format = 0; format < 2; format += 1)
	{
		pa_bar bars[] = {candle(0, 100.0), candle(900000, 101.0), candle(1800000, 102.0), candle(2700000, 103.0)};
		pa_series series = {.bars = bars, .count = 4, .interval_ms = 900000, .generic = format == 1, .alloc = t->alloc};
		double inputs[4] = {0};
		pa_features features = {.columns = 1, .data = inputs};
		const pa_env_config config = pa_env_config_default();
		pa_env env;
		dd_error err = {DD_OK, {0}};
		if (DD_EXPECT_OK(t, pa_env_init(&env, &series, &features, &config, &err)))
		{
			bool done = false;
			pa_env_reset(&env, 0, 2);
			const double entry = pa_env_step(&env, pa_position_to_action(1), &done);
			DD_EXPECT(t, !done && env.last_cost == env.cost_per_unit);
			DD_EXPECT(t, fabs(entry - (log(101.0 / 100.0) - env.cost_per_unit)) < 1e-12);
			const double last = pa_env_step(&env, pa_position_to_action(1), &done);
			DD_EXPECT(t, done && env.position == 0 && env.last_units == 1.0);
			DD_EXPECT(t, env.last_cost == env.cost_per_unit && fabs(last - (env.last_gross - env.last_cost)) < 1e-14);
			pa_env_free(&env);
		}
	}
}

/* The number of runs under root that list shows. */
static size_t count_runs(dd_test* t, const char* root)
{
	pa_names runs;
	pa_names_init(&runs, t->alloc);
	pa_list_runs(root, &runs);
	const size_t count = runs.count;
	pa_names_free(&runs);
	return count;
}

/* list, report and verify take a run as complete by its manifest, so the manifest is published whole, never over another,
   and as a file a run is complete by: a staged one a crash left behind is not published over, and does not complete it. */
static void market_manifest_publication(dd_test* t)
{
	char folder[PA_PATH];
	char manifest[PA_PATH];
	char staged[PA_PATH];
	pa_run_writer writer;
	pa_run_writer stale;
	dd_error err = {DD_OK, {0}};
	if (!pa_test_folder(t, folder))
	{
		return;
	}
	pa_run_writer_init(&writer, t->alloc);
	if (DD_EXPECT_OK(t, pa_run_writer_open(&writer, folder, "complete", &err)) &&
	    DD_EXPECT(t, pa_run_writer_path(&writer, "manifest.txt", manifest)))
	{
		DD_EXPECT_EQ_U64(t, 0, count_runs(t, folder));
		pa_manifest_set(&writer.manifest, "agent", "long");
		pa_manifest_set(&writer.manifest, "folds", "2");
		DD_EXPECT(t, pa_run_writer_write_manifest(&writer));
		DD_EXPECT_EQ_U64(t, 1, count_runs(t, folder));
		DD_EXPECT(t, pa_path_exists(manifest));
		uint8_t* bytes = NULL;
		size_t size = 0;
		if (DD_EXPECT_OK(t, pa_read_file(manifest, t->alloc, &bytes, &size, &err)))
		{
			DD_EXPECT(t, size == 19 && memcmp(bytes, "agent=long\nfolds=2\n", 19) == 0);
			dd_free(t->alloc, bytes, size + 1);
		}
		pa_manifest_set(&writer.manifest, "folds", "9");
		DD_EXPECT(t, !pa_run_writer_write_manifest(&writer));
		DD_EXPECT(t, pa_run_writer_path(&writer, "manifest.txt.part", staged) && !pa_path_exists(staged));
	}
	pa_run_writer_free(&writer);

	pa_run_writer_init(&stale, t->alloc);
	char stale_manifest[PA_PATH];
	if (DD_EXPECT_OK(t, pa_run_writer_open(&stale, folder, "interrupted", &err)) &&
	    DD_EXPECT(t, pa_run_writer_path(&stale, "manifest.txt.part", staged)) &&
	    DD_EXPECT(t, pa_run_writer_path(&stale, "manifest.txt", stale_manifest)) &&
	    DD_EXPECT_OK(t, pa_write_file(staged, pa_bytes("agent=lo", 8), &err)))
	{
		pa_manifest_set(&stale.manifest, "agent", "long");
		DD_EXPECT(t, !pa_run_writer_write_manifest(&stale));
		DD_EXPECT(t, !pa_path_exists(stale_manifest));
	}
	pa_run_writer_free(&stale);
	DD_EXPECT_EQ_U64(t, 1, count_runs(t, folder));
	pa_test_folder_remove(t, folder);
}

/* Every allocation of a walk is refused in turn, the walk's own count taken from a run that is not refused. A refused walk
   must leave no run that list shows, since its manifest is the last thing a run writes; a walk that still completes must
   leave exactly one. */
static void market_failed_walk(dd_test* t)
{
	char folder[PA_PATH];
	char path[PA_PATH];
	if (!pa_test_folder(t, folder) || !pa_test_path(t, folder, "bars.bin", path))
	{
		return;
	}
	if (write_walk_bars(t, path))
	{
		pa_experiment_config config = pa_experiment_config_default();
		snprintf(config.bars_path, sizeof config.bars_path, "%s", path);
		snprintf(config.agent, sizeof config.agent, "%s", "long");
		config.train_bars = 100;
		config.test_bars = 200;
		config.gap_bars = 1;
		config.seeds = 1;
		char root[PA_PATH];
		if (pa_test_path(t, folder, "unrefused", root))
		{
			snprintf(config.runs_root, sizeof config.runs_root, "%s", root);
			const uint64_t asked = t->tally.asked;
			dd_error err = {DD_OK, {0}};
			DD_EXPECT(t, pa_run_experiment(&config, t->alloc, &err, NULL) != 2);
			const uint64_t allocations = t->tally.asked - asked;
			DD_EXPECT(t, allocations > 0 && count_runs(t, root) == 1);
			const uint64_t live = t->tally.live_count;
			uint64_t refused = 0;
			for (uint64_t nth = 1; nth <= allocations; nth += 1)
			{
				char each[PA_PATH];
				char name[32];
				snprintf(name, sizeof name, "refused-%" PRIu64, nth);
				if (!pa_test_path(t, folder, name, each))
				{
					break;
				}
				snprintf(config.runs_root, sizeof config.runs_root, "%s", each);
				dd_tally_refuse_nth(&t->tally, nth);
				err = (dd_error){DD_OK, {0}};
				const int32_t code = pa_run_experiment(&config, t->alloc, &err, NULL);
				t->tally.refuse_at = 0;
				DD_EXPECT_EQ_U64(t, live, t->tally.live_count);
				if (code == 2)
				{
					refused += 1;
					DD_EXPECT_EQ_U64(t, 0, count_runs(t, each));
				}
				else
				{
					DD_EXPECT_EQ_U64(t, 1, count_runs(t, each));
				}
			}
			DD_EXPECT(t, refused > 0);
		}
	}
	pa_test_folder_remove(t, folder);
}

/* A walk needs a gap of at least one bar. With none, a window's last decision earns its return onto the next window's first
   bar, so the refusal happens before any run directory exists. */
static void market_walk_gap(dd_test* t)
{
	char folder[PA_PATH];
	char path[PA_PATH];
	if (!pa_test_folder(t, folder) || !pa_test_path(t, folder, "bars.bin", path))
	{
		return;
	}
	if (write_walk_bars(t, path))
	{
		pa_experiment_config config = pa_experiment_config_default();
		snprintf(config.bars_path, sizeof config.bars_path, "%s", path);
		snprintf(config.agent, sizeof config.agent, "%s", "long");
		config.train_bars = 20;
		config.test_bars = 20;
		config.seeds = 1;
		const int32_t gaps[] = {0, -1};
		const char* names[] = {"zero", "negative"};
		for (size_t i = 0; i < 2; i += 1)
		{
			char root[PA_PATH];
			if (!pa_test_path(t, folder, names[i], root))
			{
				break;
			}
			snprintf(config.runs_root, sizeof config.runs_root, "%s", root);
			config.gap_bars = gaps[i];
			dd_error err = {DD_OK, {0}};
			DD_EXPECT_EQ_I64(t, 2, pa_run_experiment(&config, t->alloc, &err, NULL));
			DD_EXPECT(t, strstr(err.text, "--gap must be at least 1 bar") != NULL);
			DD_EXPECT(t, !pa_path_exists(root));
		}
	}
	pa_test_folder_remove(t, folder);
}

/* Settings are chosen on validation, so no validation bar may be a bar any fold is tested on, in this fold or another.
   Without validation the test windows run on from each other. */
static void market_folds_disjoint(dd_test* t)
{
	pa_experiment_config config = pa_experiment_config_default();
	config.train_bars = 100;
	config.test_bars = 40;
	config.gap_bars = 5;
	const int32_t valids[] = {0, 10, 40, 90};
	for (size_t v = 0; v < sizeof valids / sizeof valids[0]; v += 1)
	{
		config.valid_bars = valids[v];
		pa_fold* folds = NULL;
		size_t count = 0;
		dd_error err = {DD_OK, {0}};
		DD_EXPECT_STATUS(t, DD_OK, pa_make_folds(&config, 7, 1000, t->alloc, &folds, &count, &err));
		DD_EXPECT(t, count >= 3);
		for (size_t i = 0; i < count; i += 1)
		{
			DD_EXPECT(t, folds[i].train_end + 5 <= folds[i].test_start && folds[i].test_end <= 1000);
			if (i > 0)
			{
				const int32_t apart = valids[v] == 0 ? 0 : valids[v] + 10;
				DD_EXPECT_EQ_I64(t, folds[i - 1].test_end + apart, folds[i].test_start);
			}
			for (size_t k = 0; valids[v] > 0 && k < count; k += 1)
			{
				DD_EXPECT(t, folds[i].valid_end + 5 <= folds[k].test_start ||
				                 folds[k].test_end + 5 <= folds[i].valid_start);
			}
		}
		if (folds != NULL)
		{
			dd_free(t->alloc, folds, count * sizeof(pa_fold));
		}
	}
}

/* The second field of the second line of text. */
static dd_string second_field_of_second_line(const char* text, size_t len)
{
	size_t i = 0;
	size_t from = 0;
	size_t to = 0;
	dd_string none = {NULL, 0};
	while (i < len && text[i] != '\n')
	{
		++i;
	}
	if (i == len)
	{
		return none;
	}
	++i;
	while (i < len && text[i] != ',' && text[i] != '\n')
	{
		++i;
	}
	if (i == len || text[i] != ',')
	{
		return none;
	}
	from = i + 1;
	to = from;
	while (to < len && text[to] != ',' && text[to] != '\n')
	{
		++to;
	}
	return dd_string_make((const uint8_t*)text + from, to - from);
}

static void market_tiny_price(dd_test* t)
{
	char folder[PA_PATH];
	char equity[PA_PATH];
	pa_trade_log tiny;
	pa_run_writer writer;
	dd_error err = {DD_OK, {0}};
	if (!pa_test_folder(t, folder))
	{
		return;
	}
	pa_trade_log_init(&tiny, t->alloc);
	pa_trade_log_add(&tiny, INT64_C(1709933400000), 1e-12, 0, 0.0, 0.0, 900000, 0.0, 0.0, 0, true);
	pa_run_writer_init(&writer, t->alloc);
	if (DD_EXPECT_OK(t, pa_run_writer_open(&writer, folder, "tiny-price", &err)) &&
	    DD_EXPECT(t, pa_run_writer_write_equity(&writer, &tiny)) &&
	    DD_EXPECT(t, pa_run_writer_path(&writer, "equity.csv", equity)))
	{
		uint8_t* bytes = NULL;
		size_t size = 0;
		if (DD_EXPECT_OK(t, pa_read_file(equity, t->alloc, &bytes, &size, &err)))
		{
			double price = 0.0;
			/* A generic price is never rounded to zero. */
			DD_EXPECT(t,
			          pa_parse_real(second_field_of_second_line((const char*)bytes, size), &price) && price == 1e-12);
			dd_free(t->alloc, bytes, size + 1);
		}
	}
	pa_run_writer_free(&writer);
	pa_trade_log_free(&tiny);
	pa_test_folder_remove(t, folder);
}

static void market_legacy_schema(dd_test* t)
{
	char folder[PA_PATH];
	char path[PA_PATH];
	pa_series legacy;
	pa_series restored;
	pa_features features;
	dd_error err = {DD_OK, {0}};
	if (!pa_test_folder(t, folder) || !pa_test_path(t, folder, "legacy.bin", path))
	{
		return;
	}
	memset(&features, 0, sizeof features);
	pa_series_init(&restored, t->alloc);
	if (test_series(t, &legacy, false) && DD_EXPECT_OK(t, pa_write_bars(path, &legacy, &err)) &&
	    DD_EXPECT_OK(t, pa_read_bars(path, &restored, &err)) && DD_EXPECT(t, !restored.generic) &&
	    DD_EXPECT_OK(t, pa_build_features(&restored, &features, &err)))
	{
		/* SPQB v1 keeps the legacy feature schema. */
		DD_EXPECT_EQ_I64(t, 20, features.columns);
	}
	pa_features_free(&features);
	pa_series_free(&restored);
	pa_series_free(&legacy);
	pa_test_folder_remove(t, folder);
}

/* SPQB v1 keeps the rules its writer kept: what the reader would refuse is never written, and a file that breaks them
   is refused when read. */
static void market_v1_bars(dd_test* t)
{
	char folder[PA_PATH];
	char path[PA_PATH];
	char invalid[PA_PATH];
	char patched[PA_PATH];
	pa_series series;
	dd_error err = {DD_OK, {0}};
	if (!pa_test_folder(t, folder) || !pa_test_path(t, folder, "bars.bin", path) ||
	    !pa_test_path(t, folder, "invalid.bin", invalid) || !pa_test_path(t, folder, "patched.bin", patched))
	{
		return;
	}
	if (test_series(t, &series, false))
	{
		/* The header holds a symbol of 64 bytes at most. */
		(void)snprintf(series.symbol, sizeof series.symbol, "%065d", 0);
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pa_write_bars(invalid, &series, &err));
		DD_EXPECT(t, !pa_path_exists(invalid));
		(void)snprintf(series.symbol, sizeof series.symbol, "%s", "TEST");

		series.bars[1].trades = -1;
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pa_write_bars(invalid, &series, &err));
		DD_EXPECT(t, !pa_path_exists(invalid));
		series.bars[1].trades = 0;

		/* The first record follows the 28-byte header and the symbol, and starts with its time. */
		uint8_t* bytes = NULL;
		size_t size = 0;
		if (DD_EXPECT_OK(t, pa_write_bars(path, &series, &err)) &&
		    DD_EXPECT_OK(t, pa_read_file(path, t->alloc, &bytes, &size, &err)))
		{
			if (DD_EXPECT_EQ_U64(t, 32 + 4 * sizeof(pa_bar), size))
			{
				const int64_t negative = -900000;
				memcpy(bytes + 32, &negative, sizeof negative);
				DD_EXPECT_OK(t, pa_write_file(patched, (dd_view_u8){bytes, size}, &err));
				pa_series restored;
				pa_series_init(&restored, t->alloc);
				DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pa_read_bars(patched, &restored, &err));
				pa_series_free(&restored);
			}
			dd_free(t->alloc, bytes, size + 1);
		}
	}
	pa_series_free(&series);
	pa_test_folder_remove(t, folder);
}

static const dd_test_case market_cases[] = {
	{"generic_bars", market_generic_bars},
	{"shuffled_returns", market_shuffled_returns},
	{"daily_levels", market_daily_levels},
	{"price_only_agents", market_price_only_agents},
	{"next_open", market_next_open},
	{"breakeven", market_breakeven},
	{"refused_append", market_refused_append},
	{"elapsed_time", market_elapsed_time},
	{"tiny_price", market_tiny_price},
	{"legacy_schema", market_legacy_schema},
	{"v1_bars", market_v1_bars},
	{"trade_boundaries", market_trade_boundaries},
	{"manifest_precision", market_manifest_precision},
	{"experiment_allocation", market_experiment_allocation},
	{"run_equity", market_run_equity},
	{"binance_csv", market_binance_csv},
	{"binance_units", market_binance_units},
	{"binance_gap", market_binance_gap},
	{"terminal_reward", market_terminal_reward},
	{"manifest_publication", market_manifest_publication},
	{"failed_walk", market_failed_walk},
	{"walk_gap", market_walk_gap},
	{"folds_disjoint", market_folds_disjoint},
};

extern const dd_test_suite pa_market_suite;
const dd_test_suite pa_market_suite = {"market", market_cases, sizeof market_cases / sizeof market_cases[0]};
