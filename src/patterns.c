/* patterns.c - the pattern study: buckets of forward return against a block-permutation null. */

#include "patterns.h"

#include <inttypes.h>
#include <stdio.h>

#include "bars.h"
#include "features.h"

#define PA_DISTANCE_HALF_BUCKETS 4 /* so 2*K+1 buckets, the ends open */
#define PA_LABELS_MAX 24
#define PA_GROUPS_MAX 10

/* Buckets below this are reported but excluded from the multiple-testing scan, because a handful of samples produces a
   meaningless t. */
#define PA_MIN_BUCKET 200

pa_patterns_config pa_patterns_config_default(void)
{
	pa_patterns_config c;
	memset(&c, 0, sizeof c);
	snprintf(c.bars_path, sizeof c.bars_path, "%s", "data/bars/bars.bin");
	c.bucket_width = 0.25;
	c.shuffles = 200;
	c.block = 0;
	c.cost_bps = 5.0;
	c.seed = 1;
	return c;
}

typedef struct pa_bucket
{
	int64_t n;
	double sum;
	double sum_sq;
} pa_bucket;

static void pa_bucket_add(pa_bucket* b, double r)
{
	b->n += 1;
	b->sum += r;
	b->sum_sq += r * r;
}

static double pa_bucket_mean(const pa_bucket* b)
{
	return b->n > 0 ? b->sum / (double)b->n : 0.0;
}

static double pa_bucket_sd(const pa_bucket* b)
{
	if (b->n < 2)
	{
		return 0.0;
	}
	const double m = pa_bucket_mean(b);
	const double variance = (b->sum_sq - (double)b->n * m * m) / (double)(b->n - 1);
	return variance > 0.0 ? sqrt(variance) : 0.0;
}

static double pa_bucket_se(const pa_bucket* b)
{
	return b->n > 1 ? pa_bucket_sd(b) / sqrt((double)b->n) : 0.0;
}

static double pa_bucket_t(const pa_bucket* b)
{
	const double se = pa_bucket_se(b);
	return se > 0.0 ? pa_bucket_mean(b) / se : 0.0;
}

/* One way of slicing the samples. index is parallel to the return series; -1 means the sample does not belong to any
   bucket. */
typedef struct pa_grouping
{
	const char* name;
	int32_t label_count;
	char labels[PA_LABELS_MAX][64];
	int32_t* index;
} pa_grouping;

static void pa_accumulate(const pa_grouping* group, const double* values, size_t from, size_t to,
                          pa_bucket out[PA_LABELS_MAX])
{
	memset(out, 0, PA_LABELS_MAX * sizeof(pa_bucket));
	for (size_t i = from; i < to; i += 1)
	{
		const int32_t b = group->index[i];
		if (b >= 0)
		{
			pa_bucket_add(&out[b], values[i]);
		}
	}
}

static double pa_max_abs_t(const pa_bucket* buckets, int32_t count)
{
	double worst = 0.0;
	for (int32_t b = 0; b < count; b += 1)
	{
		if (buckets[b].n >= PA_MIN_BUCKET)
		{
			worst = pa_max(worst, fabs(pa_bucket_t(&buckets[b])));
		}
	}
	return worst;
}

static double pa_group_max_abs_t(const pa_grouping* group, const double* values, size_t n)
{
	pa_bucket buckets[PA_LABELS_MAX];
	pa_accumulate(group, values, 0, n, buckets);
	return pa_max_abs_t(buckets, group->label_count);
}

static void pa_sift(double* v, size_t root, size_t end)
{
	for (;;)
	{
		size_t child = 2 * root + 1;
		if (child >= end)
		{
			return;
		}
		if (child + 1 < end && v[child] < v[child + 1])
		{
			child += 1;
		}
		if (!(v[root] < v[child]))
		{
			return;
		}
		const double held = v[root];
		v[root] = v[child];
		v[child] = held;
		root = child;
	}
}

