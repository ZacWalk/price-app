/* env.c - the trading environment and the shuffled-return control. */

#include "env.h"

const char* pa_action_name(int32_t action)
{
	switch (action)
	{
	case 0: return "short";
	case 2: return "long";
	default: return "flat";
	}
}

pa_env_config pa_env_config_default(void)
{
	pa_env_config c = {.cost_bps = 5.0, .episode_bars = 3600};
	return c;
}

static double* pa_env_array(const dd_allocator* alloc, size_t n)
{
	return (double*)dd_alloc(alloc, (n != 0 ? n : 1) * sizeof(double));
}

void pa_env_free(pa_env* e)
{
	const size_t n = e->series != NULL ? e->series->count : 0;
	if (e->returns != NULL)
	{
		dd_free(e->alloc, e->returns, (e->return_count != 0 ? e->return_count : 1) * sizeof(double));
	}
	if (e->atr != NULL)
	{
		dd_free(e->alloc, e->atr, (n != 0 ? n : 1) * sizeof(double));
	}
	if (e->cost_scale != NULL)
	{
		dd_free(e->alloc, e->cost_scale, (n != 0 ? n : 1) * sizeof(double));
	}
	if (e->state != NULL)
	{
		dd_free(e->alloc, e->state, (size_t)e->state_size * sizeof(double));
	}
	e->returns = NULL;
	e->atr = NULL;
	e->cost_scale = NULL;
	e->state = NULL;
}

dd_status pa_env_init(pa_env* e, const pa_series* series, const pa_features* features, const pa_env_config* config,
                      dd_error* err)
{
	memset(e, 0, sizeof *e);
	e->series = series;
	e->features = features;
	e->config = *config;
	e->alloc = series->alloc;
	if (series->generic && config->cost_activity != 0.0)
	{
		return pa_fail(err, DD_INVALID_ARGUMENT,
		               "--cost-activity requires trade counts, unavailable in the OHLCV profile");
	}
	if (config->next_open && !series->generic)
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "next-open fills require the generic OHLCV contract");
	}
	/* Never pick a fill from the next bar's high or low using hindsight. */
	e->cost_per_unit = config->cost_bps / 2.0 / 10000.0 + config->slippage_bps / 10000.0;

	const size_t n = series->count;
	e->return_count = n > 0 ? n - 1 : 0;
	e->returns = pa_env_array(e->alloc, e->return_count);
	e->atr = pa_env_array(e->alloc, n);
	e->cost_scale = pa_env_array(e->alloc, n);
	e->state_size = features->columns + 3;
	e->state = pa_env_array(e->alloc, (size_t)e->state_size);
	if (e->returns == NULL || e->atr == NULL || e->cost_scale == NULL || e->state == NULL)
	{
		pa_env_free(e);
		return pa_fail(err, DD_NO_MEMORY, "out of memory building the environment");
	}
	for (int32_t i = 0; i < e->state_size; i += 1)
	{
		e->state[i] = 0.0;
	}

	for (size_t i = 0; i + 1 < n; i += 1)
	{
		e->returns[i] = pa_log_change(series->bars[i].close, series->bars[i + 1].close, series->generic);
	}

	/* A trailing average true range, used only to express unrealised pnl in units the agent can compare across price
	   levels. It is in price units, so it has no floor: one would treat the same market differently at another price
	   scale. */
	double running = 0.0;
	for (size_t i = 0; i < n; i += 1)
	{
		const pa_bar* b = &series->bars[i];
		const double range = b->high - b->low;
		running = i == 0 ? range : running + (range - running) / 48.0;
		e->atr[i] = running;
	}

	/* A flat cost across every hour is wrong: `cli patterns` measures a 2x swing in activity by hour of day, and the
	   thin hours are the expensive ones. The trailing norm only ever sees the past, and this bar's own trade count is
	   known at its close, which is when the fill happens. */
	for (size_t i = 0; i < n; i += 1)
	{
		e->cost_scale[i] = 1.0;
	}
	if (config->cost_activity > 0.0)
	{
		pa_ema norm = pa_ema_make((int32_t)(86400000 / (series->interval_ms > 0 ? series->interval_ms : 1)));
		for (size_t i = 0; i < n; i += 1)
		{
			const double here = (double)series->bars[i].trades;
			const double rate = pa_ema_push(&norm, here);
			const double ratio = here > 0.0 && rate > 0.0 ? rate / here : 1.0;
			e->cost_scale[i] = pa_clamp(pow(ratio, config->cost_activity), 0.5, 4.0);
		}
	}
	return DD_OK;
}

static void pa_env_observe(pa_env* e)
{
	const int32_t columns = e->features->columns;
	const double* row = pa_features_row(e->features, (size_t)e->t);
	for (int32_t i = 0; i < columns; i += 1)
	{
		e->state[i] = row[i];
	}
	const double close = e->series->bars[e->t].close;
	const double move = e->position == 0 || e->entry_price <= 0.0 ? 0.0
	                                                              : (double)e->position * (close - e->entry_price);
	const double atr = e->atr[e->t];
	/* With no range at all, any move is off the scale. */
	const double unrealised = atr > 0.0 ? move / atr : (move > 0.0 ? 10.0 : (move < 0.0 ? -10.0 : 0.0));
	e->state[columns + 0] = (double)e->position;
	e->state[columns + 1] = pa_clamp(unrealised, -10.0, 10.0);
	e->state[columns + 2] = log1p((double)e->bars_held) / 5.0;
}

void pa_env_reset(pa_env* e, int32_t start, int32_t end)
{
	const int32_t warmup = e->features->warmup;
	e->t = start < warmup ? warmup : start;
	e->end = end > pa_env_last_bar(e) ? pa_env_last_bar(e) : end;
	if (e->end < e->t)
	{
		e->end = e->t;
	}
	e->position = 0;
	e->bars_held = 0;
	e->entry_price = e->series->bars[e->t].close;
	e->last_cost = 0.0;
	e->last_units = 0.0;
	e->last_gross = 0.0;
	pa_env_observe(e);
}

