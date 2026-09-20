/* metrics.c - the trade log and its statistics. */

#include "metrics.h"

#include <inttypes.h>
#include <stdio.h>

void pa_trade_log_init(pa_trade_log* log, const dd_allocator* alloc)
{
	memset(log, 0, sizeof *log);
	log->alloc = alloc;
}

#define PA_LOG_FIELDS(X)                                                                                               \
	X(time, int64_t)                                                                                                   \
	X(price, double)                                                                                                   \
	X(position, int32_t)                                                                                               \
	X(previous_position, int32_t)                                                                                      \
	X(terminal, bool)                                                                                                  \
	X(gross, double)                                                                                                   \
	X(cost, double)                                                                                                    \
	X(equity, double)                                                                                                  \
	X(elapsed_ms, int64_t)                                                                                             \
	X(market_return, double)                                                                                           \
	X(units, double)

void pa_trade_log_free(pa_trade_log* log)
{
#define PA_FREE_FIELD(name, type)                                                                                      \
	if (log->name != NULL)                                                                                             \
	{                                                                                                                  \
		dd_free(log->alloc, log->name, log->cap * sizeof(type));                                                       \
	}
	PA_LOG_FIELDS(PA_FREE_FIELD)
#undef PA_FREE_FIELD
	pa_trade_log_init(log, log->alloc);
}

void pa_trade_log_clear(pa_trade_log* log)
{
	log->count = 0;
	log->failed = false;
}

static bool pa_trade_log_grow(pa_trade_log* log)
{
	const size_t cap = log->cap != 0 ? log->cap * 2 : 1024;
	pa_trade_log grown = *log;
	grown.cap = cap;
	bool ok = true;
#define PA_ALLOC_FIELD(name, type)                                                                                     \
	grown.name = (type*)dd_alloc(log->alloc, cap * sizeof(type));                                                      \
	ok = ok && grown.name != NULL;
	PA_LOG_FIELDS(PA_ALLOC_FIELD)
#undef PA_ALLOC_FIELD
	if (!ok)
	{
#define PA_DROP_FIELD(name, type)                                                                                      \
	if (grown.name != NULL)                                                                                            \
	{                                                                                                                  \
		dd_free(log->alloc, grown.name, cap * sizeof(type));                                                           \
	}
		PA_LOG_FIELDS(PA_DROP_FIELD)
#undef PA_DROP_FIELD
		return false;
	}
#define PA_MOVE_FIELD(name, type)                                                                                      \
	if (log->count != 0)                                                                                               \
	{                                                                                                                  \
		memcpy(grown.name, log->name, log->count * sizeof(type));                                                      \
	}
	PA_LOG_FIELDS(PA_MOVE_FIELD)
#undef PA_MOVE_FIELD
	pa_trade_log old = *log;
	pa_trade_log_free(&old);
	*log = grown;
	return true;
}

void pa_trade_log_add(pa_trade_log* log, int64_t t, double p, int32_t pos, double g, double c, int64_t elapsed,
                      double underlying_return, double cost_units, int32_t previous_position, bool terminal)
{
	if (log->count == log->cap && !pa_trade_log_grow(log))
	{
		log->failed = true;
		return;
	}
	const double previous = log->count == 0 ? 0.0 : log->equity[log->count - 1];
	const size_t i = log->count;
	log->time[i] = t;
	log->price[i] = p;
	log->position[i] = pos;
	log->previous_position[i] = previous_position;
	log->terminal[i] = terminal;
	log->gross[i] = g;
	log->cost[i] = c;
	log->equity[i] = previous + g - c;
	log->elapsed_ms[i] = elapsed;
	log->market_return[i] = underlying_return;
	log->units[i] = cost_units;
	log->count += 1;
}

typedef struct pa_trade_runs
{
	int32_t previous_position;
	double trade_pnl;
	double wins;
	double losses;
	int32_t win_count;
	int32_t loss_count;
} pa_trade_runs;

/* Trades are runs of a constant non-zero position; pnl is measured per run. */
static void pa_close_trade(pa_trade_runs* r, pa_metrics* m)
{
	if (r->previous_position == 0)
	{
		return;
	}
	m->trades += 1;
	if (r->trade_pnl >= 0.0)
	{
		r->wins += r->trade_pnl;
		r->win_count += 1;
	}
	else
	{
		r->losses += -r->trade_pnl;
		r->loss_count += 1;
	}
	r->trade_pnl = 0.0;
	r->previous_position = 0;
}