static void pa_sort_reals(double* v, size_t n)
{
	for (size_t i = n / 2; i > 0; i -= 1)
	{
		pa_sift(v, i - 1, n);
	}
	for (size_t end = n; end > 1; end -= 1)
	{
		const double held = v[0];
		v[0] = v[end - 1];
		v[end - 1] = held;
		pa_sift(v, 0, end - 1);
	}
}

/* Permuting the returns while holding the bucket assignment fixed gives the distribution of the largest t any bucket
   reaches by chance. Comparing against that, rather than against 1.96, is what accounts for the fact that every bucket
   is a separate test.

   One permutation serves every grouping. Reshuffling per test costs as many passes as there are tests and buys nothing:
   each grouping's own null is still a valid draw from the same shuffled series.

   Blocks are whole days. Shuffling single bars would assume they are exchangeable, but bucket membership persists for
   hours and volatility clusters, so a bar-level null is far too narrow and calls almost everything significant. */
static bool pa_null_thresholds(const pa_grouping* const* groups, size_t group_count, const double* values, size_t n,
                               int32_t shuffles, int32_t block, uint64_t seed, const dd_allocator* alloc,
                               double thresholds[PA_GROUPS_MAX])
{
	pa_rng generator = pa_rng_make(seed);
	const size_t width = (size_t)(block > 0 ? block : 1);
	const size_t count = n / width;
	if (count < 2)
	{
		for (size_t g = 0; g < group_count; g += 1)
		{
			thresholds[g] = (double)NAN;
		}
		return true;
	}
	const size_t rounds = (size_t)(shuffles > 0 ? shuffles : 0);
	size_t* order = (size_t*)dd_alloc(alloc, count * sizeof(size_t));
	double* permuted = (double*)dd_alloc(alloc, n * sizeof(double));
	double* maxima = (double*)dd_alloc(alloc, (group_count * rounds + 1) * sizeof(double));
	const bool ok = order != NULL && permuted != NULL && maxima != NULL;
	if (ok)
	{
		for (size_t i = 0; i < count; i += 1)
		{
			order[i] = i;
		}
		for (size_t i = 0; i < n; i += 1)
		{
			permuted[i] = 0.0;
		}
		for (size_t s = 0; s < rounds; s += 1)
		{
			for (size_t i = count; i > 1; i -= 1)
			{
				const size_t j = (size_t)pa_rng_index(&generator, (int32_t)i);
				const size_t held = order[i - 1];
				order[i - 1] = order[j];
				order[j] = held;
			}
			for (size_t b = 0; b < count; b += 1)
			{
				memcpy(permuted + b * width, values + order[b] * width, width * sizeof(double));
			}
			memcpy(permuted + count * width, values + count * width, (n - count * width) * sizeof(double));
			for (size_t g = 0; g < group_count; g += 1)
			{
				maxima[g * rounds + s] = pa_group_max_abs_t(groups[g], permuted, n);
			}
		}

		/* A null that never moves the statistic cannot test it. Whole-day blocks keep every bar's hour, so the
		   hour-of-day maximum came back from every shuffle unchanged and its verdict, SURVIVES included, was decided by
		   rounding. */
		for (size_t g = 0; g < group_count; g += 1)
		{
			double* m = maxima + g * rounds;
			const double observed = pa_group_max_abs_t(groups[g], values, n);
			bool moved = false;
			for (size_t s = 0; s < rounds && !moved; s += 1)
			{
				moved = fabs(m[s] - observed) > 1e-9 * pa_max(1.0, observed);
			}
			pa_sort_reals(m, rounds);
			thresholds[g] = moved ? m[(size_t)((double)rounds * 0.95)] : (double)NAN;
		}
	}
	if (order != NULL)
	{
		dd_free(alloc, order, count * sizeof(size_t));
	}
	if (permuted != NULL)
	{
		dd_free(alloc, permuted, n * sizeof(double));
	}
	if (maxima != NULL)
	{
		dd_free(alloc, maxima, (group_count * rounds + 1) * sizeof(double));
	}
	return ok;
}

/* How long the implied position lasts, not how long the bucket lasts. A momentum bucket can persist all day while the
   position it implies flips every bar, and it is the position that pays the round trip. */
