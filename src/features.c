/* features.c - the streaming indicators and the feature builder. */

#include "features.h"

#include <stdio.h>

enum
{
	PA_RETURN_LAG_COUNT = 5,
	PA_EMA_FAST = 12,
	PA_EMA_MID = 48,
	PA_EMA_SLOW = 192,
	PA_VOL_SHORT = 60,
	PA_VOL_LONG = 1440,
	PA_RANGE_WINDOW = 300,
	PA_FLOW_WINDOW = 60,
	PA_WARMUP_BARS = PA_VOL_LONG + PA_RANGE_WINDOW,
	PA_HISTORY_DEPTH = 300 + 2,
};

static const int32_t PA_RETURN_LAGS[PA_RETURN_LAG_COUNT] = {1, 5, 15, 60, 300};

#define PA_CLAMP 5.0
#define PA_LEVEL_CLAMP 2.0 /* previous-day distances, in day ranges */
#define PA_DAY_MS INT64_C(86400000)
#define PA_TAU 6.283185307179586

/* ---- Streaming indicators ---------------------------------------------------------------------------------------- */

void pa_rolling_sum_init(pa_rolling_sum* r, double* buffer, int32_t window)
{
	r->buffer = buffer;
	r->window = window < 1 ? 1 : window;
	r->index = 0;
	r->count = 0;
	r->sum = 0.0;
	for (int32_t i = 0; i < r->window; i += 1)
	{
		buffer[i] = 0.0;
	}
}

double pa_rolling_sum_push(pa_rolling_sum* r, double x)
{
	r->sum += x - r->buffer[r->index];
	r->buffer[r->index] = x;
	r->index = (r->index + 1) % r->window;
	if (r->count < r->window)
	{
		r->count += 1;
	}
	return r->sum;
}

static pa_step_value* pa_deque_at(pa_deque* d, int32_t i)
{
	return &d->p[(d->head + i) % d->cap];
}

static void pa_deque_push_back(pa_deque* d, int64_t step, double value)
{
	pa_step_value* slot = pa_deque_at(d, d->len);
	slot->step = step;
	slot->value = value;
	d->len += 1;
}

static void pa_deque_pop_front(pa_deque* d)
{
	d->head = (d->head + 1) % d->cap;
	d->len -= 1;
}

void pa_rolling_extremes_init(pa_rolling_extremes* r, pa_step_value* storage, int32_t window)
{
	r->window = window < 1 ? 1 : window;
	r->step = 0;
	const pa_deque empty_min = {storage, r->window + 1, 0, 0};
	const pa_deque empty_max = {storage + r->window + 1, r->window + 1, 0, 0};
	r->min = empty_min;
	r->max = empty_max;
}

void pa_rolling_extremes_push(pa_rolling_extremes* r, double x)
{
	while (r->min.len != 0 && pa_deque_at(&r->min, r->min.len - 1)->value >= x)
	{
		r->min.len -= 1;
	}
	while (r->max.len != 0 && pa_deque_at(&r->max, r->max.len - 1)->value <= x)
	{
		r->max.len -= 1;
	}
	pa_deque_push_back(&r->min, r->step, x);
	pa_deque_push_back(&r->max, r->step, x);

	const int64_t cutoff = r->step - r->window + 1;
	while (pa_deque_at(&r->min, 0)->step < cutoff)
	{
		pa_deque_pop_front(&r->min);
	}
	while (pa_deque_at(&r->max, 0)->step < cutoff)
	{
		pa_deque_pop_front(&r->max);
	}
	r->step += 1;
}

double pa_rolling_extremes_min(const pa_rolling_extremes* r)
{
	return r->min.len == 0 ? 0.0 : r->min.p[r->min.head].value;
}

double pa_rolling_extremes_max(const pa_rolling_extremes* r)
{
	return r->max.len == 0 ? 0.0 : r->max.p[r->max.head].value;
}

void pa_history_init(pa_history* h, double* buffer, int32_t depth)
{
	h->buffer = buffer;
	h->size = (depth < 1 ? 1 : depth) + 1;
	h->index = 0;
	h->count = 0;
	for (int32_t i = 0; i < h->size; i += 1)
	{
		buffer[i] = 0.0;
	}
}

void pa_history_push(pa_history* h, double x)
{
	h->index = (h->index + 1) % h->size;
	h->buffer[h->index] = x;
	if (h->count < h->size)
	{
		h->count += 1;
	}
}

double pa_history_ago(const pa_history* h, int32_t n)
{
	const int32_t want = n < 0 ? 0 : (n >= h->size ? h->size - 1 : n);
	return h->buffer[((h->index - want) % h->size + h->size) % h->size];
}

void pa_daily_levels_init(pa_daily_levels* d)
{
	memset(d, 0, sizeof *d);
	d->day = INT64_MIN;
}

