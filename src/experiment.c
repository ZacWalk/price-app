/* experiment.c - the walk-forward experiment. */

#include "experiment.h"

#include <inttypes.h>
#include <stdio.h>

#ifndef PRICE_DEPENDENCY_MANIFEST_SHA256
#define PRICE_DEPENDENCY_MANIFEST_SHA256 "unknown"
#endif
#ifndef PRICE_MLP_REVISION
#define PRICE_MLP_REVISION "unknown"
#endif

pa_experiment_config pa_experiment_config_default(void)
{
	pa_experiment_config c;
	memset(&c, 0, sizeof c);
	snprintf(c.bars_path, sizeof c.bars_path, "%s", "data/bars/bars.bin");
	snprintf(c.agent, sizeof c.agent, "%s", "dqn");
	snprintf(c.runs_root, sizeof c.runs_root, "%s", "runs");
	c.train_bars = 40000;
	c.valid_bars = 0;
	c.test_bars = 10000;
	c.gap_bars = 2000;
	c.episode_bars = 3600;
	c.epochs = 2;
	c.seeds = 3;
	c.base_seed = 1;
	c.cost_bps = 5.0;
	c.cost_curve[0] = 1.0;
	c.cost_curve[1] = 2.0;
	c.cost_curve[2] = 5.0;
	c.cost_curve[3] = 10.0;
	c.cost_curve_count = 4;
	c.dqn = pa_dqn_config_default();
	c.tabular = pa_tabular_config_default();
	return c;
}

/* A failure as the CLI prints it: "error: " and its text. */
static int32_t pa_thrown(dd_error* err)
{
	char text[sizeof err->text];
	snprintf(text, sizeof text, "error: %.240s", err->text);
	pa_fail(err, err->status != DD_OK ? err->status : DD_INVALID_ARGUMENT, text);
	return 2;
}

static int32_t pa_refuse(dd_error* err, const char* text)
{
	pa_fail(err, DD_INVALID_ARGUMENT, text);
	return 2;
}

static void pa_say(pa_text* t)
{
	pa_out(pa_text_c(t));
	pa_text_clear(t);
}

/* ---- Folds, training and evaluation ------------------------------------------------------------------------------ */

dd_status pa_make_folds(const pa_experiment_config* config, int32_t first_bar, int32_t last_bar,
                        const dd_allocator* alloc, pa_fold** folds, size_t* count, dd_error* err)
{
	*folds = NULL;
	*count = 0;
	size_t cap = 0;
	int64_t start = first_bar;
	/* A validation window chooses the settings, so it must hold no bar any fold is tested on: the next one starts a gap
	   after this fold's test ends. Without validation the test windows follow each other directly. */
	const int64_t step = config->valid_bars > 0
	                         ? (int64_t)config->valid_bars + config->gap_bars + config->test_bars + config->gap_bars
	                         : config->test_bars;
	for (;;)
	{
		pa_fold f;
		const int64_t train_end = start + config->train_bars;
		/* Validation sits inside its own purge on both sides, so no feature window is shared with either the training
		   or the test data. */
		const int64_t valid_start = train_end + config->gap_bars;
		const int64_t valid_end = valid_start + config->valid_bars;
		const int64_t test_start = valid_end + (config->valid_bars > 0 ? config->gap_bars : 0);
		const int64_t test_end = test_start + config->test_bars;
		if (test_end > last_bar)
		{
			break;
		}
		f.train_start = (int32_t)start;
		f.train_end = (int32_t)train_end;
		f.valid_start = (int32_t)valid_start;
		f.valid_end = (int32_t)valid_end;
		f.test_start = (int32_t)test_start;
		f.test_end = (int32_t)test_end;
		void* p = *folds;
		if (!pa_reserve(alloc, &p, &cap, *count + 1, sizeof(pa_fold)))
		{
			if (*folds != NULL)
			{
				dd_free(alloc, *folds, cap * sizeof(pa_fold));
			}
			*folds = NULL;
			*count = 0;
			return pa_fail(err, DD_NO_MEMORY, "out of memory making folds");
		}
		*folds = (pa_fold*)p;
		(*folds)[*count] = f;
		*count += 1;
		start += step;
	}
	/* Shrunk to the count, so the caller frees what it knows. */
	if (*count != 0 && cap != *count)
	{
		pa_fold* exact = (pa_fold*)dd_alloc(alloc, *count * sizeof(pa_fold));
		if (exact == NULL)
		{
			dd_free(alloc, *folds, cap * sizeof(pa_fold));
			*folds = NULL;
			*count = 0;
			return pa_fail(err, DD_NO_MEMORY, "out of memory making folds");
		}
		memcpy(exact, *folds, *count * sizeof(pa_fold));
		dd_free(alloc, *folds, cap * sizeof(pa_fold));
		*folds = exact;
	}
	return DD_OK;
}

dd_status pa_train_on_fold(pa_agent* learner, pa_env* environment, const pa_fold* f, const pa_experiment_config* config,
                           pa_run_writer* writer, int32_t* episode_counter, dd_error* err)
{
	if (!pa_agent_learns(learner))
	{
		return DD_OK;
	}
	const int32_t span = f->train_end - f->train_start;
	const int32_t episode = config->episode_bars > 0 ? config->episode_bars : span;
	if (span <= 1)
	{
		return DD_OK;
	}
	double state[PA_FEATURES_MAX + 3];
	const int32_t width = environment->state_size;
	for (int32_t epoch = 0; epoch < config->epochs; epoch += 1)
	{
		for (int32_t offset = 0; offset < span - 2;)
		{
			const int32_t start = f->train_start + offset;
			const int32_t length = episode < span - offset ? episode : span - offset;
			const int32_t stop = start + length;
			offset += length;
			/* Do not start the next episode before the preceding liquidation became observable. */
			if (environment->config.next_open && offset < span)
			{
				offset += 1;
			}
			if (stop - start < 2)
			{
				continue;
			}
			pa_env_reset(environment, start, stop);
			pa_agent_begin_episode(learner);

			double total = 0.0;
			int32_t steps = 0;
			bool done = false;
			while (!done)
			{
				memcpy(state, environment->state, (size_t)width * sizeof(double));
				int32_t action = 0;
				dd_status st = pa_agent_act(learner, state, width, false, &action, err);
				if (st != DD_OK)
				{
					return st;
				}
				const double reward = pa_env_step(environment, action, &done);
				st = pa_agent_observe(learner, state, action, reward, environment->state, done, width, err);
				if (st != DD_OK)
				{
					return st;
				}
				total += reward;
				steps += 1;
			}
			*episode_counter += 1;
			if (writer != NULL && steps > 0)
			{
				pa_run_writer_append_learning(writer, *episode_counter, total / (double)steps,
				                              pa_agent_exploration(learner), pa_agent_recent_loss(learner));
			}
		}
		const dd_status st = pa_agent_end_epoch(learner, err);
		if (st != DD_OK)
		{
			return st;
		}
	}
	return DD_OK;
}