static void pa_mean_position_run(const pa_grouping* group, const int8_t* side, size_t n, double out[PA_LABELS_MAX])
{
	int64_t runs[PA_LABELS_MAX];
	int64_t total[PA_LABELS_MAX];
	memset(runs, 0, sizeof runs);
	memset(total, 0, sizeof total);
	int32_t previous = -1;
	int8_t previous_side = 0;
	for (size_t i = 0; i < n; i += 1)
	{
		const int32_t b = group->index[i];
		const int8_t s = side[i];
		if (b >= 0 && s != 0)
		{
			total[b] += 1;
			if (b != previous || s != previous_side)
			{
				runs[b] += 1;
			}
		}
		previous = b;
		previous_side = s;
	}
	for (int32_t b = 0; b < PA_LABELS_MAX; b += 1)
	{
		out[b] = runs[b] > 0 ? (double)total[b] / (double)runs[b] : 0.0;
	}
}

static void pa_report(const pa_grouping* group, const double* values, const int8_t* side, size_t total,
                      double threshold, double cost_bps, const char* statistic, const dd_allocator* alloc)
{
	const size_t half = total / 2;
	pa_bucket full[PA_LABELS_MAX];
	pa_bucket first[PA_LABELS_MAX];
	pa_bucket second[PA_LABELS_MAX];
	pa_accumulate(group, values, 0, total, full);
	pa_accumulate(group, values, 0, half, first);
	pa_accumulate(group, values, half, total, second);

	pa_bucket pooled = {0, 0.0, 0.0};
	for (int32_t b = 0; b < group->label_count; b += 1)
	{
		pooled.n += full[b].n;
		pooled.sum += full[b].sum;
		pooled.sum_sq += full[b].sum_sq;
	}

	pa_text t;
	pa_text_init(&t, alloc);
	pa_text_char(&t, '\n');
	pa_text_cstr(&t, statistic);
	pa_text_char(&t, ' ');
	pa_text_cstr(&t, group->name);
	pa_text_char(&t, '\n');
	pa_out(pa_text_c(&t));
	pa_text_free(&t);
	pa_out("  bucket              n    mean       se       t      1st      2nd     hold    need\n");

	double runs[PA_LABELS_MAX];
	pa_mean_position_run(group, side, total, runs);

	char buf[256];
	for (int32_t b = 0; b < group->label_count; b += 1)
	{
		const pa_bucket* f = &full[b];
		if (f->n == 0)
		{
			continue;
		}
		const double bps = pa_bucket_mean(f) * 10000.0;
		const double need = fabs(bps) > 1e-9 ? cost_bps / fabs(bps) : 1e9;
		const bool real = fabs(pa_bucket_t(f)) > threshold && f->n >= PA_MIN_BUCKET;
		snprintf(buf, sizeof buf, "  %-14s %7" PRId64 " %7.3f  %7.3f  %6.2f  %7.3f  %7.3f %8.1f %7.0f%s\n",
		         group->labels[b], f->n, bps, pa_bucket_se(f) * 10000.0, pa_bucket_t(f),
		         pa_bucket_mean(&first[b]) * 10000.0, pa_bucket_mean(&second[b]) * 10000.0, runs[b], need,
		         real && runs[b] > need ? "  PAYS" : "");
		pa_out(buf);
	}

	/* The permutation null preserves the pooled mean, so it can only find a difference between buckets. Whether the
	   whole sample sits away from zero is a separate question, so it gets its own line. */
	snprintf(buf, sizeof buf, "  %-14s %7" PRId64 " %7.3f  %7.3f  %6.2f\n", "ALL", pooled.n,
	         pa_bucket_mean(&pooled) * 10000.0, pa_bucket_se(&pooled) * 10000.0, pa_bucket_t(&pooled));
	pa_out(buf);
	const double observed = pa_max_abs_t(full, group->label_count);

	if (threshold != threshold)
	{
		snprintf(buf, sizeof buf,
		         "  largest |t| %.2f  ->  UNTESTED: the block shuffle never moved it; whole-day blocks keep\n"
		         "  every bar's hour and fewer than two blocks keep everything, so pass a --block of part of a day\n",
		         observed);
		pa_out(buf);
		return;
	}
	snprintf(buf, sizeof buf, "  largest |t| %.2f against a shuffled 95%% of %.2f  ->  %s\n", observed, threshold,
	         observed > threshold ? "SURVIVES the permutation test" : "no better than chance");
	pa_out(buf);
}

