/* model.c - one saved price-only policy and fresh, read-only CSV simulation. */

#include "model.h"
#include "network.h"

#include <inttypes.h>
#include <stdio.h>

#define PA_MODEL_CLOSE "ALPHA1|ohlc-v1|short-flat-long-next-close-v1|" PA_DQN_NUMERICS "|"
#define PA_MODEL_OPEN "ALPHA1|ohlc-v1|short-flat-long-next-open-v1|" PA_DQN_NUMERICS "|"
#define PA_MODEL_HEADER 768

static bool model_text(dd_string s)
{
	if (s.len == 0)
	{
		return false;
	}
	for (size_t i = 0; i < s.len; ++i)
	{
		if (s.p[i] < 32 || s.p[i] == '|' || s.p[i] == 127)
		{
			return false;
		}
	}
	return true;
}

static bool model_cost(double cost)
{
	return isfinite(cost) && cost >= 0.0;
}

static dd_status model_environment(const pa_series* series, const pa_env_config* config, pa_features* features,
                                   pa_env* env, dd_error* err)
{
	dd_status st = pa_build_features(series, features, err);
	if (st == DD_OK)
	{
		st = pa_env_init(env, series, features, config, err);
	}
	return st;
}

dd_status pa_model_train(const pa_series* series, int32_t train_count, const pa_experiment_config* config,
                         bool next_open, const char* path, dd_error* err)
{
	if (!series->generic || train_count < 4 || (size_t)train_count > series->count || config->epochs < 1 ||
	    config->episode_bars < 3 || !model_cost(config->cost_bps) || !model_cost(config->slippage_bps) ||
	    !model_text(dd_string_cstr(series->market.calendar)) || !model_text(dd_string_cstr(series->symbol)))
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "invalid CSV training window, episode, costs or model metadata");
	}
	if (pa_path_exists(path))
	{
		return pa_fail(err, DD_EXISTS, "model output already exists; choose a new path");
	}
	pa_series prefix = *series;
	prefix.count = (size_t)train_count;
	const pa_env_config settings = {.cost_bps = config->cost_bps,
	                                .slippage_bps = config->slippage_bps,
	                                .next_open = next_open};
	pa_features features = {0};
	pa_env env = {0};
	pa_agent* learner = NULL;
	dd_status st = model_environment(&prefix, &settings, &features, &env, err);
	const int32_t start = features.warmup;
	const int32_t end = train_count - 2;
	const int32_t span = end > start ? end - start : 0;
	const int32_t stride = config->episode_bars < span ? config->episode_bars + (next_open ? 1 : 0) : span;
	const int32_t skipped = next_open && stride > 0 ? span / stride : 0;
	if (st == DD_OK && (span < 3 || (int64_t)(span - skipped - 2) * config->epochs <
	                                    config->dqn.replay_warmup + config->dqn.train_every))
	{
		st = pa_fail(err, DD_INVALID_ARGUMENT, "not enough training bars after feature and DQN replay warmup");
	}
	if (st == DD_OK)
	{
		st = pa_make_agent("dqn", &features, &config->dqn, NULL, config->base_seed, series->alloc, &learner, err);
	}
	if (st == DD_OK)
	{
		int32_t episodes = 0;
		const pa_fold fold = {.train_start = start, .train_end = end};
		pa_experiment_config bounded = *config;
		bounded.episode_bars = config->episode_bars < end - start ? config->episode_bars : end - start;
		st = pa_train_on_fold(learner, &env, &fold, &bounded, NULL, &episodes, err);
	}
	if (st == DD_OK)
	{
		char hash[17];
		char header[PA_MODEL_HEADER];
		pa_hex64(pa_hash_bars(&prefix), hash);
		const int n = snprintf(header, sizeof header, "%s%" PRId64 "|%" PRId64 "|%.17g|%.17g|%.17g|%s|%s|%s\n",
		                       next_open ? PA_MODEL_OPEN : PA_MODEL_CLOSE, series->interval_ms,
		                       series->bars[train_count - 1].time, config->cost_bps, config->slippage_bps,
		                       config->dqn.switch_margin, series->market.calendar, series->symbol, hash);
		st = n <= 0 || (size_t)n >= sizeof header
		         ? pa_fail(err, DD_LIMIT, "model header is too long")
		         : pa_dqn_save(learner, path, (dd_view_u8){(const uint8_t*)header, (size_t)n}, err);
	}
	pa_agent_destroy(learner);
	pa_env_free(&env);
	pa_features_free(&features);
	return st;
}

void pa_model_free(pa_model* model)
{
	pa_agent_destroy(model->policy);
	memset(model, 0, sizeof *model);
}