dd_status pa_evaluate(pa_agent* learner, pa_env* environment, const pa_series* series, int32_t start, int32_t end,
                      pa_trade_log* book, dd_error* err)
{
	if (end - start < 2)
	{
		return DD_OK;
	}
	pa_env_reset(environment, start, end);
	pa_agent_begin_evaluation(learner, start);
	bool done = false;
	while (!done)
	{
		const int32_t index = environment->t;
		const int32_t previous = environment->position;
		int32_t action = 0;
		const dd_status st = pa_agent_act(learner, environment->state, environment->state_size, true, &action, err);
		if (st != DD_OK)
		{
			return st;
		}
		pa_env_step(environment, action, &done);
		const int32_t execution = index + (environment->config.next_open ? 1 : 0);
		const pa_bar* bar = &series->bars[execution];
		const pa_bar* next = &series->bars[execution + 1];
		const double mark = environment->config.next_open ? bar->open : bar->close;
		const double underlying = environment->config.next_open ? log(next->open) - log(mark)
		                                                        : pa_env_step_return(environment, index);
		const int32_t target = pa_action_to_position(action);
		/* Reattribute the preceding gap to the position that was actually held when it occurred. */
		const double gross = environment->config.next_open ? (double)target * underlying : environment->last_gross;
		pa_trade_log_add(book, bar->time, mark, target, gross, environment->last_cost,
		                 series->generic ? next->time - bar->time : 0, underlying, environment->last_units, previous,
		                 done);
	}
	return book->failed ? pa_fail(err, DD_NO_MEMORY, "out of memory logging trades") : DD_OK;
}

/* ---- Reporting --------------------------------------------------------------------------------------------------- */

/* The median by Sharpe ratio, sorting values in place; zero metrics when there are none. */
static pa_metrics pa_median_by_sharpe(pa_metrics* values, size_t count)
{
	pa_metrics none;
	memset(&none, 0, sizeof none);
	if (count == 0)
	{
		return none;
	}
	for (size_t i = 1; i < count; i += 1)
	{
		const pa_metrics key = values[i];
		size_t j = i;
		while (j > 0 && key.sharpe < values[j - 1].sharpe)
		{
			values[j] = values[j - 1];
			j -= 1;
		}
		values[j] = key;
	}
	return values[count / 2];
}

static void pa_bps_cell(double bps, char cell[16])
{
	if (bps != bps)
	{
		snprintf(cell, 16, "%8s", "-");
	}
	else
	{
		snprintf(cell, 16, "%8.1f", bps);
	}
}

static void pa_print_row(const char* label, const pa_metrics* m, double slippage_bps)
{
	/* A share of a gross that is not positive is undefined; printed as 0% it read as "no cost" on a crossover that had
	   paid 0.19 in costs. */
	char share[16];
	if (m->gross_return > 0.0)
	{
		snprintf(share, sizeof share, "%7.0f%%", m->cost_fraction * 100.0);
	}
	else
	{
		snprintf(share, sizeof share, "%8s", "-");
	}
	/* One cost level hides how close a result sits to zero; b/e is the round trip at which it would be. */
	char cell[16];
	pa_bps_cell(pa_breakeven_cost_bps(m, slippage_bps), cell);
	char buf[320];
	snprintf(buf, sizeof buf, "  %-22s %9.4f %8.2f %9.4f %8.3f %8.4f %s %s\n", label, m->net_return, m->sharpe,
	         m->max_drawdown, m->turnover, m->annual_return, cell, share);
	pa_out(buf);
}

static void pa_print_header(void)
{
	char buf[256];
	snprintf(buf, sizeof buf, "  %-22s %9s %8s %9s %8s %8s %8s %8s\n", "", "net", "sharpe", "maxdd", "turnover",
	         "annual", "b/e bps", "cost%");
	pa_out(buf);
}

static dd_status pa_append_log(pa_trade_log* into, const pa_trade_log* from, size_t begin, size_t end, dd_error* err)
{
	for (size_t i = begin; i < end; i += 1)
	{
		pa_trade_log_add(into, from->time[i], from->price[i], from->position[i], from->gross[i], from->cost[i],
		                 from->elapsed_ms[i], from->market_return[i], from->units[i], from->previous_position[i],
		                 from->terminal[i]);
	}
	return into->failed ? pa_fail(err, DD_NO_MEMORY, "out of memory logging trades") : DD_OK;
}

/* Turnover-matched control: the same position sequence, rotated in time. It keeps exposure, holding periods and cost
   exactly, and destroys only the alignment with returns. The shuffled control asks whether the returns matter; this
   one asks whether being long 15% of a rising market is enough to explain the result on its own. */
static void pa_rotate_positions(const pa_trade_log* book, size_t offset, pa_trade_log* out)
{
	const size_t n = book->count;
	if (n < 3)
	{
		return;
	}
	/* Counter-rotate the book's own returns over every record, keeping each record's position, transition, cost and
	   elapsed time intact. The returns are the ones the book was scored on, so a record at a fold boundary is never
	   given the jump to the next fold's first price, and the last record keeps its return, cost and exposure. */
	for (size_t i = 0; i < n; i += 1)
	{
		const size_t j = (i + n - offset % n) % n;
		pa_trade_log_add(out, book->time[i], book->price[i], book->position[i],
		                 (double)book->position[i] * book->market_return[j], book->cost[i], book->elapsed_ms[i],
		                 book->market_return[j], book->units[i], book->previous_position[i], book->terminal[i]);
	}
}

static double pa_median_eight(double values[8])
{
	for (int i = 1; i < 8; ++i)
	{
		const double key = values[i];
		int j = i;
		while (j > 0 && values[j - 1] > key)
		{
			values[j] = values[j - 1];
			--j;
		}
		values[j] = key;
	}
	return (values[3] + values[4]) * 0.5;
}

dd_status pa_replay_controls(const pa_trade_log* log, const pa_series* series, size_t first, double* rotated,
                             double* shuffled, dd_error* err)
{
	const size_t n = log->count;
	if (!series->generic || n < 9 || first >= series->count || n >= series->count - first)
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "timing controls require at least nine matched OHLCV returns");
	}
	pa_series window = *series;
	window.bars += first;
	window.count = n + 1;
	const dd_allocator* alloc = series->alloc;
	double* returns = dd_alloc(alloc, n * sizeof *returns);
	if (returns == NULL)
	{
		return pa_fail(err, DD_NO_MEMORY, "out of memory measuring timing controls");
	}
	double rotations[8], shuffles[8];
	dd_status st = DD_OK;
	for (size_t k = 0; k < 8 && st == DD_OK; ++k)
	{
		pa_trade_log shifted;
		pa_trade_log_init(&shifted, alloc);
		pa_rotate_positions(log, n * (k + 1) / 9, &shifted);
		if (shifted.failed)
		{
			st = pa_fail(err, DD_NO_MEMORY, "out of memory rotating returns");
		}
		else
		{
			rotations[k] = shifted.equity[n - 1];
			st = pa_shuffled_returns(log->market_return, n, &window, 7 + k, returns, err);
			if (st == DD_OK)
			{
				double net = 0.0;
				for (size_t i = 0; i < n; ++i)
				{
					net += (double)log->position[i] * returns[i] - log->cost[i];
				}
				shuffles[k] = net;
			}
		}
		pa_trade_log_free(&shifted);
	}
	dd_free(alloc, returns, n * sizeof *returns);
	if (st == DD_OK)
	{
		*rotated = pa_median_eight(rotations);
		*shuffled = pa_median_eight(shuffles);
	}
	return st;
}

