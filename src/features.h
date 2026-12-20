/* features.h - the observation the agents see. Every indicator here is a streaming object: it takes one value at a
 * time and never holds the series, so it is structurally incapable of reading forwards. */

#ifndef PA_FEATURES_H
#define PA_FEATURES_H

#include "bars.h"
#include "common.h"

/* ---- Streaming indicators ---------------------------------------------------------------------------------------- */

typedef struct pa_ema
{
	double alpha;
	double value;
	bool started;
} pa_ema;

static inline pa_ema pa_ema_make(int32_t span)
{
	pa_ema e = {2.0 / ((double)span + 1.0), 0.0, false};
	return e;
}

static inline double pa_ema_push(pa_ema* e, double x)
{
	if (!e->started)
	{
		e->value = x;
		e->started = true;
	}
	else
	{
		e->value += e->alpha * (x - e->value);
	}
	return e->value;
}

/* A sum over the last window values, in the caller's buffer of window doubles. */
typedef struct pa_rolling_sum
{
	double* buffer;
	int32_t window;
	int32_t index;
	int32_t count;
	double sum;
} pa_rolling_sum;

void pa_rolling_sum_init(pa_rolling_sum* r, double* buffer, int32_t window);
double pa_rolling_sum_push(pa_rolling_sum* r, double x);

typedef struct pa_step_value
{
	int64_t step;
	double value;
} pa_step_value;

/* A ring of window + 1 entries, in the caller's storage. */
typedef struct pa_deque
{
	pa_step_value* p;
	int32_t cap;
	int32_t head;
	int32_t len;
} pa_deque;

/* Monotonic deques, so the extremes cost O(1) amortised rather than O(window). */
typedef struct pa_rolling_extremes
{
	int32_t window;
	int64_t step;
	pa_deque min;
	pa_deque max;
} pa_rolling_extremes;

/* storage holds 2 * (window + 1) entries. */
void pa_rolling_extremes_init(pa_rolling_extremes* r, pa_step_value* storage, int32_t window);
void pa_rolling_extremes_push(pa_rolling_extremes* r, double x);
double pa_rolling_extremes_min(const pa_rolling_extremes* r);
double pa_rolling_extremes_max(const pa_rolling_extremes* r);

/* The last depth + 1 values, in the caller's buffer of depth + 1 doubles. */
typedef struct pa_history
{
	double* buffer;
	int32_t size;
	int32_t index;
	int32_t count;
} pa_history;

void pa_history_init(pa_history* h, double* buffer, int32_t depth);
void pa_history_push(pa_history* h, double x);
/* ago = 0 is the value just pushed. */
double pa_history_ago(const pa_history* h, int32_t n);

/* Tracks the session. The previous session's levels only become readable once that session has closed, so a rollover is
   the only thing that can publish them. */
typedef struct pa_daily_levels
{
	int64_t day;
	bool started;
	bool has_previous;
	double high;
	double low;
	double close;
	double previous_high;
	double previous_low;
	double previous_close;
} pa_daily_levels;

void pa_daily_levels_init(pa_daily_levels* d);
void pa_daily_levels_push(pa_daily_levels* d, const pa_bar* b, int64_t day);

/* Trailing mean and variance over everything seen so far. Whole-file statistics would leak the future; this cannot,
   because it only ever sees the past. */
typedef struct pa_stats
{
	int64_t count;
	double mean;
	double m2;
} pa_stats;

static inline void pa_stats_push(pa_stats* s, double x)
{
	s->count += 1;
	const double delta = x - s->mean;
	s->mean += delta / (double)s->count;
	s->m2 += delta * (x - s->mean);
}

static inline double pa_stats_sd(const pa_stats* s)
{
	return s->count > 1 ? sqrt(s->m2 / (double)(s->count - 1)) : 0.0;
}

/* ---- The feature matrix ------------------------------------------------------------------------------------------ */

#define PA_FEATURES_MAX 20

typedef struct pa_features
{
	int32_t columns;
	int32_t warmup; /* rows before this index are not usable */
	const char* profile;
	const char* const* names;
	double* data; /* row-major, columns wide */
	size_t rows;
	const dd_allocator* alloc;
} pa_features;

static inline const double* pa_features_row(const pa_features* m, size_t i)
{
	return m->data + i * (size_t)m->columns;
}

/* The column named name, or -1 with "feature profile P lacks name" in err. */
int32_t pa_features_column(const pa_features* m, const char* name, dd_error* err);
/* The names joined by commas. */
void pa_features_schema(const pa_features* m, pa_text* out);
void pa_features_free(pa_features* m);

/* The base observation's names, before the environment appends the agent's own position. */
const char* const* pa_feature_names(bool price_only);
int32_t pa_feature_count(bool price_only);

typedef struct pa_feature_builder pa_feature_builder;

/* A builder from alloc, freed by pa_feature_builder_destroy. */
pa_feature_builder* pa_feature_builder_create(int64_t interval_ms, bool price_only, const dd_allocator* alloc);
void pa_feature_builder_destroy(pa_feature_builder* b);
/* Writes the base row for b into out, pa_feature_count(price_only) wide. A price-only profile refuses a nonfinite
   feature. */
dd_status pa_feature_builder_push(pa_feature_builder* b, const pa_bar* bar, int64_t session, double* out,
                                  dd_error* err);
int32_t pa_feature_builder_warmup(const pa_feature_builder* b);

dd_status pa_build_features(const pa_series* s, pa_features* out, dd_error* err);

#endif