static int32_t pa_distance_bucket(double distance, double width, int32_t half)
{
	/* Clamped as a double: a distance far outside the buckets, or not a number, has no int32 of its own. */
	const double q = floor(distance / width);
	if (!(q >= -(double)half))
	{
		return 0;
	}
	return q >= (double)half ? 2 * half : (int32_t)q + half;
}

static void pa_distance_labels(pa_grouping* group, const char* name, double width, int32_t half)
{
	group->name = name;
	group->label_count = 2 * half + 1;
	for (int32_t b = 0; b <= 2 * half; b += 1)
	{
		const double low = (double)(b - half) * width;
		char* label = group->labels[b];
		if (b == 0)
		{
			snprintf(label, 64, "< %+.2f", low + width);
		}
		else if (b == 2 * half)
		{
			snprintf(label, 64, ">= %+.2f", low);
		}
		else
		{
			snprintf(label, 64, "%+.2f..%+.2f", low, low + width);
		}
	}
}

/* Everything the study holds, kept off the stack. */
typedef struct pa_study
{
	pa_series series;
	pa_grouping hour;
	pa_grouping weekday;
	pa_grouping to_high;
	pa_grouping to_low;
	pa_grouping to_close;
	pa_grouping in_range;
	pa_grouping surprise;
	pa_grouping trade_size;
	pa_grouping vwap_side;
	pa_grouping impact;
	double* returns;
	double* momentum; /* payoff of holding the previous bar's direction */
	int8_t* drift_side;
	int8_t* momentum_side;
	size_t cap;
	size_t samples;
} pa_study;

static pa_grouping* pa_study_group(pa_study* s, size_t g)
{
	pa_grouping* all[PA_GROUPS_MAX] = {&s->hour,     &s->weekday,  &s->to_high,    &s->to_low,    &s->to_close,
	                                   &s->in_range, &s->surprise, &s->trade_size, &s->vwap_side, &s->impact};
	return all[g];
}

static void pa_study_free(pa_study* s, const dd_allocator* alloc)
{
	const size_t cap = s->cap != 0 ? s->cap : 1;
	if (s->returns != NULL)
	{
		dd_free(alloc, s->returns, cap * sizeof(double));
	}
	if (s->momentum != NULL)
	{
		dd_free(alloc, s->momentum, cap * sizeof(double));
	}
	if (s->drift_side != NULL)
	{
		dd_free(alloc, s->drift_side, cap);
	}
	if (s->momentum_side != NULL)
	{
		dd_free(alloc, s->momentum_side, cap);
	}
	for (size_t g = 0; g < PA_GROUPS_MAX; g += 1)
	{
		pa_grouping* group = pa_study_group(s, g);
		if (group->index != NULL)
		{
			dd_free(alloc, group->index, cap * sizeof(int32_t));
		}
	}
	pa_series_free(&s->series);
}

static bool pa_study_allocate(pa_study* s, size_t cap, const dd_allocator* alloc)
{
	s->cap = cap;
	const size_t n = cap != 0 ? cap : 1;
	s->returns = (double*)dd_alloc(alloc, n * sizeof(double));
	s->momentum = (double*)dd_alloc(alloc, n * sizeof(double));
	s->drift_side = (int8_t*)dd_alloc(alloc, n);
	s->momentum_side = (int8_t*)dd_alloc(alloc, n);
	bool ok = s->returns != NULL && s->momentum != NULL && s->drift_side != NULL && s->momentum_side != NULL;
	for (size_t g = 0; g < PA_GROUPS_MAX; g += 1)
	{
		pa_grouping* group = pa_study_group(s, g);
		group->index = (int32_t*)dd_alloc(alloc, n * sizeof(int32_t));
		ok = ok && group->index != NULL;
	}
	return ok;
}