pa_metrics pa_compute_metrics(const pa_trade_log* log, int64_t interval_ms)
{
	pa_metrics m;
	memset(&m, 0, sizeof m);
	m.bars = (int64_t)log->count;
	if (m.bars == 0)
	{
		return m;
	}
	double sum = 0.0;
	double sum_sq = 0.0;
	double downside_sq = 0.0;
	int64_t downside_count = 0;
	int64_t long_bars = 0;
	int64_t short_bars = 0;
	double turnover_total = 0.0;
	pa_trade_runs r;
	memset(&r, 0, sizeof r);

	for (size_t i = 0; i < log->count; i += 1)
	{
		const double net = log->gross[i] - log->cost[i];
		sum += net;
		sum_sq += net * net;
		if (net < 0.0)
		{
			downside_sq += net * net;
			downside_count += 1;
		}
		m.gross_return += log->gross[i];
		m.cost_paid += log->cost[i];
		m.cost_units += log->units[i];
		m.market_return += log->market_return[i];

		const int32_t position = log->position[i];
		if (position > 0)
		{
			long_bars += 1;
		}
		else if (position < 0)
		{
			short_bars += 1;
		}
		const int32_t previous = log->previous_position[i];
		const double change = fabs((double)(position - previous));
		const double liquidation = log->terminal[i] ? fabs((double)position) : 0.0;
		const double units = change + liquidation;
		const double unit_cost = units > 0.0 ? log->cost[i] / units : 0.0;
		turnover_total += units;
		if (previous != r.previous_position)
		{
			pa_close_trade(&r, &m);
		}
		double closing_cost = 0.0;
		if (position != previous && previous != 0)
		{
			closing_cost = unit_cost * fabs((double)previous);
			r.previous_position = previous;
			r.trade_pnl -= closing_cost;
			pa_close_trade(&r, &m);
		}
		r.previous_position = position;
		if (position != 0)
		{
			r.trade_pnl += log->gross[i] - (log->cost[i] - closing_cost);
		}
		if (log->terminal[i])
		{
			pa_close_trade(&r, &m);
		}
	}
	pa_close_trade(&r, &m);

	const double bars = (double)m.bars;
	m.net_return = log->equity[log->count - 1];
	m.cost_fraction = m.gross_return > 0.0 ? m.cost_paid / m.gross_return : 0.0;
	m.turnover = turnover_total / bars;
	m.time_long = (double)long_bars / bars;
	m.time_short = (double)short_bars / bars;
	m.time_flat = 1.0 - m.time_long - m.time_short;

	const double mean = sum / bars;
	const double variance = m.bars > 1 ? (sum_sq - bars * mean * mean) / (double)(m.bars - 1) : 0.0;
	const double sd = variance > 0.0 ? sqrt(variance) : 0.0;

	double elapsed = 0.0;
	for (size_t i = 0; i < log->count; i += 1)
	{
		elapsed += (double)log->elapsed_ms[i];
	}
	const double year_ms = 365.25 * 24.0 * 60.0 * 60.0 * 1000.0;
	const double bars_per_year = elapsed > 0.0 ? year_ms * (double)log->count / elapsed
	                                           : (interval_ms > 0 ? year_ms / (double)interval_ms : 0.0);

	m.annual_return = mean * bars_per_year;
	m.sharpe = sd > 1e-15 ? mean / sd * sqrt(bars_per_year) : 0.0;

	const double downside_sd = downside_count > 0 ? sqrt(downside_sq / bars) : 0.0;
	m.sortino = downside_sd > 1e-15 ? mean / downside_sd * sqrt(bars_per_year) : 0.0;

	double peak = 0.0;
	for (size_t i = 0; i < log->count; i += 1)
	{
		const double e = log->equity[i];
		if (e > peak)
		{
			peak = e;
		}
		const double drawdown = peak - e;
		if (drawdown > m.max_drawdown)
		{
			m.max_drawdown = drawdown;
		}
	}

	const int32_t closed = r.win_count + r.loss_count;
	m.hit_rate = closed > 0 ? (double)r.win_count / (double)closed : 0.0;
	m.average_win = r.win_count > 0 ? r.wins / (double)r.win_count : 0.0;
	m.average_loss = r.loss_count > 0 ? r.losses / (double)r.loss_count : 0.0;
	return m;
}

double pa_breakeven_cost_bps(const pa_metrics* m, double slippage_bps)
{
	if (!(m->gross_return > 0.0) || !(m->cost_units > 0.0))
	{
		return NAN;
	}
	/* Costs are linear in the units charged, so gross / units is the one-way cost that consumes the whole gross;
	   slippage takes its share first. */
	const double round_trip = 2.0 * 10000.0 * m->gross_return / m->cost_units - 2.0 * slippage_bps;
	return round_trip > 0.0 ? round_trip : (double)NAN;
}

const char* pa_metrics_header(void)
{
	return "bars,trades,net_return,gross_return,cost_paid,cost_fraction,"
		   "annual_return,sharpe,sortino,max_drawdown,turnover,hit_rate,"
		   "average_win,average_loss,time_long,time_short,time_flat";
}

void pa_metrics_row(const pa_metrics* m, pa_text* out)
{
	char buf[1024];
	snprintf(buf, sizeof buf,
	         "%" PRId64 ",%" PRId32 ",%.8f,%.8f,%.8f,%.4f,%.6f,%.4f,%.4f,%.8f,%.6f,%.4f,%.8f,%.8f,%.4f,%.4f,%.4f",
	         m->bars, m->trades, m->net_return, m->gross_return, m->cost_paid, m->cost_fraction, m->annual_return,
	         m->sharpe, m->sortino, m->max_drawdown, m->turnover, m->hit_rate, m->average_win, m->average_loss,
	         m->time_long, m->time_short, m->time_flat);
	pa_text_cstr(out, buf);
}