/* Median over several rotations, so one unlucky offset cannot decide it. */
static dd_status pa_rotated_median(const pa_trade_log* book, int64_t interval_ms, const dd_allocator* alloc,
                                   pa_metrics* out, dd_error* err)
{
	pa_metrics rotations[8];
	for (int32_t k = 1; k <= 8; k += 1)
	{
		const size_t offset = book->count * (size_t)k / 9;
		pa_trade_log rotated;
		pa_trade_log_init(&rotated, alloc);
		pa_rotate_positions(book, offset, &rotated);
		const bool failed = rotated.failed;
		rotations[k - 1] = pa_compute_metrics(&rotated, interval_ms);
		pa_trade_log_free(&rotated);
		if (failed)
		{
			return pa_fail(err, DD_NO_MEMORY, "out of memory rotating positions");
		}
	}
	*out = pa_median_by_sharpe(rotations, 8);
	return DD_OK;
}

static size_t pa_key_runs(const int64_t* keys, size_t n)
{
	size_t count = n == 0 ? 0 : 1;
	for (size_t i = 1; i < n; i += 1)
	{
		if (keys[i] != keys[i - 1])
		{
			count += 1;
		}
	}
	return count;
}

/* Calendar years of the pooled out-of-sample log, or months when it sits in one year. A result carried by one period,
   or fading across them, is the commonest false positive here. Rotating inside each period asks whether timing earned
   it, rather than being exposed to that period's drift. */
static dd_status pa_print_periods(const pa_trade_log* book, int64_t interval_ms, double cost_bps, double slippage_bps,
                                  const dd_allocator* alloc, dd_error* err)
{
	const size_t n = book->count;
	if (n == 0)
	{
		return DD_OK;
	}
	/* 64 bits: a year's month count passes an int32 long before a bar time's year does. */
	int64_t* years = (int64_t*)dd_alloc(alloc, n * sizeof(int64_t));
	int64_t* months = (int64_t*)dd_alloc(alloc, n * sizeof(int64_t));
	if (years == NULL || months == NULL)
	{
		if (years != NULL)
		{
			dd_free(alloc, years, n * sizeof(int64_t));
		}
		if (months != NULL)
		{
			dd_free(alloc, months, n * sizeof(int64_t));
		}
		return pa_fail(err, DD_NO_MEMORY, "out of memory dividing the log into periods");
	}
	for (size_t i = 0; i < n; i += 1)
	{
		const int64_t ms = book->time[i];
		const int64_t days = ms >= 0 ? ms / 86400000 : -((-(ms + 1)) / 86400000) - 1;
		int64_t y = 0;
		int32_t m = 0;
		int32_t d = 0;
		pa_civil_from_days(days, &y, &m, &d);
		years[i] = y;
		months[i] = y * 12 + m - 1;
	}
	dd_status st = DD_OK;
	const bool monthly = pa_key_runs(years, n) < 2;
	const int64_t* key = monthly ? months : years;
	if (pa_key_runs(key, n) >= 2)
	{
		pa_text t;
		pa_text_init(&t, alloc);
		pa_text_cstr(&t, "\nBy calendar ");
		pa_text_cstr(&t, monthly ? "month" : "year");
		pa_text_cstr(&t, " (UTC), ensemble at ");
		pa_text_g(&t, cost_bps);
		pa_text_cstr(&t, " bps; rotated is a timing control inside each period\n");
		pa_say(&t);
		pa_text_free(&t);

		char buf[192];
		snprintf(buf, sizeof buf, "  %-10s %8s %9s %9s %9s %8s\n", "period", "bars", "market", "net", "rotated",
		         "b/e bps");
		pa_out(buf);

		for (size_t from = 0; from < n;)
		{
			size_t to = from;
			while (to < n && key[to] == key[from])
			{
				to += 1;
			}
			pa_trade_log part;
			pa_trade_log_init(&part, alloc);
			pa_metrics rotated = {0};
			pa_metrics m = {0};
			st = pa_append_log(&part, book, from, to, err);
			if (st == DD_OK)
			{
				st = pa_rotated_median(&part, interval_ms, alloc, &rotated, err);
				m = pa_compute_metrics(&part, interval_ms);
			}
			pa_trade_log_free(&part);
			if (st != DD_OK)
			{
				break;
			}

			char label[32];
			if (monthly)
			{
				const int32_t month = (int32_t)pa_floor_mod(key[from], 12);
				snprintf(label, sizeof label, "%04" PRId64 "-%02" PRId32, (key[from] - month) / 12, month + 1);
			}
			else
			{
				snprintf(label, sizeof label, "%04" PRId64, key[from]);
			}
			char cell[16];
			pa_bps_cell(pa_breakeven_cost_bps(&m, slippage_bps), cell);
			snprintf(buf, sizeof buf, "  %-10s %8" PRId64 " %9.4f %9.4f %9.4f %s\n", label, m.bars, m.market_return,
			         m.net_return, rotated.net_return, cell);
			pa_out(buf);
			from = to;
		}
	}
	dd_free(alloc, years, n * sizeof(int64_t));
	dd_free(alloc, months, n * sizeof(int64_t));
	return st;
}

/* ---- The run ----------------------------------------------------------------------------------------------------- */

/* Everything one seed needs to be trained and scored independently. */
typedef struct pa_seed_state
{
	uint64_t seed;
	pa_agent* learner;
	pa_env environment;
	pa_env control_env;
	pa_env alt_envs[PA_COST_CURVE_MAX];
	pa_trade_log alt_logs[PA_COST_CURVE_MAX];
	double* shuffled;
	pa_trade_log log;
	pa_trade_log valid_log;
	pa_trade_log control_log;
	int32_t episode_counter;
} pa_seed_state;

typedef struct pa_experiment
{
	const pa_experiment_config* config;
	const dd_allocator* alloc;
	pa_series series;
	pa_features features;
	bool features_ready;
	pa_env_config base_env;
	pa_fold* folds;
	size_t fold_count;
	double* raw_returns;
	size_t return_count;
	double alt_costs[PA_COST_CURVE_MAX];
	size_t alt_count;
	pa_seed_state* seeds;
	size_t seed_count;
	pa_metrics* agent_results;
	pa_metrics* control_results;
	pa_metrics* valid_results;
	pa_agent* ensemble;
	pa_env ensemble_env;
	pa_env ensemble_valid_env;
	pa_env ensemble_control_env;
	pa_env ensemble_alt_envs[PA_COST_CURVE_MAX];
	pa_trade_log ensemble_alt_logs[PA_COST_CURVE_MAX];
	double* ensemble_shuffled;
	pa_trade_log ensemble_log;
	pa_trade_log ensemble_valid_log;
	pa_trade_log ensemble_control_log;
	pa_run_writer writer;
	pa_text text;
} pa_experiment;

