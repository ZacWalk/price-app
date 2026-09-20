/* env.h - the trading environment. The decision at bar t is made from information up to bar t's close and earns the
 * return from t to t+1. That ordering is the whole causality guarantee. */

#ifndef PA_ENV_H
#define PA_ENV_H

#include "bars.h"
#include "common.h"
#include "features.h"

#define PA_ACTION_COUNT 3

/* 0 short, 1 flat, 2 long. */
static inline int32_t pa_action_to_position(int32_t action)
{
	return action - 1;
}

static inline int32_t pa_position_to_action(int32_t position)
{
	return position + 1;
}

const char* pa_action_name(int32_t action);

typedef struct pa_env_config
{
	double cost_bps;      /* round trip, so one-way is half of this */
	double slippage_bps;  /* one-way, on top of cost */
	double cost_activity; /* >0 scales cost by how thin the bar is, 1 is inverse-proportional */
	double hold_penalty;
	int32_t episode_bars;
	bool next_open;
} pa_env_config;

/* 5 bps, no slippage, no activity scaling, no hold penalty, 3600-bar episodes. */
pa_env_config pa_env_config_default(void);

typedef struct pa_env
{
	const pa_series* series;
	const pa_features* features;
	pa_env_config config;

	double* returns; /* log(close[t+1] / close[t]), count - 1 of them */
	size_t return_count;
	double* atr;        /* trailing, for scaling unrealised pnl */
	double* cost_scale; /* per bar, 1.0 unless cost_activity is set */
	/* Control: substitutes a different return stream, leaving costs intact. */
	const double* override_returns;

	double* state;
	int32_t state_size;
	int32_t t;
	int32_t end;
	int32_t position;
	int32_t bars_held;
	double entry_price;
	double cost_per_unit;
	double last_cost;
	/* Position units charged this step, scaled like the cost, liquidation included. */
	double last_units;
	double last_gross;
	const dd_allocator* alloc;
} pa_env;

dd_status pa_env_init(pa_env* e, const pa_series* series, const pa_features* features, const pa_env_config* config,
                      dd_error* err);
void pa_env_free(pa_env* e);

void pa_env_reset(pa_env* e, int32_t start, int32_t end);
double pa_env_step(pa_env* e, int32_t action, bool* done);

static inline double pa_env_step_return(const pa_env* e, int32_t t)
{
	return e->override_returns != NULL ? e->override_returns[t] : e->returns[t];
}

static inline int32_t pa_env_first_bar(const pa_env* e)
{
	return e->features->warmup;
}

static inline int32_t pa_env_last_bar(const pa_env* e)
{
	return (int32_t)e->series->count - 2;
}

/* source shuffled into out, both count long, with the seed's Fisher-Yates. For a generic series the returns are
   shuffled only among those whose bars are the same duration apart, so a weekend gap stays a weekend gap; source
   must then hold one fewer return than the series has bars. */
dd_status pa_shuffled_returns(const double* source, size_t count, const pa_series* series, uint64_t seed, double* out,
                              dd_error* err);

#endif
