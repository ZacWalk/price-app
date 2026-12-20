/* metrics.h - the per-bar trade log and the statistics computed from it. */

#ifndef PA_METRICS_H
#define PA_METRICS_H

#include "common.h"

/* Per-bar record of what the agent did and what it earned. */
typedef struct pa_trade_log
{
	int64_t* time;
	double* price;
	int32_t* position;
	int32_t* previous_position; /* actual position before the decision, including fold resets */
	bool* terminal;             /* this transition also liquidated its target position */
	double* gross;              /* log return earned this bar, before costs */
	double* cost;
	double* equity; /* cumulative net log return */
	int64_t* elapsed_ms;
	double* market_return;
	double* units; /* position change charged, in cost-scaled units */
	size_t count;
	size_t cap;
	bool failed; /* memory ran out; the record that did not fit is lost */
	const dd_allocator* alloc;
} pa_trade_log;

void pa_trade_log_init(pa_trade_log* log, const dd_allocator* alloc);
void pa_trade_log_free(pa_trade_log* log);
void pa_trade_log_clear(pa_trade_log* log);
void pa_trade_log_add(pa_trade_log* log, int64_t t, double p, int32_t pos, double g, double c, int64_t elapsed,
                      double underlying_return, double cost_units, int32_t previous_position, bool terminal);

typedef struct pa_metrics
{
	int64_t bars;
	int32_t trades;
	double net_return; /* cumulative net log return */
	double gross_return;
	double cost_paid;
	double cost_fraction; /* costs as a share of gross, when gross > 0 */
	double annual_return;
	double sharpe;
	double sortino;
	double max_drawdown;
	double turnover; /* mean |position change| per bar */
	double hit_rate;
	double average_win;
	double average_loss;
	double time_long;
	double time_short;
	double time_flat;
	double cost_units;    /* console only; metrics.csv keeps its columns */
	double market_return; /* summed underlying log return over the scored bars */
} pa_metrics;

pa_metrics pa_compute_metrics(const pa_trade_log* log, int64_t interval_ms);

/* Round-trip cost in bps at which net would be zero, for the same one-way slippage. NaN when no nonnegative cost pays:
   gross not positive, or no trades. */
double pa_breakeven_cost_bps(const pa_metrics* m, double slippage_bps);

const char* pa_metrics_header(void);
void pa_metrics_row(const pa_metrics* m, pa_text* out);

#endif