static void pa_experiment_free(pa_experiment* x)
{
	const dd_allocator* alloc = x->alloc;
	for (size_t s = 0; x->seeds != NULL && s < x->seed_count; s += 1)
	{
		pa_seed_state* state = &x->seeds[s];
		pa_agent_destroy(state->learner);
		pa_env_free(&state->environment);
		pa_env_free(&state->control_env);
		for (size_t c = 0; c < PA_COST_CURVE_MAX; c += 1)
		{
			pa_env_free(&state->alt_envs[c]);
			pa_trade_log_free(&state->alt_logs[c]);
		}
		if (state->shuffled != NULL)
		{
			dd_free(alloc, state->shuffled, x->return_count * sizeof(double));
		}
		pa_trade_log_free(&state->log);
		pa_trade_log_free(&state->valid_log);
		pa_trade_log_free(&state->control_log);
	}
	if (x->seeds != NULL)
	{
		dd_free(alloc, x->seeds, x->seed_count * sizeof(pa_seed_state));
	}
	const size_t results = x->seed_count * sizeof(pa_metrics);
	if (x->agent_results != NULL)
	{
		dd_free(alloc, x->agent_results, results + sizeof(pa_metrics));
	}
	if (x->control_results != NULL)
	{
		dd_free(alloc, x->control_results, results);
	}
	if (x->valid_results != NULL)
	{
		dd_free(alloc, x->valid_results, results);
	}
	pa_agent_destroy(x->ensemble);
	pa_env_free(&x->ensemble_env);
	pa_env_free(&x->ensemble_valid_env);
	pa_env_free(&x->ensemble_control_env);
	for (size_t c = 0; c < PA_COST_CURVE_MAX; c += 1)
	{
		pa_env_free(&x->ensemble_alt_envs[c]);
		pa_trade_log_free(&x->ensemble_alt_logs[c]);
	}
	if (x->ensemble_shuffled != NULL)
	{
		dd_free(alloc, x->ensemble_shuffled, x->return_count * sizeof(double));
	}
	pa_trade_log_free(&x->ensemble_log);
	pa_trade_log_free(&x->ensemble_valid_log);
	pa_trade_log_free(&x->ensemble_control_log);
	if (x->raw_returns != NULL)
	{
		dd_free(alloc, x->raw_returns, x->return_count * sizeof(double));
	}
	if (x->folds != NULL)
	{
		dd_free(alloc, x->folds, x->fold_count * sizeof(pa_fold));
	}
	if (x->features_ready)
	{
		pa_features_free(&x->features);
	}
	pa_series_free(&x->series);
	pa_run_writer_free(&x->writer);
	pa_text_free(&x->text);
}

static dd_status pa_make_env(pa_experiment* x, double bps, pa_env* out, dd_error* err)
{
	pa_env_config cfg = x->base_env;
	cfg.cost_bps = bps;
	return pa_env_init(out, &x->series, &x->features, &cfg, err);
}

static double* pa_return_array(pa_experiment* x)
{
	return (double*)dd_alloc(x->alloc, (x->return_count != 0 ? x->return_count : 1) * sizeof(double));
}

/* The learner, once per seed, plus its controls. Seeds are trained side by side rather than one after another so the
   fold's ensemble can be scored on the same held-out window the individual seeds saw. */
static int32_t pa_prepare_seeds(pa_experiment* x, dd_error* err)
{
	const pa_experiment_config* config = x->config;
	const size_t n = (size_t)config->seeds;
	x->seeds = (pa_seed_state*)dd_alloc(x->alloc, n * sizeof(pa_seed_state));
	x->agent_results = (pa_metrics*)dd_alloc(x->alloc, (n + 1) * sizeof(pa_metrics));
	x->control_results = (pa_metrics*)dd_alloc(x->alloc, n * sizeof(pa_metrics));
	x->valid_results = (pa_metrics*)dd_alloc(x->alloc, n * sizeof(pa_metrics));
	if (x->seeds == NULL || x->agent_results == NULL || x->control_results == NULL || x->valid_results == NULL)
	{
		x->seed_count = n;
		if (x->seeds != NULL)
		{
			memset(x->seeds, 0, n * sizeof(pa_seed_state));
		}
		pa_fail(err, DD_NO_MEMORY, "out of memory preparing seeds");
		return pa_thrown(err);
	}
	memset(x->seeds, 0, n * sizeof(pa_seed_state));
	x->seed_count = n;
	for (size_t s = 0; s < n; s += 1)
	{
		pa_seed_state* state = &x->seeds[s];
		pa_trade_log_init(&state->log, x->alloc);
		pa_trade_log_init(&state->valid_log, x->alloc);
		pa_trade_log_init(&state->control_log, x->alloc);
		for (size_t c = 0; c < PA_COST_CURVE_MAX; c += 1)
		{
			pa_trade_log_init(&state->alt_logs[c], x->alloc);
		}
	}
	for (size_t s = 0; s < n; s += 1)
	{
		pa_seed_state* state = &x->seeds[s];
		state->seed = config->base_seed + (uint64_t)s * UINT64_C(7919);
		dd_status st = pa_make_agent(config->agent, &x->features, &config->dqn, &config->tabular, state->seed, x->alloc,
		                             &state->learner, err);
		if (st == DD_NOT_FOUND)
		{
			return 2;
		}
		if (st == DD_OK)
		{
			st = pa_make_env(x, config->cost_bps, &state->environment, err);
		}
		if (st == DD_OK)
		{
			state->shuffled = pa_return_array(x);
			st = state->shuffled == NULL ? pa_fail(err, DD_NO_MEMORY, "out of memory shuffling returns") : DD_OK;
		}
		if (st == DD_OK)
		{
			st = pa_shuffled_returns(x->raw_returns, x->return_count, &x->series, state->seed, state->shuffled, err);
		}
		if (st == DD_OK)
		{
			st = pa_make_env(x, config->cost_bps, &state->control_env, err);
		}
		if (st == DD_OK)
		{
			state->control_env.override_returns = state->shuffled;
		}
		for (size_t c = 0; st == DD_OK && c < x->alt_count; c += 1)
		{
			st = pa_make_env(x, x->alt_costs[c], &state->alt_envs[c], err);
		}
		if (st != DD_OK)
		{
			return pa_thrown(err);
		}
	}
	return 0;
}

static int32_t pa_prepare_ensemble(pa_experiment* x, dd_error* err)
{
	const pa_experiment_config* config = x->config;
	pa_agent* members[1000];
	for (size_t s = 0; s < x->seed_count; s += 1)
	{
		members[s] = x->seeds[s].learner;
	}
	dd_status st = pa_make_ensemble(members, x->seed_count, x->alloc, &x->ensemble, err);
	if (st == DD_OK)
	{
		st = pa_make_env(x, config->cost_bps, &x->ensemble_env, err);
	}
	if (st == DD_OK)
	{
		st = pa_make_env(x, config->cost_bps, &x->ensemble_valid_env, err);
	}
	if (st == DD_OK)
	{
		st = pa_make_env(x, config->cost_bps, &x->ensemble_control_env, err);
	}
	if (st == DD_OK)
	{
		x->ensemble_shuffled = pa_return_array(x);
		st = x->ensemble_shuffled == NULL ? pa_fail(err, DD_NO_MEMORY, "out of memory shuffling returns") : DD_OK;
	}
	if (st == DD_OK)
	{
		st = pa_shuffled_returns(x->raw_returns, x->return_count, &x->series, config->base_seed, x->ensemble_shuffled,
		                         err);
	}
	if (st == DD_OK)
	{
		x->ensemble_control_env.override_returns = x->ensemble_shuffled;
	}
	for (size_t c = 0; st == DD_OK && c < x->alt_count; c += 1)
	{
		st = pa_make_env(x, x->alt_costs[c], &x->ensemble_alt_envs[c], err);
	}
	return st == DD_OK ? 0 : pa_thrown(err);
}

