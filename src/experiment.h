/* experiment.h - the walk-forward experiment: folds, training, greedy evaluation and the run it writes. */

#ifndef PA_EXPERIMENT_H
#define PA_EXPERIMENT_H

#include "agents.h"
#include "bars.h"
#include "env.h"
#include "features.h"
#include "metrics.h"
#include "run.h"

typedef struct pa_fold
{
	int32_t train_start;
	int32_t train_end;
	int32_t valid_start;
	int32_t valid_end;
	int32_t test_start;
	int32_t test_end;
} pa_fold;

#define PA_COST_CURVE_MAX 16

typedef struct pa_experiment_config
{
	char bars_path[PA_PATH];
	char agent[64];
	char runs_root[PA_PATH];

	int32_t train_bars;
	int32_t valid_bars; /* 0 disables the validation window */
	int32_t test_bars;
	int32_t gap_bars;
	int32_t episode_bars;
	int32_t epochs;
	int32_t seeds;
	uint64_t base_seed;

	double cost_bps;
	double slippage_bps;
	double cost_activity;
	double hold_penalty;
	double cost_curve[PA_COST_CURVE_MAX];
	int32_t cost_curve_count;

	pa_dqn_config dqn;
	pa_tabular_config tabular;
} pa_experiment_config;

/* data/bars/bars.bin with dqn into runs: 40000 train, no validation, 10000 test, 2000 gap, 3600-bar episodes, 2 epochs,
   3 seeds from 1, 5 bps, and the cost curve 1, 2, 5, 10. */
pa_experiment_config pa_experiment_config_default(void);

/* The folds that fit between first_bar and last_bar. With a validation window no fold validates on a bar any fold tests,
   so test windows are apart by the next fold's validation and its gaps; without one they are contiguous. In *folds from alloc (freed with *count entries; NULL when none
   fit). */
dd_status pa_make_folds(const pa_experiment_config* config, int32_t first_bar, int32_t last_bar,
                        const dd_allocator* alloc, pa_fold** folds, size_t* count, dd_error* err);

/* Trains where the agent learns. writer, when given, receives the learning curve. */
dd_status pa_train_on_fold(pa_agent* learner, pa_env* environment, const pa_fold* f, const pa_experiment_config* config,
                           pa_run_writer* writer, int32_t* episode_counter, dd_error* err);

/* Evaluates greedily over [start, end), appending to log. */
dd_status pa_evaluate(pa_agent* learner, pa_env* environment, const pa_series* series, int32_t start, int32_t end,
                      pa_trade_log* log, dd_error* err);

/* Fixed-exposure controls with identical positions and charges. Outputs median net log returns. */
dd_status pa_replay_controls(const pa_trade_log* log, const pa_series* series, size_t first, double* rotated,
                             double* shuffled, dd_error* err);

/* Writes a new run under config->runs_root; directory, when given, receives its path once created. 0 on success, 1 when
   the shuffled control beat the real run, 2 with err on failure. */
int32_t pa_run_experiment(const pa_experiment_config* config, const dd_allocator* alloc, dd_error* err,
                          char* directory);

#endif