void pa_daily_levels_push(pa_daily_levels* d, const pa_bar* b, int64_t day)
{
	if (day != d->day)
	{
		if (d->started)
		{
			d->previous_high = d->high;
			d->previous_low = d->low;
			d->previous_close = d->close;
			d->has_previous = true;
		}
		d->day = day;
		d->high = b->high;
		d->low = b->low;
		d->started = true;
	}
	else
	{
		if (b->high > d->high)
		{
			d->high = b->high;
		}
		if (b->low < d->low)
		{
			d->low = b->low;
		}
	}
	d->close = b->close;
}

/* ---- The feature matrix ------------------------------------------------------------------------------------------ */

static const char* const pa_price_names[] = {"ret_1",     "ret_5",        "ret_15",      "ret_60",
                                             "ret_300",   "trend_fast",   "trend_slow",  "vol_ratio",
                                             "range_pos", "pd_range_pos", "pd_high_dist"};

static const char* const pa_binance_names[] = {"ret_1",     "ret_5",        "ret_15",       "ret_60",
                                               "ret_300",   "trend_fast",   "trend_slow",   "vol_ratio",
                                               "range_pos", "flow",         "activity",     "tod_sin",
                                               "tod_cos",   "pd_range_pos", "pd_high_dist", "activity_surprise",
                                               "tod_sin2",  "tod_cos2",     "dow_sin",      "dow_cos"};

_Static_assert(sizeof pa_binance_names / sizeof pa_binance_names[0] == PA_FEATURES_MAX, "the widest profile");

const char* const* pa_feature_names(bool price_only)
{
	return price_only ? pa_price_names : pa_binance_names;
}

int32_t pa_feature_count(bool price_only)
{
	return price_only ? (int32_t)(sizeof pa_price_names / sizeof pa_price_names[0])
	                  : (int32_t)(sizeof pa_binance_names / sizeof pa_binance_names[0]);
}

int32_t pa_features_column(const pa_features* m, const char* name, dd_error* err)
{
	for (int32_t i = 0; i < m->columns; i += 1)
	{
		if (strcmp(m->names[i], name) == 0)
		{
			return i;
		}
	}
	char buf[160];
	snprintf(buf, sizeof buf, "feature profile %s lacks %s", m->profile, name);
	pa_fail(err, DD_INVALID_ARGUMENT, buf);
	return -1;
}

void pa_features_schema(const pa_features* m, pa_text* out)
{
	for (int32_t i = 0; i < m->columns; i += 1)
	{
		if (i != 0)
		{
			pa_text_char(out, ',');
		}
		pa_text_cstr(out, m->names[i]);
	}
}

void pa_features_free(pa_features* m)
{
	if (m->data != NULL)
	{
		dd_free(m->alloc, m->data, m->rows * (size_t)m->columns * sizeof(double));
	}
	m->data = NULL;
	m->rows = 0;
}

/* Bounded or already-periodic columns are left out of the z-scoring. */
static bool pa_is_standardised(int32_t column, bool price_only)
{
	return column < 8 || (!price_only && (column == 9 || column == 10 || column == 15));
}

/* For a dimensionless denominator, such as a volatility of log returns, below which the ratio is noise. A quantity in
   price or volume units takes pa_ratio instead: any fixed floor there would treat the same market differently at
   different price scales. */
static double pa_safe_divide(double a, double b)
{
	return b > 1e-12 ? a / b : 0.0;
}

static double pa_ratio(double a, double b)
{
	return b > 0.0 ? a / b : 0.0;
}

struct pa_feature_builder
{
	int64_t interval_ms;
	bool price_only;
	int32_t warmup;
	int64_t seen;

	pa_history closes;
	pa_ema ema_fast;
	pa_ema ema_mid;
	pa_ema ema_slow;
	pa_rolling_sum sq_return_short;
	pa_rolling_sum sq_return_long;
	pa_rolling_sum true_range;
	pa_rolling_sum volume;
	pa_rolling_sum buy_volume;
	pa_rolling_sum trade_count;
	pa_ema trade_rate;
	pa_rolling_extremes range;
	pa_daily_levels levels;
	pa_stats hourly_activity[24];
	pa_stats stats[PA_FEATURES_MAX];
	double previous_close;
	const dd_allocator* alloc;

	double closes_buf[PA_HISTORY_DEPTH + 1];
	double sq_short_buf[PA_VOL_SHORT];
	double sq_long_buf[PA_VOL_LONG];
	double true_range_buf[PA_EMA_MID];
	double volume_buf[PA_FLOW_WINDOW];
	double buy_volume_buf[PA_FLOW_WINDOW];
	double trade_count_buf[PA_FLOW_WINDOW];
	pa_step_value range_buf[2 * (PA_RANGE_WINDOW + 1)];
};