static int32_t pa_seed_label(uint64_t seed)
{
	return (int32_t)(uint32_t)(seed & UINT64_C(0xffffffff));
}

static dd_status pa_walk_folds(pa_experiment* x, dd_error* err)
{
	const pa_experiment_config* config = x->config;
	const pa_series* series = &x->series;
	const int64_t interval = series->interval_ms;
	pa_run_writer* writer = &x->writer;
	dd_status st = DD_OK;
	for (size_t i = 0; st == DD_OK && i < x->fold_count; i += 1)
	{
		const pa_fold* f = &x->folds[i];
		const int32_t fold = (int32_t)i;
		for (size_t s = 0; st == DD_OK && s < x->seed_count; s += 1)
		{
			pa_seed_state* state = &x->seeds[s];
			st = pa_train_on_fold(state->learner, &state->environment, f, config, s == 0 ? writer : NULL,
			                      &state->episode_counter, err);

			/* The cost curve and the control must see the policy at the same stage of learning as the headline, so
			   every variant is evaluated inside the fold loop rather than once at the end. */
			pa_trade_log fold_log;
			pa_trade_log_init(&fold_log, x->alloc);
			if (st == DD_OK)
			{
				st = pa_evaluate(state->learner, &state->environment, series, f->test_start, f->test_end, &fold_log,
				                 err);
			}
			if (st == DD_OK)
			{
				const pa_metrics m = pa_compute_metrics(&fold_log, interval);
				pa_run_writer_append_metrics(writer, config->agent, pa_seed_label(state->seed), config->cost_bps, fold,
				                             &m);
				st = pa_append_log(&state->log, &fold_log, 0, fold_log.count, err);
			}
			pa_trade_log_free(&fold_log);

			/* Parameters are chosen here; the test window is scored once and never selected on. */
			if (st == DD_OK && config->valid_bars > 0)
			{
				st = pa_evaluate(state->learner, &state->environment, series, f->valid_start, f->valid_end,
				                 &state->valid_log, err);
			}
			for (size_t c = 0; st == DD_OK && c < x->alt_count; c += 1)
			{
				st = pa_evaluate(state->learner, &state->alt_envs[c], series, f->test_start, f->test_end,
				                 &state->alt_logs[c], err);
			}
			if (st == DD_OK)
			{
				st = pa_evaluate(state->learner, &state->control_env, series, f->test_start, f->test_end,
				                 &state->control_log, err);
			}
		}

		pa_trade_log ensemble_fold;
		pa_trade_log_init(&ensemble_fold, x->alloc);
		if (st == DD_OK)
		{
			st = pa_evaluate(x->ensemble, &x->ensemble_env, series, f->test_start, f->test_end, &ensemble_fold, err);
		}
		if (st == DD_OK)
		{
			const pa_metrics m = pa_compute_metrics(&ensemble_fold, interval);
			pa_run_writer_append_metrics(writer, "ensemble", 0, config->cost_bps, fold, &m);
			st = pa_append_log(&x->ensemble_log, &ensemble_fold, 0, ensemble_fold.count, err);
		}
		pa_trade_log_free(&ensemble_fold);
		if (st == DD_OK && config->valid_bars > 0)
		{
			st = pa_evaluate(x->ensemble, &x->ensemble_valid_env, series, f->valid_start, f->valid_end,
			                 &x->ensemble_valid_log, err);
		}
		for (size_t c = 0; st == DD_OK && c < x->alt_count; c += 1)
		{
			st = pa_evaluate(x->ensemble, &x->ensemble_alt_envs[c], series, f->test_start, f->test_end,
			                 &x->ensemble_alt_logs[c], err);
		}
		if (st == DD_OK)
		{
			st = pa_evaluate(x->ensemble, &x->ensemble_control_env, series, f->test_start, f->test_end,
			                 &x->ensemble_control_log, err);
		}
	}
	return st;
}

static const char* const pa_baselines[] = {"flat", "long", "random", "crossover", "breakout"};
#define PA_BASELINE_COUNT 5

static dd_status pa_score_baselines(pa_experiment* x, pa_metrics results[PA_BASELINE_COUNT], dd_error* err)
{
	const pa_experiment_config* config = x->config;
	/* Baselines do not learn, so one pass over the test windows is enough. */
	for (size_t b = 0; b < PA_BASELINE_COUNT; b += 1)
	{
		pa_agent* baseline = NULL;
		dd_status st = pa_make_agent(pa_baselines[b], &x->features, &config->dqn, &config->tabular, config->base_seed,
		                             x->alloc, &baseline, err);
		if (st != DD_OK)
		{
			return st;
		}
		pa_env environment;
		st = pa_env_init(&environment, &x->series, &x->features, &x->base_env, err);
		pa_trade_log pooled;
		pa_trade_log_init(&pooled, x->alloc);
		for (size_t i = 0; st == DD_OK && i < x->fold_count; i += 1)
		{
			st = pa_evaluate(baseline, &environment, &x->series, x->folds[i].test_start, x->folds[i].test_end, &pooled,
			                 err);
		}
		if (st == DD_OK)
		{
			results[b] = pa_compute_metrics(&pooled, x->series.interval_ms);
			pa_run_writer_append_metrics(&x->writer, pa_baselines[b], 0, config->cost_bps, -1, &results[b]);
		}
		pa_trade_log_free(&pooled);
		pa_env_free(&environment);
		pa_agent_destroy(baseline);
		if (st != DD_OK)
		{
			return st;
		}
	}
	return DD_OK;
}