dd_status pa_model_load(pa_model* model, const char* path, const dd_allocator* alloc, dd_error* err)
{
	uint8_t* bytes = NULL;
	size_t size = 0;
	dd_status st = pa_read_file(path, alloc, &bytes, &size, err);
	if (st != DD_OK)
	{
		return st;
	}
	const uint8_t* newline = memchr(bytes, '\n', size < PA_MODEL_HEADER ? size : PA_MODEL_HEADER);
	const size_t n = newline != NULL ? (size_t)(newline - bytes) : 0;
	const dd_string header = dd_string_make(bytes, n);
	const bool next_open = pa_starts(header, PA_MODEL_OPEN);
	const dd_string schema = dd_string_cstr(next_open ? PA_MODEL_OPEN : PA_MODEL_CLOSE);
	dd_string cells[8];
	size_t count = 0;
	double margin = 0.0;
	pa_model candidate = {.next_open = next_open};
	if (n < schema.len || memcmp(bytes, schema.p, schema.len) != 0)
	{
		st = pa_fail(err, DD_UNSUPPORTED, "expected an Alpha Experiments .alpha model with a supported contract");
	}
	else if (!pa_split_cells(dd_string_make(bytes + schema.len, n - schema.len), '|', cells, 8, &count) || count != 8 ||
	         !pa_parse_i64(cells[0], &candidate.interval_ms) || !pa_parse_i64(cells[1], &candidate.trained_through) ||
	         candidate.interval_ms <= 0 || candidate.interval_ms > INT64_C(365) * 86400000 ||
	         candidate.trained_through < 0 || !pa_parse_real(cells[2], &candidate.cost_bps) ||
	         !model_cost(candidate.cost_bps) || !pa_parse_real(cells[3], &candidate.slippage_bps) ||
	         !model_cost(candidate.slippage_bps) || !pa_parse_real(cells[4], &margin) || !model_cost(margin) ||
	         !model_text(cells[5]) || !pa_copy(candidate.calendar, sizeof candidate.calendar, cells[5]) ||
	         !model_text(cells[6]) || !pa_copy(candidate.symbol, sizeof candidate.symbol, cells[6]) ||
	         cells[7].len != 16 || !pa_copy(candidate.training_hash, sizeof candidate.training_hash, cells[7]) ||
	         strspn(candidate.training_hash, "0123456789abcdef") != 16)
	{
		st = pa_fail(err, DD_MALFORMED, "invalid Alpha Experiments model metadata");
	}
	else
	{
		st = pa_dqn_load((dd_view_u8){bytes + n + 1, size - n - 1}, pa_feature_count(true) + 3, margin, alloc,
		                 &candidate.policy, err);
	}
	dd_free(alloc, bytes, size + 1);
	if (st == DD_OK)
	{
		pa_model_free(model);
		*model = candidate;
	}
	return st;
}

dd_status pa_model_load_data(const pa_model* model, const char* path, pa_series* series, dd_error* err)
{
	pa_series candidate;
	pa_series_init(&candidate, series->alloc);
	candidate.generic = true;
	candidate.interval_ms = model->interval_ms;
	(void)snprintf(candidate.symbol, sizeof candidate.symbol, "CSV");
	(void)snprintf(candidate.market.source, sizeof candidate.market.source, "local-csv");
	memcpy(candidate.market.calendar, model->calendar, sizeof candidate.market.calendar);
	const dd_status st = pa_load_ohlcv_csv(path, &candidate, err);
	if (st == DD_OK)
	{
		pa_series_move(series, &candidate);
	}
	pa_series_free(&candidate);
	return st;
}

dd_status pa_model_replay(pa_model* model, const pa_series* series, bool all_dates, double cost_bps,
                          const char* baseline, pa_trade_log* log, int32_t* first, dd_error* err)
{
	if (model->policy == NULL || !series->generic || series->interval_ms != model->interval_ms ||
	    strcmp(series->market.calendar, model->calendar) != 0 || !model_cost(cost_bps))
	{
		return pa_fail(err, DD_INVALID_ARGUMENT,
		               "simulation needs a model and CSV with matching interval and calendar");
	}
	if (baseline != NULL && strcmp(baseline, "flat") != 0 && strcmp(baseline, "long") != 0 &&
	    strcmp(baseline, "short") != 0 && strcmp(baseline, "crossover") != 0 && strcmp(baseline, "breakout") != 0)
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "unknown baseline; use flat, long, short, crossover or breakout");
	}
	pa_features features = {0};
	pa_env env = {0};
	const pa_env_config settings = {.cost_bps = cost_bps,
	                                .slippage_bps = model->slippage_bps,
	                                .next_open = model->next_open};
	dd_status st = model_environment(series, &settings, &features, &env, err);
	if (st == DD_OK)
	{
		int32_t start = pa_env_first_bar(&env);
		const int32_t end = pa_env_last_bar(&env);
		while (!all_dates && start < end && series->bars[start].time <= model->trained_through)
		{
			++start;
		}
		if (end - start < 2)
		{
			st = pa_fail(err, DD_INVALID_ARGUMENT,
			             all_dates ? "not enough CSV bars after feature warmup"
			                       : "not enough bars after training; use all dates for a historical replay");
		}
		else
		{
			pa_agent* rule = NULL;
			if (baseline != NULL)
			{
				st = pa_make_agent(baseline, &features, NULL, NULL, 0, series->alloc, &rule, err);
			}
			if (st == DD_OK)
			{
				*first = start + (model->next_open ? 1 : 0);
				st = pa_evaluate(rule != NULL ? rule : model->policy, &env, series, start, end, log, err);
			}
			pa_agent_destroy(rule);
		}
	}
	pa_env_free(&env);
	pa_features_free(&features);
	return st;
}