/* The cost of moving units of position at bar, at the bar's activity scale. Every charge is priced here, the switch and
   the liquidation an episode ends with alike, so the reward and the cost log take the same number. */
static double pa_env_charge(const pa_env* e, int32_t bar, double units)
{
	return e->cost_per_unit * e->cost_scale[bar] * units;
}

double pa_env_step(pa_env* e, int32_t action, bool* done)
{
	const int32_t target = pa_action_to_position(action);
	const int32_t previous = e->position;
	const double change = fabs((double)(target - previous));
	const bool next_open = e->config.next_open;
	const pa_bar* bars = e->series->bars;
	const int32_t t = e->t;

	e->last_cost = pa_env_charge(e, t, change);
	e->last_units = e->cost_scale[t] * change;

	if (target != previous)
	{
		e->entry_price = next_open ? bars[t + 1].open : bars[t].close;
		e->bars_held = 0;
	}
	else
	{
		e->bars_held += 1;
	}
	e->position = target;
	e->last_gross = (double)target * pa_env_step_return(e, t);
	if (next_open)
	{
		const double fill = log(bars[t + 1].open);
		e->last_gross = (double)previous * (fill - log(bars[t].close)) +
		                (double)target * (log(bars[t + 1].close) - fill);
	}

	double reward = e->last_gross - e->last_cost - e->config.hold_penalty * fabs((double)target);

	e->t += 1;
	*done = e->t >= e->end;
	if (*done)
	{
		/* Episodes finish flat, so no unrealised position can be banked. The liquidation is charged in the reward as well as
		   the log, for every bar format: the reward a learner trains on is what the cost log records. */
		const int32_t last = e->t - 1;
		const double held = fabs((double)e->position);
		const double exit_cost = pa_env_charge(e, last, held);
		e->last_cost += exit_cost;
		e->last_units += e->cost_scale[last] * held;
		if (next_open)
		{
			/* The scheduled flatten also fills at an open, not at the close that precedes it. */
			const double exit_gap = (double)target * (log(bars[t + 2].open) - log(bars[t + 1].close));
			e->last_gross += exit_gap;
			reward += exit_gap;
		}
		reward -= exit_cost;
		e->position = 0;
	}
	pa_env_observe(e);
	return reward;
}

typedef struct pa_gap_index
{
	int64_t gap;
	size_t index;
} pa_gap_index;

/* A stable merge sort by gap, so each group keeps its indices in ascending order. */
static void pa_sort_gaps(pa_gap_index* a, pa_gap_index* scratch, size_t n)
{
	for (size_t width = 1; width < n; width *= 2)
	{
		for (size_t lo = 0; lo < n; lo += 2 * width)
		{
			const size_t mid = lo + width < n ? lo + width : n;
			const size_t hi = lo + 2 * width < n ? lo + 2 * width : n;
			size_t i = lo;
			size_t j = mid;
			size_t k = lo;
			while (i < mid && j < hi)
			{
				scratch[k++] = a[j].gap < a[i].gap ? a[j++] : a[i++];
			}
			while (i < mid)
			{
				scratch[k++] = a[i++];
			}
			while (j < hi)
			{
				scratch[k++] = a[j++];
			}
		}
		memcpy(a, scratch, n * sizeof *a);
	}
}

dd_status pa_shuffled_returns(const double* source, size_t count, const pa_series* series, uint64_t seed, double* out,
                              dd_error* err)
{
	if (count != 0)
	{
		memmove(out, source, count * sizeof(double));
	}
	pa_rng r = pa_rng_make(seed);
	if (series == NULL || !series->generic)
	{
		for (size_t i = count; i > 1; i -= 1)
		{
			const size_t j = (size_t)pa_rng_index(&r, (int32_t)i);
			const double t = out[i - 1];
			out[i - 1] = out[j];
			out[j] = t;
		}
		return DD_OK;
	}
	if (count + 1 != series->count)
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "return series does not match OHLCV bars");
	}
	const dd_allocator* alloc = series->alloc;
	const size_t bytes = (count != 0 ? count : 1) * sizeof(pa_gap_index);
	pa_gap_index* groups = (pa_gap_index*)dd_alloc(alloc, bytes);
	pa_gap_index* scratch = (pa_gap_index*)dd_alloc(alloc, bytes);
	if (groups == NULL || scratch == NULL)
	{
		if (groups != NULL)
		{
			dd_free(alloc, groups, bytes);
		}
		if (scratch != NULL)
		{
			dd_free(alloc, scratch, bytes);
		}
		return pa_fail(err, DD_NO_MEMORY, "out of memory shuffling returns");
	}
	for (size_t i = 0; i < count; i += 1)
	{
		groups[i].gap = series->bars[i + 1].time - series->bars[i].time;
		groups[i].index = i;
	}
	pa_sort_gaps(groups, scratch, count);
	size_t start = 0;
	while (start < count)
	{
		size_t stop = start + 1;
		while (stop < count && groups[stop].gap == groups[start].gap)
		{
			stop += 1;
		}
		const pa_gap_index* g = groups + start;
		for (size_t i = stop - start; i > 1; i -= 1)
		{
			const size_t j = (size_t)pa_rng_index(&r, (int32_t)i);
			const double t = out[g[i - 1].index];
			out[g[i - 1].index] = out[g[j].index];
			out[g[j].index] = t;
		}
		start = stop;
	}
	dd_free(alloc, groups, bytes);
	dd_free(alloc, scratch, bytes);
	return DD_OK;
}