static void pa_write_manifest_entries(pa_experiment* x)
{
	const pa_experiment_config* config = x->config;
	const pa_series* series = &x->series;
	pa_manifest* m = &x->writer.manifest;
	const bool dqn = strcmp(config->agent, "dqn") == 0;

	pa_text hidden;
	pa_text_init(&hidden, x->alloc);
	for (int32_t i = 0; i < config->dqn.hidden_count; i += 1)
	{
		if (i > 0)
		{
			pa_text_char(&hidden, ',');
		}
		pa_text_i64(&hidden, config->dqn.hidden[i]);
	}
	pa_text schema;
	pa_text_init(&schema, x->alloc);
	pa_features_schema(&x->features, &schema);

	pa_manifest_set(m, "agent", config->agent);
	pa_manifest_set(m, "experiment_scalar", "binary64");
	pa_manifest_set(m, "evaluation_contract", "disjoint-validation-matched-random-v3");
	pa_manifest_set(m, "bar_format", pa_bar_format_name(series));
	pa_manifest_set(m, "prediction", "short-flat-long");
	pa_manifest_set(m, "feature_profile", x->features.profile);
	pa_manifest_set(m, "feature_schema", pa_text_c(&schema));
	pa_manifest_set(m, "normalisation", "causal-expanding-clamped-v1");
	pa_manifest_set(m, "decision_time", "bar-close");
	pa_manifest_set(m, "horizon", "next-observed-bar");
	pa_manifest_set(m, "annualisation", series->generic ? "scored-elapsed-time" : "continuous-interval");
	/* Every bar format's training reward charges the switches and the episode-end liquidation, as the log does. */
	pa_manifest_set(m, "reward_costs", "entry-switch-and-terminal");
	if (series->generic)
	{
		pa_manifest_set(m, "source", series->market.source);
		pa_manifest_set(m, "currency", series->market.currency);
		pa_manifest_set(m, "calendar", series->market.calendar);
		pa_manifest_set(m, "price_basis", series->market.price_basis);
		pa_manifest_set_i64(m, "volume_available", series->market.volume_available ? 1 : 0);
		pa_manifest_set_i64(m, "flow_available", 0);
		pa_manifest_set(m, "exposure_basis", "observed-bars");
		pa_manifest_set(m, "execution", "decision-close-plus-slippage");
		pa_manifest_set(m, "carry_costs", "not-modelled");
		pa_manifest_set(m, "shuffled_control", "equal-elapsed-duration");
		pa_manifest_set(m, "rotated_control", "bar-exposure-and-recorded-cost-matched");
	}
	pa_manifest_set(m, "dependency_manifest_sha256", PRICE_DEPENDENCY_MANIFEST_SHA256);
	if (dqn)
	{
		/* These keys and values are fixed, "libcmlp" and "CMLP" naming libnncpu's mlp: run manifests carry them and
		   `verify` reads them back. */
		pa_manifest_set(m, "dqn_numerics", PA_DQN_NUMERICS);
		pa_manifest_set(m, "libcmlp_revision", PRICE_MLP_REVISION);
		pa_manifest_set(m, "dqn_model_format", "CMLP-v1-binary32");
		pa_manifest_set(m, "dqn_initialization", "libcmlp-He-hidden-Xavier-linear");
		pa_manifest_set(m, "dqn_seed_mapping", "mix64-xor-halves-zero-to-one-v1");
		pa_manifest_set_i64(m, "dqn_network_seed", (int64_t)pa_network_seed(config->base_seed));
		pa_manifest_set(m, "dqn_optimizer", "Adam-beta1=0.9-beta2=0.999-epsilon=1e-8-clip=10");
	}
	char hash[17];
	pa_hex64(pa_hash_bars(series), hash);
	pa_manifest_set(m, "headline", "ensemble");
	pa_manifest_set(m, "bars", config->bars_path);
	pa_manifest_set(m, "symbol", series->symbol);
	pa_manifest_set_i64(m, "interval_ms", series->interval_ms);
	pa_manifest_set_i64(m, "bar_count", (int64_t)series->count);
	pa_manifest_set(m, "data_hash", hash);
	pa_manifest_set_i64(m, "base_seed", (int64_t)config->base_seed);
	pa_manifest_set_i64(m, "policy_seed", (int64_t)(x->seed_count == 0 ? 0 : x->seeds[0].seed));
	pa_manifest_set_i64(m, "seeds", config->seeds);
	pa_manifest_set_i64(m, "train_bars", config->train_bars);
	pa_manifest_set_i64(m, "valid_bars", config->valid_bars);
	pa_manifest_set_i64(m, "test_bars", config->test_bars);
	pa_manifest_set_i64(m, "gap_bars", config->gap_bars);
	pa_manifest_set_i64(m, "episode_bars", config->episode_bars);
	pa_manifest_set_i64(m, "epochs", config->epochs);
	pa_manifest_set_i64(m, "folds", (int64_t)x->fold_count);
	pa_manifest_set_real(m, "cost_bps", config->cost_bps);
	pa_manifest_set_real(m, "slippage_bps", config->slippage_bps);
	pa_manifest_set_real(m, "cost_activity", config->cost_activity);
	pa_manifest_set_real(m, "hold_penalty", config->hold_penalty);
	pa_manifest_set(m, "hidden", pa_text_c(&hidden));
	pa_manifest_set_real(m, "lr", config->dqn.learning_rate);
	pa_manifest_set_real(m, "lr_decay", config->dqn.lr_decay);
	pa_manifest_set_real(m, "gamma", config->dqn.discount);
	pa_manifest_set_i64(m, "epsilon_decay", config->dqn.epsilon_decay_steps);
	pa_manifest_set_i64(m, "batch", config->dqn.batch_size);
	pa_manifest_set_i64(m, "target_sync", config->dqn.target_sync);
	pa_manifest_set_real(m, "switch_margin", config->dqn.switch_margin);
	pa_manifest_set_real(m, "huber_delta", config->dqn.huber_delta);
	pa_manifest_set_real(m, "q_lr", config->tabular.learning_rate);
	pa_manifest_set_i64(m, "feature_columns", x->features.columns);
	pa_manifest_set_i64(m, "warmup_bars", x->features.warmup);
	if (hidden.failed || schema.failed)
	{
		m->failed = true;
	}
	pa_text_free(&hidden);
	pa_text_free(&schema);
}