pa_feature_builder* pa_feature_builder_create(int64_t interval_ms, bool price_only, const dd_allocator* alloc)
{
	pa_feature_builder* b = (pa_feature_builder*)dd_alloc(alloc, sizeof *b);
	if (b == NULL)
	{
		return NULL;
	}
	memset(b, 0, sizeof *b);
	b->alloc = alloc;
	b->interval_ms = interval_ms > 0 ? interval_ms : 1000;
	b->price_only = price_only;
	b->warmup = PA_WARMUP_BARS;
	pa_history_init(&b->closes, b->closes_buf, PA_HISTORY_DEPTH);
	b->ema_fast = pa_ema_make(PA_EMA_FAST);
	b->ema_mid = pa_ema_make(PA_EMA_MID);
	b->ema_slow = pa_ema_make(PA_EMA_SLOW);
	pa_rolling_sum_init(&b->sq_return_short, b->sq_short_buf, PA_VOL_SHORT);
	pa_rolling_sum_init(&b->sq_return_long, b->sq_long_buf, PA_VOL_LONG);
	pa_rolling_sum_init(&b->true_range, b->true_range_buf, PA_EMA_MID);
	pa_rolling_sum_init(&b->volume, b->volume_buf, PA_FLOW_WINDOW);
	pa_rolling_sum_init(&b->buy_volume, b->buy_volume_buf, PA_FLOW_WINDOW);
	pa_rolling_sum_init(&b->trade_count, b->trade_count_buf, PA_FLOW_WINDOW);
	b->trade_rate = pa_ema_make(PA_VOL_LONG);
	pa_rolling_extremes_init(&b->range, b->range_buf, PA_RANGE_WINDOW);
	pa_daily_levels_init(&b->levels);

	/* The previous session's levels need a rollover before they exist, which at a fine interval takes longer than the
	   indicator warmup. */
	const int64_t per_day = PA_DAY_MS / b->interval_ms;
	if (!price_only && per_day + 1 > b->warmup)
	{
		b->warmup = (int32_t)(per_day + 1);
	}
	return b;
}

void pa_feature_builder_destroy(pa_feature_builder* b)
{
	if (b != NULL)
	{
		dd_free(b->alloc, b, sizeof *b);
	}
}

int32_t pa_feature_builder_warmup(const pa_feature_builder* b)
{
	return b->warmup;
}

static double pa_log_return(bool price_only, double close, double past)
{
	return pa_log_change(past, close, price_only);
}

