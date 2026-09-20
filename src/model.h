#ifndef PA_MODEL_H
#define PA_MODEL_H

#include "experiment.h"

typedef struct pa_model
{
	pa_agent* policy;
	int64_t interval_ms;
	int64_t trained_through;
	double cost_bps;
	double slippage_bps;
	bool next_open;
	char calendar[PA_MARKET_TEXT];
	char symbol[PA_MARKET_TEXT];
	char training_hash[17];
} pa_model;

/* Fits only the prefix [0, train_count) and writes one new .alpha model, not a run. */
dd_status pa_model_train(const pa_series* series, int32_t train_count, const pa_experiment_config* config,
                         bool next_open, const char* path, dd_error* err);
dd_status pa_model_load(pa_model* model, const char* path, const dd_allocator* alloc, dd_error* err);
void pa_model_free(pa_model* model);
dd_status pa_model_load_data(const pa_model* model, const char* path, pa_series* series, dd_error* err);

/* Prior bars warm up features; decisions follow the cutoff unless all_dates. first is the execution bar index.
   baseline, if given, runs a named rule instead of the saved policy under the same execution contract. */
dd_status pa_model_replay(pa_model* model, const pa_series* series, bool all_dates, double cost_bps,
                          const char* baseline, pa_trade_log* log, int32_t* first, dd_error* err);

#endif