static int32_t pa_load(pa_experiment* x, dd_error* err)
{
	const pa_experiment_config* config = x->config;
	pa_text* t = &x->text;
	if (strcmp(config->agent, "dqn") == 0)
	{
		pa_out("DQN numerics " PA_DQN_NUMERICS " (not legacy SPQN/binary64-compatible)\n");
	}
	if (pa_read_bars(config->bars_path, &x->series, err) != DD_OK)
	{
		return 2;
	}
	const pa_series* series = &x->series;
	if (series->count < (series->generic ? 2u : 5000u))
	{
		return pa_refuse(err, "not enough bars; build a longer range first");
	}
	char first[PA_TIME_TEXT];
	char last[PA_TIME_TEXT];
	pa_format_time_ms(series->bars[0].time, first);
	pa_format_time_ms(series->bars[series->count - 1].time, last);
	pa_text_cstr(t, "bars      ");
	pa_text_u64(t, series->count);
	pa_text_cstr(t, " x ");
	pa_text_i64(t, series->interval_ms);
	pa_text_cstr(t, "ms  ");
	pa_text_cstr(t, first);
	pa_text_cstr(t, " .. ");
	pa_text_cstr(t, last);
	pa_text_char(t, '\n');
	if (series->generic)
	{
		pa_text_cstr(t, "market    ");
		pa_text_cstr(t, series->symbol);
		pa_text_char(t, ' ');
		pa_text_cstr(t, series->market.currency);
		pa_text_cstr(t, ", ");
		pa_text_cstr(t, series->market.calendar);
		pa_text_cstr(t, ", ");
		pa_text_cstr(t, series->market.price_basis);
		pa_text_cstr(t, ", ");
		pa_text_cstr(t, series->market.source);
		pa_text_cstr(t,
		             "\nlimits    no funding, borrow, dividends, contract rolls or short-sale constraints modelled\n");
	}
	pa_say(t);

	if (pa_build_features(series, &x->features, err) != DD_OK)
	{
		return pa_thrown(err);
	}
	x->features_ready = true;

	x->base_env = pa_env_config_default();
	x->base_env.cost_bps = config->cost_bps;
	x->base_env.slippage_bps = config->slippage_bps;
	x->base_env.cost_activity = config->cost_activity;
	x->base_env.hold_penalty = config->hold_penalty;
	x->base_env.episode_bars = config->episode_bars;

	pa_env probe;
	if (pa_env_init(&probe, series, &x->features, &x->base_env, err) != DD_OK)
	{
		return pa_thrown(err);
	}
	const int32_t first_bar = pa_env_first_bar(&probe);
	const int32_t last_bar = pa_env_last_bar(&probe);
	pa_env_free(&probe);
	if (pa_make_folds(config, first_bar, last_bar, x->alloc, &x->folds, &x->fold_count, err) != DD_OK)
	{
		return pa_thrown(err);
	}
	if (x->fold_count == 0)
	{
		return pa_refuse(err, "no walk-forward folds fit; reduce --train or --test");
	}

	pa_text_cstr(t, "features  ");
	pa_text_i64(t, x->features.columns);
	pa_text_cstr(t, " base + 3 position, warmup ");
	pa_text_i64(t, x->features.warmup);
	pa_text_cstr(t, " bars\nfolds     ");
	pa_text_u64(t, x->fold_count);
	pa_text_cstr(t, "  train ");
	pa_text_i64(t, config->train_bars);
	pa_text_cstr(t, "  gap ");
	pa_text_i64(t, config->gap_bars);
	if (config->valid_bars > 0)
	{
		pa_text_cstr(t, "  valid ");
		pa_text_i64(t, config->valid_bars);
	}
	pa_text_cstr(t, "  test ");
	pa_text_i64(t, config->test_bars);
	pa_text_cstr(t, "\n\n");
	pa_say(t);

	x->return_count = series->count - 1;
	x->raw_returns = pa_return_array(x);
	if (x->raw_returns == NULL)
	{
		pa_fail(err, DD_NO_MEMORY, "out of memory computing returns");
		return pa_thrown(err);
	}
	for (size_t i = 0; i + 1 < series->count; i += 1)
	{
		x->raw_returns[i] = pa_log_change(series->bars[i].close, series->bars[i + 1].close, series->generic);
	}
	for (int32_t c = 0; c < config->cost_curve_count && c < PA_COST_CURVE_MAX; c += 1)
	{
		if (config->cost_curve[c] != config->cost_bps)
		{
			x->alt_costs[x->alt_count] = config->cost_curve[c];
			x->alt_count += 1;
		}
	}
	return 0;
}