dd_status pa_feature_builder_push(pa_feature_builder* b, const pa_bar* bar, int64_t session, double* out, dd_error* err)
{
	const bool price_only = b->price_only;
	const int32_t width = pa_feature_count(price_only);
	for (int32_t i = 0; i < width; i += 1)
	{
		out[i] = 0.0;
	}

	const double close = bar->close;
	const double previous = b->seen == 0 ? close : b->previous_close;
	const double r1 = pa_log_return(price_only, close, previous);

	pa_history_push(&b->closes, close);
	pa_rolling_extremes_push(&b->range, close);

	const double fast = pa_ema_push(&b->ema_fast, close);
	const double mid = pa_ema_push(&b->ema_mid, close);
	const double slow = pa_ema_push(&b->ema_slow, close);

	const double short_var = pa_rolling_sum_push(&b->sq_return_short, r1 * r1) / PA_VOL_SHORT;
	const double long_var = pa_rolling_sum_push(&b->sq_return_long, r1 * r1) / PA_VOL_LONG;
	const double short_vol = sqrt(short_var);
	const double long_vol = sqrt(long_var);

	const double range = pa_ratio(bar->high - bar->low, close);
	const double atr = pa_safe_divide(pa_rolling_sum_push(&b->true_range, range), PA_EMA_MID) * close;

	/* Returns are divided by their own horizon's volatility so a quiet hour and a violent one produce comparable
	   numbers. */
	for (int32_t i = 0; i < PA_RETURN_LAG_COUNT; i += 1)
	{
		const int32_t lag = PA_RETURN_LAGS[i];
		const double past = pa_history_ago(&b->closes, lag);
		const double raw = pa_log_return(price_only, close, past);
		out[i] = pa_safe_divide(raw, short_vol * sqrt((double)lag));
	}

	out[5] = pa_ratio(fast - mid, atr);
	out[6] = pa_ratio(mid - slow, atr);
	out[7] = short_vol > 0.0 && long_vol > 0.0 ? log(short_vol / long_vol) : 0.0;

	const double low = pa_rolling_extremes_min(&b->range);
	const double high = pa_rolling_extremes_max(&b->range);
	out[8] = high > low ? (close - low) / (high - low) - 0.5 : 0.0;

	pa_daily_levels_push(&b->levels, bar, session);
	if (price_only && !b->levels.has_previous && b->seen + 1 > b->warmup)
	{
		b->warmup = (int32_t)(b->seen + 1);
	}
	const double span = b->levels.has_previous ? b->levels.previous_high - b->levels.previous_low : 0.0;
	if (span > 0.0)
	{
		out[price_only ? 9 : 13] = pa_clamp((close - b->levels.previous_low) / span - 0.5, -PA_LEVEL_CLAMP,
		                                    PA_LEVEL_CLAMP);
		out[price_only ? 10 : 14] = pa_clamp((close - b->levels.previous_high) / span, -PA_LEVEL_CLAMP, PA_LEVEL_CLAMP);
	}

	if (!price_only)
	{
		const double volume = pa_rolling_sum_push(&b->volume, bar->volume);
		const double buys = pa_rolling_sum_push(&b->buy_volume, bar->buy_volume);
		const double trades = pa_rolling_sum_push(&b->trade_count, (double)bar->trades);
		const double rate = pa_ema_push(&b->trade_rate, (double)bar->trades);
		out[9] = pa_ratio(2.0 * buys - volume, volume);
		out[10] = log((trades + 1.0) / (rate * PA_FLOW_WINDOW + 1.0));
		const double day_fraction = (double)(bar->time % PA_DAY_MS) / (double)PA_DAY_MS;
		out[11] = sin(day_fraction * PA_TAU);
		out[12] = cos(day_fraction * PA_TAU);

		/* Remove this hour's own causal activity norm, not a whole-file average. */
		const int32_t hour = (int32_t)pa_floor_mod(bar->time / 3600000, 24);
		const double norm = b->hourly_activity[hour].mean;
		if (b->hourly_activity[hour].count > 24 && norm > 0.0)
		{
			out[15] = log(((double)bar->trades + 1.0) / (norm + 1.0));
		}
		pa_stats_push(&b->hourly_activity[hour], (double)bar->trades);

		out[16] = sin(day_fraction * 2.0 * PA_TAU);
		out[17] = cos(day_fraction * 2.0 * PA_TAU);

		const double weekday = (double)((bar->time / PA_DAY_MS + 3) % 7) / 7.0;
		out[18] = sin(weekday * PA_TAU);
		out[19] = cos(weekday * PA_TAU);
	}

	for (int32_t i = 0; i < width; i += 1)
	{
		if (!pa_finite(out[i]))
		{
			if (price_only)
			{
				char buf[96];
				snprintf(buf, sizeof buf, "nonfinite OHLC feature %s", pa_price_names[i]);
				return pa_fail(err, DD_INVALID_ARGUMENT, buf);
			}
			out[i] = 0.0;
		}
		if (!pa_is_standardised(i, price_only))
		{
			continue;
		}
		pa_stats_push(&b->stats[i], out[i]);
		const double sd = pa_stats_sd(&b->stats[i]);
		out[i] = sd > 1e-12 ? pa_clamp((out[i] - b->stats[i].mean) / sd, -PA_CLAMP, PA_CLAMP) : 0.0;
	}

	b->previous_close = close;
	b->seen += 1;
	return DD_OK;
}

dd_status pa_build_features(const pa_series* s, pa_features* out, dd_error* err)
{
	memset(out, 0, sizeof *out);
	out->alloc = s->alloc;
	out->profile = s->generic ? "ohlc-v1" : "binance-v1";
	out->names = pa_feature_names(s->generic);
	out->columns = pa_feature_count(s->generic);
	const size_t width = (size_t)out->columns;
	size_t bytes = 0;
	if (!dd_mul_size(s->count, width * sizeof(double), &bytes))
	{
		return pa_fail(err, DD_NO_MEMORY, "out of memory building features");
	}
	if (bytes != 0)
	{
		out->data = (double*)dd_alloc(s->alloc, bytes);
		if (out->data == NULL)
		{
			return pa_fail(err, DD_NO_MEMORY, "out of memory building features");
		}
	}
	out->rows = s->count;

	pa_feature_builder* b = pa_feature_builder_create(s->interval_ms, s->generic, s->alloc);
	if (b == NULL)
	{
		pa_features_free(out);
		return pa_fail(err, DD_NO_MEMORY, "out of memory building features");
	}
	for (size_t i = 0; i < s->count; i += 1)
	{
		const dd_status st = pa_feature_builder_push(b, &s->bars[i], pa_series_session(s, i), out->data + i * width,
		                                             err);
		if (st != DD_OK)
		{
			pa_feature_builder_destroy(b);
			pa_features_free(out);
			return st;
		}
	}
	out->warmup = pa_feature_builder_warmup(b);
	pa_feature_builder_destroy(b);
	return DD_OK;
}