static int32_t pa_study_run(pa_study* x, const pa_patterns_config* config, const dd_allocator* alloc, dd_error* err)
{
	pa_series* series = &x->series;
	if (pa_read_bars(config->bars_path, series, err) != DD_OK)
	{
		return 2;
	}
	if (series->generic && config->block == 0)
	{
		pa_fail(err, DD_INVALID_ARGUMENT,
		        "OHLCV patterns require an explicit --block in observed bars; a session is not necessarily 24 hours");
		return 2;
	}
	if (series->count < 5000)
	{
		pa_fail(err, DD_INVALID_ARGUMENT, "not enough bars; build a longer range first");
		return 2;
	}
	const size_t count = series->count;

	pa_text t;
	pa_text_init(&t, alloc);
	char first[PA_TIME_TEXT];
	char last[PA_TIME_TEXT];
	pa_format_time_ms(series->bars[0].time, first);
	pa_format_time_ms(series->bars[count - 1].time, last);
	pa_text_cstr(&t, "bars      ");
	pa_text_u64(&t, count);
	pa_text_cstr(&t, " x ");
	pa_text_i64(&t, series->interval_ms);
	pa_text_cstr(&t, "ms  ");
	pa_text_cstr(&t, first);
	pa_text_cstr(&t, " .. ");
	pa_text_cstr(&t, last);
	pa_text_char(&t, '\n');
	pa_out(pa_text_c(&t));
	pa_text_clear(&t);

	if (!pa_study_allocate(x, count, alloc))
	{
		pa_text_free(&t);
		pa_fail(err, DD_NO_MEMORY, "out of memory for the pattern study");
		return 2;
	}

	const double width = config->bucket_width;
	const int32_t k = PA_DISTANCE_HALF_BUCKETS;
	x->hour.name = "by hour of day (UTC)";
	x->hour.label_count = 24;
	for (int32_t h = 0; h < 24; h += 1)
	{
		snprintf(x->hour.labels[h], 64, "%02" PRId32 ":00", h);
	}
	static const char* const days[] = {"Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"};
	x->weekday.name = "by day of week";
	x->weekday.label_count = 7;
	for (int32_t d = 0; d < 7; d += 1)
	{
		snprintf(x->weekday.labels[d], 64, "%s", days[d]);
	}
	pa_distance_labels(&x->to_high, "by distance to previous day high (previous day ranges)", width, k);
	pa_distance_labels(&x->to_low, "by distance to previous day low (previous day ranges)", width, k);
	pa_distance_labels(&x->to_close, "by distance to previous day close (previous day ranges)", width, k);
	pa_distance_labels(&x->in_range, "by position in the previous day range (0 = low, 1 = high)", width, k);
	pa_distance_labels(&x->surprise, "by activity against this hour's own norm (log ratio)", width, k);
	pa_distance_labels(&x->trade_size, "by average trade size against its norm (log ratio)", width, k);
	pa_distance_labels(&x->vwap_side, "by close against the bar's own vwap (bar ranges)", width, k);
	pa_distance_labels(&x->impact, "by price impact per unit volume against its norm (log ratio)", width, k);
	if (series->generic)
	{
		x->to_high.name = "by distance to previous session high (previous session ranges)";
		x->to_low.name = "by distance to previous session low (previous session ranges)";
		x->to_close.name = "by distance to previous session close (previous session ranges)";
		x->in_range.name = "by position in the previous session range (0 = low, 1 = high)";
		pa_out("UNAVAILABLE: UTC seasonality and trade-flow/activity/VWAP/impact studies in the OHLCV profile\n");
	}

	/* Everything below is streamed in bar order, so no statistic can read a bar later than the one it is attributed
	   to. */
	pa_daily_levels levels;
	pa_daily_levels_init(&levels);
	pa_stats hourly_activity[24];
	memset(hourly_activity, 0, sizeof hourly_activity);
	pa_stats size_norm = {0, 0.0, 0.0};
	pa_stats impact_norm = {0, 0.0, 0.0};

	size_t n = 0;
	for (size_t i = 0; i + 1 < count; i += 1)
	{
		const pa_bar* b = &series->bars[i];
		pa_daily_levels_push(&levels, b, pa_series_session(series, i));

		const int32_t h = (int32_t)pa_floor_mod(b->time / 3600000, 24);
		const double norm = hourly_activity[h].mean;
		const int64_t seen = hourly_activity[h].count;
		pa_stats_push(&hourly_activity[h], (double)b->trades);

		if (i == 0 || !levels.has_previous || b->close <= 0.0)
		{
			continue;
		}

		/* Yesterday's own range is the natural scale for yesterday's levels. An intraday ATR puts almost every sample
		   in the tails and measures nothing. */
		const double span = levels.previous_high - levels.previous_low;
		if (span <= 0.0)
		{
			continue;
		}
		const double previous = series->bars[i - 1].close;
		const double next = series->bars[i + 1].close;
		if (previous <= 0.0 || next <= 0.0)
		{
			continue;
		}

		const double forward = series->generic ? log(next) - log(b->close) : log(next / b->close);
		const double behind = series->generic ? log(b->close) - log(previous) : log(b->close / previous);

		x->returns[n] = forward;
		x->momentum[n] = behind > 0.0 ? forward : (behind < 0.0 ? -forward : 0.0);

		/* Drift implies a position held for as long as the bucket holds; momentum implies one that flips with the
		   previous bar. */
		x->drift_side[n] = 1;
		x->momentum_side[n] = (int8_t)(behind > 0.0 ? 1 : (behind < 0.0 ? -1 : 0));

		const int64_t day = b->time / 86400000;
		x->hour.index[n] = h;
		x->weekday.index[n] = (int32_t)pa_floor_mod(day + 3, 7); /* epoch day 0 was a Thursday */

		x->to_high.index[n] = pa_distance_bucket((b->close - levels.previous_high) / span, width, k);
		x->to_low.index[n] = pa_distance_bucket((b->close - levels.previous_low) / span, width, k);
		x->to_close.index[n] = pa_distance_bucket((b->close - levels.previous_close) / span, width, k);
		x->in_range.index[n] = pa_distance_bucket((b->close - levels.previous_low) / span - 0.5, width, k);

		/* The norm is built only from earlier days, so this is a surprise the agent could actually have known about at
		   the time. */
		x->surprise.index[n] = seen > 50 && norm > 0.0
		                           ? pa_distance_bucket(log(((double)b->trades + 1.0) / (norm + 1.0)), width, k)
		                           : -1;

		/* Participant proxies. Average trade size separates institutional from retail flow; close against the bar's
		   own vwap says which side was aggressive and when; impact per unit volume is a depth measure, so it stands in
		   for how much market maker capacity is present. */
		const double size = b->trades > 0 ? b->volume / (double)b->trades : 0.0;
		const double log_size = size > 0.0 ? log(size) : 0.0;
		x->trade_size.index[n] = size > 0.0 && size_norm.count > 500
		                             ? pa_distance_bucket(log_size - size_norm.mean, width, k)
		                             : -1;
		if (size > 0.0)
		{
			pa_stats_push(&size_norm, log_size);
		}

		const double bar_range = b->high - b->low;
		const double vwap = b->volume > 0.0 ? b->quote / b->volume : 0.0;
		x->vwap_side.index[n] = bar_range > 0.0 && vwap > 0.0
		                            ? pa_distance_bucket((b->close - vwap) / bar_range, width, k)
		                            : -1;

		const double behind_abs = fabs(behind);
		const double depth = b->volume > 0.0 ? log((behind_abs + 1e-9) / sqrt(b->volume)) : 0.0;
		x->impact.index[n] = b->volume > 0.0 && impact_norm.count > 500
		                         ? pa_distance_bucket(depth - impact_norm.mean, width, k)
		                         : -1;
		if (b->volume > 0.0)
		{
			pa_stats_push(&impact_norm, depth);
		}
		n += 1;
	}
	x->samples = n;

	if (n < 1000)
	{
		pa_text_free(&t);
		pa_fail(err, DD_INVALID_ARGUMENT, "too few usable bars after the first session");
		return 2;
	}

	pa_text_cstr(&t, "samples   ");
	pa_text_u64(&t, n);
	pa_text_cstr(&t, "  (mean and se are basis points per bar)\ncontrol   ");
	pa_text_i64(&t, config->shuffles);
	pa_text_cstr(&t, " permutations, bucket assignment held fixed\n");
	pa_text_cstr(&t, "\ndrift     mean forward return: does the bucket say which way\n");
	pa_text_cstr(&t, "momentum  mean of the previous bar's direction held one bar: positive is\n");
	pa_text_cstr(&t, "          trend, negative is reversion, and either is tradeable\n");

	const pa_grouping* groups[PA_GROUPS_MAX];
	size_t group_count = 0;
	if (series->generic)
	{
		groups[0] = &x->to_high;
		groups[1] = &x->to_low;
		groups[2] = &x->to_close;
		groups[3] = &x->in_range;
		group_count = 4;
	}
	else
	{
		for (size_t g = 0; g < PA_GROUPS_MAX; g += 1)
		{
			groups[g] = pa_study_group(x, g);
		}
		group_count = PA_GROUPS_MAX;
	}

	const int32_t block = config->block > 0 ? config->block
	                                        : (int32_t)(86400000 / (series->interval_ms > 0 ? series->interval_ms : 1));
	pa_text_cstr(&t, "block     ");
	pa_text_i64(&t, block);
	pa_text_cstr(&t, " bars per permutation block\n");
	pa_out(pa_text_c(&t));
	pa_text_clear(&t);

	double drift_null[PA_GROUPS_MAX];
	if (!pa_null_thresholds(groups, group_count, x->returns, n, config->shuffles, block, config->seed, alloc,
	                        drift_null))
	{
		pa_text_free(&t);
		pa_fail(err, DD_NO_MEMORY, "out of memory for the permutation test");
		return 2;
	}
	for (size_t g = 0; g < group_count; g += 1)
	{
		pa_report(groups[g], x->returns, x->drift_side, n, drift_null[g], config->cost_bps, "drift", alloc);
	}

	double momentum_null[PA_GROUPS_MAX];
	if (!pa_null_thresholds(groups, group_count, x->momentum, n, config->shuffles, block, config->seed + 1, alloc,
	                        momentum_null))
	{
		pa_text_free(&t);
		pa_fail(err, DD_NO_MEMORY, "out of memory for the permutation test");
		return 2;
	}
	for (size_t g = 0; g < group_count; g += 1)
	{
		pa_report(groups[g], x->momentum, x->momentum_side, n, momentum_null[g], config->cost_bps, "momentum", alloc);
	}

	pa_text_cstr(&t,
	             "\nhold is how long the implied position lasts, need is how many bars it must be\nheld to cover a ");
	pa_text_g(&t, config->cost_bps);
	pa_text_cstr(&t, " bps round trip. PAYS needs hold > need AND a t\n"
	                 "beyond the permutation threshold. Significance without persistence is not an edge.\n");
	pa_out(pa_text_c(&t));
	pa_text_free(&t);
	return 0;
}

int32_t pa_run_patterns(const pa_patterns_config* config, const dd_allocator* alloc, dd_error* err)
{
	pa_study* x = (pa_study*)dd_alloc(alloc, sizeof(pa_study));
	if (x == NULL)
	{
		pa_fail(err, DD_NO_MEMORY, "out of memory for the pattern study");
		return 2;
	}
	memset(x, 0, sizeof *x);
	pa_series_init(&x->series, alloc);
	const int32_t code = pa_study_run(x, config, alloc, err);
	pa_study_free(x, alloc);
	dd_free(alloc, x, sizeof(pa_study));
	return code;
}