static int32_t pa_experiment_run(pa_experiment* x, dd_error* err, char* directory)
{
	const pa_experiment_config* config = x->config;
	int32_t code = pa_load(x, err);
	if (code == 0)
	{
		code = pa_prepare_seeds(x, err);
	}
	if (code != 0)
	{
		return code;
	}

	/* Opened only once every agent was built, so an unknown agent or a rejected network configuration leaves no
	   half-written run directory behind. */
	char id[PA_PATH];
	pa_make_run_id(config->agent, config->base_seed, id);
	pa_run_writer* writer = &x->writer;
	if (pa_run_writer_open(writer, config->runs_root, id, err) != DD_OK)
	{
		return 2;
	}
	if (directory != NULL)
	{
		snprintf(directory, PA_PATH, "%s", writer->directory);
	}
	pa_run_writer_write_metrics_header(writer);

	code = pa_prepare_ensemble(x, err);
	if (code != 0)
	{
		return code;
	}
	if (pa_walk_folds(x, err) != DD_OK)
	{
		return pa_thrown(err);
	}

	const int64_t interval = x->series.interval_ms;
	pa_text* t = &x->text;
	double net_low = 0.0;
	double net_high = 0.0;
	for (size_t s = 0; s < x->seed_count; s += 1)
	{
		pa_seed_state* state = &x->seeds[s];
		const int32_t label = pa_seed_label(state->seed);
		const pa_metrics m = pa_compute_metrics(&state->log, interval);
		x->agent_results[s] = m;
		pa_run_writer_append_metrics(writer, config->agent, label, config->cost_bps, -1, &m);

		pa_text_cstr(t, "seed ");
		pa_text_u64(t, state->seed);
		pa_text_cstr(t, "  net ");
		pa_text_g(t, m.net_return);
		pa_text_cstr(t, "  sharpe ");
		pa_text_g(t, m.sharpe);
		pa_text_cstr(t, "  trades ");
		pa_text_i64(t, m.trades);
		pa_text_char(t, '\n');
		pa_say(t);

		net_low = s == 0 ? m.net_return : pa_min(net_low, m.net_return);
		net_high = s == 0 ? m.net_return : pa_max(net_high, m.net_return);

		for (size_t c = 0; c < x->alt_count; c += 1)
		{
			const pa_metrics am = pa_compute_metrics(&state->alt_logs[c], interval);
			pa_run_writer_append_metrics(writer, config->agent, label, x->alt_costs[c], -1, &am);
		}
		const pa_metrics cm = pa_compute_metrics(&state->control_log, interval);
		x->control_results[s] = cm;
		pa_run_writer_append_metrics(writer, "control:shuffled", label, config->cost_bps, -1, &cm);
		if (config->valid_bars > 0)
		{
			const pa_metrics vm = pa_compute_metrics(&state->valid_log, interval);
			x->valid_results[s] = vm;
			char variant[96];
			snprintf(variant, sizeof variant, "%s:valid", config->agent);
			pa_run_writer_append_metrics(writer, variant, label, config->cost_bps, -1, &vm);
		}
	}

	const pa_metrics ensemble_metrics = pa_compute_metrics(&x->ensemble_log, interval);
	const pa_metrics ensemble_control = pa_compute_metrics(&x->ensemble_control_log, interval);
	pa_run_writer_append_metrics(writer, "ensemble", 0, config->cost_bps, -1, &ensemble_metrics);
	pa_run_writer_append_metrics(writer, "control:ensemble-shuffled", 0, config->cost_bps, -1, &ensemble_control);
	pa_metrics ensemble_rotated = {0};
	if (pa_rotated_median(&x->ensemble_log, interval, x->alloc, &ensemble_rotated, err) != DD_OK)
	{
		return pa_thrown(err);
	}
	pa_run_writer_append_metrics(writer, "control:ensemble-rotated", 0, config->cost_bps, -1, &ensemble_rotated);
	for (size_t c = 0; c < x->alt_count; c += 1)
	{
		const pa_metrics am = pa_compute_metrics(&x->ensemble_alt_logs[c], interval);
		pa_run_writer_append_metrics(writer, "ensemble", 0, x->alt_costs[c], -1, &am);
	}

	/* The saved policy is the first seed, chosen before any test window was scored. Picking the best seed here would be
	   selection on the test set. */
	if (x->seed_count != 0)
	{
		const bool qtable = strcmp(config->agent, "qtable") == 0;
		char policy[PA_PATH];
		if (!pa_run_writer_path(writer, qtable ? "policy.csv" : "weights.bin", policy))
		{
			return pa_refuse(err, "cannot save policy");
		}
		if (pa_agent_save(x->seeds[0].learner, policy, err) != DD_OK)
		{
			return pa_agent_kind_of(x->seeds[0].learner) == PA_AGENT_DQN ? pa_thrown(err)
			                                                             : pa_refuse(err, "cannot save policy");
		}
	}

	pa_metrics baseline_results[PA_BASELINE_COUNT];
	if (pa_score_baselines(x, baseline_results, err) != DD_OK)
	{
		return pa_thrown(err);
	}
	if (!pa_run_writer_write_equity(writer, &x->ensemble_log))
	{
		return pa_refuse(err, "cannot write equity.csv");
	}
	if (!pa_run_writer_ok(writer))
	{
		char text[PA_PATH + 128];
		snprintf(text, sizeof text, "failed writing metrics.csv or learning.csv in %s", writer->directory);
		return pa_refuse(err, text);
	}

	pa_text_cstr(t, "\nWalk-forward, out of sample, ");
	pa_text_g(t, config->cost_bps);
	pa_text_cstr(t, " bps round trip\n");
	pa_say(t);
	pa_print_header();

	const double slip = config->slippage_bps;
	/* An agent named like a baseline shares its results, as one table keyed by name always did. */
	size_t agent_count = x->seed_count;
	for (size_t b = 0; b < PA_BASELINE_COUNT; b += 1)
	{
		if (strcmp(pa_baselines[b], config->agent) == 0)
		{
			x->agent_results[agent_count] = baseline_results[b];
			agent_count += 1;
			baseline_results[b] = pa_median_by_sharpe(x->agent_results, agent_count);
		}
	}
	char label[96];
	for (size_t b = 0; b < PA_BASELINE_COUNT; b += 1)
	{
		pa_print_row(pa_baselines[b], &baseline_results[b], slip);
	}
	snprintf(label, sizeof label, "%s (median)", config->agent);
	const pa_metrics agent_median = pa_median_by_sharpe(x->agent_results, agent_count);
	pa_print_row(label, &agent_median, slip);
	snprintf(label, sizeof label, "%s (ensemble)", config->agent);
	pa_print_row(label, &ensemble_metrics, slip);
	const pa_metrics control_median = pa_median_by_sharpe(x->control_results, x->seed_count);
	pa_print_row("control:shuffled", &control_median, slip);
	pa_print_row("control:ensemble", &ensemble_control, slip);
	pa_print_row("control:rotated", &ensemble_rotated, slip);
	if (pa_print_periods(&x->ensemble_log, interval, config->cost_bps, slip, x->alloc, err) != DD_OK)
	{
		return pa_thrown(err);
	}

	if (config->valid_bars > 0)
	{
		/* Select on this table. The one above is scored once and reported, never searched over, or the number it
		   prints means nothing. */
		pa_out("\nValidation window, for choosing parameters\n");
		pa_print_header();
		snprintf(label, sizeof label, "%s (median)", config->agent);
		const pa_metrics valid_median = pa_median_by_sharpe(x->valid_results, x->seed_count);
		pa_print_row(label, &valid_median, slip);
		snprintf(label, sizeof label, "%s (ensemble)", config->agent);
		const pa_metrics valid_ensemble = pa_compute_metrics(&x->ensemble_valid_log, interval);
		pa_print_row(label, &valid_ensemble, slip);
	}

	/* The seed band is the noise floor. A difference smaller than it is not a result, whichever direction it points. */
	pa_text_cstr(t, "\nseed band  net ");
	pa_text_g(t, net_low);
	pa_text_cstr(t, " .. ");
	pa_text_g(t, net_high);
	pa_text_cstr(t, "  width ");
	pa_text_g(t, net_high - net_low);
	pa_text_cstr(t, "\nrun        ");
	pa_text_cstr(t, writer->directory);
	pa_text_char(t, '\n');
	pa_say(t);

	/* The manifest is the run's last file. list, report and verify take a run as complete by it, so a run that fails
	   anywhere above is left without one. */
	pa_write_manifest_entries(x);
	if (!pa_run_writer_write_manifest(writer))
	{
		return pa_refuse(err, "cannot write manifest.txt");
	}
	if (ensemble_control.sharpe > ensemble_metrics.sharpe && ensemble_control.sharpe > 0.5)
	{
		pa_out("\nFAILED CONTROL: the shuffled-return run scores higher than the real one.\n");
		return 1;
	}
	return 0;
}

int32_t pa_run_experiment(const pa_experiment_config* config, const dd_allocator* alloc, dd_error* err, char* directory)
{
	/* The gap keeps a window's last decision off the next window's prices: that decision earns its return to the bar
	   after it, so with no gap it is scored on the next window's first bar, and a negative gap overlaps the windows. */
	if (config->gap_bars < 1)
	{
		return pa_refuse(err,
		                 "--gap must be at least 1 bar: a window's last decision earns its return to the next bar, "
		                 "so a gap of 0 scores training on the next window's first bar; a negative gap overlaps them");
	}
	if (config->train_bars <= 0 || config->test_bars <= 1 || config->valid_bars < 0 || config->episode_bars <= 1 ||
	    config->epochs <= 0 || config->seeds <= 0 || config->seeds > 1000)
	{
		return pa_refuse(err, "invalid walk-forward windows, epochs or seed count");
	}
	/* A negative cost is a rebate and a negative penalty a bonus; neither is the cost model every reported return must
	   carry. */
	const char* const flags[] = {"--cost-bps", "--slippage-bps", "--cost-activity", "--hold-penalty"};
	const double values[] = {config->cost_bps, config->slippage_bps, config->cost_activity, config->hold_penalty};
	for (size_t i = 0; i < 4; i += 1)
	{
		if (!(values[i] >= 0.0))
		{
			char text[64];
			snprintf(text, sizeof text, "%s must be at least 0", flags[i]);
			return pa_refuse(err, text);
		}
	}

	pa_experiment* x = (pa_experiment*)dd_alloc(alloc, sizeof(pa_experiment));
	if (x == NULL)
	{
		pa_fail(err, DD_NO_MEMORY, "out of memory starting the experiment");
		return pa_thrown(err);
	}
	memset(x, 0, sizeof *x);
	x->config = config;
	x->alloc = alloc;
	pa_series_init(&x->series, alloc);
	pa_run_writer_init(&x->writer, alloc);
	pa_text_init(&x->text, alloc);
	pa_trade_log_init(&x->ensemble_log, alloc);
	pa_trade_log_init(&x->ensemble_valid_log, alloc);
	pa_trade_log_init(&x->ensemble_control_log, alloc);
	for (size_t c = 0; c < PA_COST_CURVE_MAX; c += 1)
	{
		pa_trade_log_init(&x->ensemble_alt_logs[c], alloc);
	}
	const int32_t code = pa_experiment_run(x, err, directory);
	pa_experiment_free(x);
	dd_free(alloc, x, sizeof(pa_experiment));
	return code;
}
