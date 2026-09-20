/* app.c - price-app's viewer, on libdesktop's views UI: a bar series as candles, the positions a walk-forward run took
 * as a band under them and its equity under that, read-only. Three charts bound to one array of records keep one
 * window over the bars; a header names what shows, a readout line describes the selected bar, and a footer the run.
 * Its agent tools describe what is loaded, read bars and show a range of them. */

#include "bars.h"
#include "common.h"
#include "model.h"
#include "run.h"

#include "libdesktop/base/check.h"
#include "libdesktop/platform.h"
#include "libdesktop/sys/heap.h"
#include "libdesktop/sys/tasks.h"
#include "libdesktop/ui.h"

#include <inttypes.h>
#include <stdio.h>

enum
{
	WINDOW_MAIN = 1,
	SLOT_MAIN = 2,
	TIMER_OFFSCREEN = 1,
	OPEN_BARS = 1,
	OPEN_RUN,
	OPEN_MODEL,
	OPEN_DATA,
	SIMULATION_DONE
};

enum
{
	CMD_EXIT = 1,
	CMD_ABOUT
};

enum
{
	COMMAND_COUNT = 2
};

enum
{
	ID_HEADER = 2,
	ID_READOUT,
	ID_PRICE,
	ID_BAND,
	ID_EQUITY,
	ID_FOOTER,
	ID_ABOUT_TEXT,
	ID_ABOUT_OK,
	ID_OPEN_BARS,
	ID_OPEN_RUN,
	ID_SHOW_ALL,
	ID_HELP,
	ID_LOAD_ERROR,
	ID_OPEN_MODEL,
	ID_OPEN_DATA,
	ID_SIMULATE,
	ID_ALL_DATES,
	ID_TITLE
};

enum
{
	TITLE_WIDTH = 212,
	BADGE_WIDTH = 240,
	BRANDING_GAP = 10
};

#define PA_NO_POSITION ((int8_t)-2)
/* The most bars shown at first. */
#define PA_INITIAL_SPAN 20000
/* How the viewer is called; a problem with the command line is shown in its place. */
#define PA_USAGE "the viewer takes --model <file.alpha> --data <file.csv> [--simulate] [--all], or --bars/--run"
#define PA_CONTROLS "Drag to pan. Ctrl+wheel zooms. Wheel scrolls. Escape shows all."
/* The offscreen check looks every PA_TICK_MS, and gives up after PA_TICKS looks: ten seconds. */
#define PA_TICK_MS 50
#define PA_TICKS 200
#define PA_LABEL_TEXT 1200

/* One bar as the charts read it: the candle, the run's side as two series - green long, red short - and its equity. */
typedef struct pa_view_bar
{
	uint64_t key; /* the bar's index + 1 */
	double open;
	double high;
	double low;
	double close;
	double long_side;
	double short_side;
	double change;
	double equity; /* NaN where the run had none: the chart leaves a gap */
} pa_view_bar;

typedef struct pa_main_view
{
	ui_view view;
	ui_box_state root;
	ui_button_state open_bars, open_run, show_all, help;
	ui_button_state open_model, open_data, simulate;
	ui_check_state all_dates;
	ui_box_state branding;
	ui_label_state title, badge;
	ui_label_state header;
	char header_text[PA_LABEL_TEXT];
	ui_label_state readout;
	char readout_text[PA_LABEL_TEXT];
	ui_chart_state price;
	ui_chart_state band;
	ui_chart_state equity;
	ui_label_state footer;
	char footer_text[PA_LABEL_TEXT];
	ui_label_state load_error;
	char error_text[PA_LABEL_TEXT];
} pa_main_view;

typedef struct pa_about_view
{
	ui_view view;
	ui_box_state root;
	ui_label_state text;
	ui_button_state ok;
} pa_about_view;

/* Everything loaded from disk, and the window over it. The viewer holds it and only reads it. */
typedef struct pa_viewer
{
	const dd_allocator* alloc;
	pa_series series;
	double* equity;   /* per bar, NaN where the run had no position */
	int8_t* position; /* per bar, PA_NO_POSITION where absent */
	pa_view_bar* records;
	size_t record_count;
	char bars_path[PA_PATH];
	char run_id[PA_PATH];
	char run_problem[PA_PATH + 128];
	char status[2048];
	char model_path[PA_PATH];
	char simulation_summary[512];
	pa_model model;
	sys_tasks* tasks;
	sys_queue queue;
	sys_queue* queues[1];
	sys_task task;
	sys_strand strand;
	bool csv;
	bool busy;
	size_t simulation_first;
	size_t simulation_count;
	bool has_run;
	bool load_failed;
	bool agent;
	bool offscreen;
	bool window_open;
	bool reported;
	int32_t ticks;
	int exit_code;
	pa_main_view main;
	pa_about_view about;
	uint8_t command_states[COMMAND_COUNT];
} pa_viewer;

static pa_viewer app;

static dd_string str(const char* s)
{
	return dd_string_cstr(s);
}

static bool loaded(const pa_viewer* a)
{
	return a->series.count > 0;
}

/* s cut to what fits in out, with its terminator. */
static void keep(char* out, size_t size, dd_string s)
{
	const size_t n = s.len < size - 1 ? s.len : size - 1;
	if (n > 0)
	{
		memcpy(out, s.p, n);
	}
	out[n] = 0;
}

static void keep_text(char* out, size_t size, pa_text* t)
{
	keep(out, size, pa_text_string(t));
	pa_text_clear(t);
}

static void text_time(pa_text* t, int64_t ms)
{
	char buf[PA_TIME_TEXT];
	pa_format_time_ms(ms, buf);
	pa_text_cstr(t, buf);
}

/* "%.8g", with nan written "nan" whatever its sign, and infinity "inf" or "-inf". */
static void text_g8(pa_text* t, double v)
{
	char buf[48];
	if (isnan(v))
	{
		pa_text_cstr(t, "nan");
		return;
	}
	if (isinf(v))
	{
		pa_text_cstr(t, v > 0.0 ? "inf" : "-inf");
		return;
	}
	(void)snprintf(buf, sizeof buf, "%.8g", v);
	pa_text_cstr(t, buf);
}

static const char* position_name(int8_t p)
{
	return p == PA_NO_POSITION ? "-" : (p > 0 ? "long" : (p < 0 ? "short" : "flat"));
}

static void text_price(pa_text* t, const pa_viewer* a, double v)
{
	char buf[64];
	if (a->series.generic)
	{
		(void)snprintf(buf, sizeof buf, "%.8g", v);
	}
	else
	{
		(void)snprintf(buf, sizeof buf, "%.2f", v);
	}
	pa_text_cstr(t, buf);
}

/* ---- Loading ----------------------------------------------------------------------------------------------------- */

static void clear_run(pa_viewer* a)
{
	dd_free(a->alloc, a->equity, a->series.count * sizeof *a->equity);
	dd_free(a->alloc, a->position, a->series.count * sizeof *a->position);
	a->equity = NULL;
	a->position = NULL;
	a->has_run = false;
	a->simulation_count = 0;
	a->run_id[0] = 0;
	a->run_problem[0] = 0;
}

static void fill_records(pa_viewer* a)
{
	for (size_t i = 0; i < a->record_count; ++i)
	{
		const pa_bar* b = &a->series.bars[i];
		const int8_t side = a->has_run ? a->position[i] : PA_NO_POSITION;
		double change = 0.0;
		if (a->simulation_count != 0 && i >= a->simulation_first && i - a->simulation_first <= a->simulation_count)
		{
			const int8_t previous = i == a->simulation_first ? 0 : a->position[i - 1];
			const int8_t next = side == PA_NO_POSITION ? 0 : side;
			change = next != previous ? 1.65 : 0.0;
		}
		a->records[i] = (pa_view_bar){.key = (uint64_t)i + 1,
		                              .open = b->open,
		                              .high = b->high,
		                              .low = b->low,
		                              .close = b->close,
		                              .long_side = side > 0 ? 1.0 : 0.0,
		                              .short_side = side == -1 ? -1.0 : 0.0,
		                              .change = change,
		                              .equity = a->has_run ? a->equity[i] : (double)NAN};
	}
}

static void bars_status(pa_viewer* a)
{
	(void)snprintf(a->status, sizeof a->status, "%s  %zu bars", a->series.symbol, a->series.count);
	a->load_failed = false;
}

static void load_error(pa_viewer* a, const char* message)
{
	keep(a->status, sizeof a->status, str(message));
	a->load_failed = true;
}

static bool load_bars(pa_viewer* a, const char* path, bool csv)
{
	if (csv && a->model.policy == NULL)
	{
		load_error(a, "Load a model before choosing CSV data; it defines the bar interval and session convention.");
		return false;
	}
	pa_series series;
	pa_series_init(&series, a->alloc);
	dd_error err = {0};
	dd_status status = csv ? pa_model_load_data(&a->model, path, &series, &err) : pa_read_bars(path, &series, &err);
	const size_t n = series.count;
	pa_view_bar* records = NULL;
	if (status == DD_OK && n != 0)
	{
		records = dd_alloc(a->alloc, n * sizeof *records);
		if (records == NULL)
		{
			status = pa_fail(&err, DD_NO_MEMORY, "Out of memory preparing the charts.");
		}
	}
	if (status != DD_OK)
	{
		pa_series_free(&series);
		load_error(a, err.text);
		return false;
	}

	if (a->window_open)
	{
		ui_unbind(&a->main.view, ID_PRICE);
		ui_unbind(&a->main.view, ID_BAND);
		ui_unbind(&a->main.view, ID_EQUITY);
	}
	dd_free(a->alloc, a->records, a->record_count * sizeof *a->records);
	clear_run(a);
	pa_series_move(&a->series, &series);
	a->csv = csv;
	a->records = records;
	a->record_count = n;
	keep(a->bars_path, sizeof a->bars_path, str(path));
	fill_records(a);
	bars_status(a);
	return true;
}

static bool load_model(pa_viewer* a, const char* path)
{
	dd_error err = {0};
	pa_model candidate = {0};
	const dd_status st = pa_model_load(&candidate, path, a->alloc, &err);
	if (st != DD_OK)
	{
		load_error(a, err.text);
		return false;
	}
	pa_model_free(&a->model);
	a->model = candidate;
	keep(a->model_path, sizeof a->model_path, str(path));
	if (a->simulation_count != 0)
	{
		clear_run(a);
		fill_records(a);
	}
	bars_status(a);
	return true;
}

typedef struct pa_replay_row
{
	double equity;
	int8_t position;
} pa_replay_row;

typedef struct pa_replay_result
{
	dd_block block;
	dd_error error;
	pa_metrics metrics;
	size_t first;
	size_t count;
	bool all_dates;
	pa_replay_row rows[];
} pa_replay_result;

#define PA_REPLAY_MAGIC 0x5041524Cu

static pa_replay_result* simulate(pa_viewer* a, bool all_dates)
{
	pa_trade_log log;
	pa_trade_log_init(&log, a->alloc);
	dd_error err = {0};
	int32_t first = 0;
	err.status = pa_model_replay(&a->model, &a->series, all_dates, a->model.cost_bps, NULL, &log, &first, &err);
	if (log.count > (UINT32_MAX - sizeof(pa_replay_result)) / sizeof(pa_replay_row))
	{
		(void)pa_fail(&err, DD_LIMIT, "Simulation is too large to display.");
	}
	const size_t n = err.status == DD_OK ? log.count : 0;
	const size_t size = sizeof(pa_replay_result) + n * sizeof(pa_replay_row);
	pa_replay_result* result = dd_alloc(a->alloc, size);
	if (result != NULL)
	{
		*result = (pa_replay_result){.block = {.magic = PA_REPLAY_MAGIC, .version = 1, .size = (uint32_t)size},
		                             .error = err,
		                             .first = (size_t)first,
		                             .count = n,
		                             .all_dates = all_dates};
		if (err.status == DD_OK)
		{
			result->metrics = pa_compute_metrics(&log, a->series.interval_ms);
			for (size_t i = 0; i < n; ++i)
			{
				result->rows[i] = (pa_replay_row){.equity = log.equity[i], .position = (int8_t)log.position[i]};
			}
		}
	}
	pa_trade_log_free(&log);
	return result;
}

static bool apply_simulation(pa_viewer* a, const pa_replay_result* result)
{
	if (result == NULL || result->error.status != DD_OK)
	{
		load_error(a, result == NULL ? "Could not allocate simulation results." : result->error.text);
		return false;
	}
	const size_t n = a->series.count;
	double* equity = dd_alloc(a->alloc, n * sizeof *equity);
	int8_t* position = dd_alloc(a->alloc, n * sizeof *position);
	if (equity == NULL || position == NULL)
	{
		dd_free(a->alloc, equity, n * sizeof *equity);
		dd_free(a->alloc, position, n * sizeof *position);
		load_error(a, "Out of memory preparing simulation charts.");
		return false;
	}
	for (size_t i = 0; i < n; ++i)
	{
		/* A row's position and equity both belong to the bar it executed on, under either fill convention. */
		const bool scored = i >= result->first && i - result->first < result->count;
		equity[i] = scored ? result->rows[i - result->first].equity : (double)NAN;
		position[i] = scored ? result->rows[i - result->first].position : PA_NO_POSITION;
	}
	clear_run(a);
	a->equity = equity;
	a->position = position;
	a->has_run = true;
	a->simulation_first = result->first;
	a->simulation_count = result->count;
	keep(a->run_id, sizeof a->run_id, str(a->model_path));
	const pa_metrics* m = &result->metrics;
	char first[PA_TIME_TEXT], last[PA_TIME_TEXT];
	pa_format_time_ms(a->series.bars[result->first].time, first);
	pa_format_time_ms(a->series.bars[result->first + result->count].time, last);
	(void)snprintf(a->simulation_summary, sizeof a->simulation_summary,
	               "%s | %s fills | %s to %s | %zu decisions, %d trades | Net %+.2f%% | %.4g + 2x%.4g bps",
	               result->all_dates ? "All dates (may overlap training)" : "After training cutoff",
	               a->model.next_open ? "Next-open" : "Same-close (optimistic)", first, last, result->count, m->trades,
	               100.0 * expm1(m->net_return), a->model.cost_bps, a->model.slippage_bps);
	fill_records(a);
	keep(a->status, sizeof a->status, str(a->simulation_summary));
	a->load_failed = false;
	return true;
}

static bool load_run(pa_viewer* a, const char* directory)
{
	if (!loaded(a))
	{
		load_error(a, "Open the run's matching bars file first.");
		return false;
	}
	dd_error err = {0};
	const size_t n = a->series.count;
	double* equity = dd_alloc(a->alloc, n * sizeof *equity);
	int8_t* position = dd_alloc(a->alloc, n * sizeof *position);
	dd_status st = DD_OK;
	if (equity == NULL || position == NULL)
	{
		st = pa_fail(&err, DD_NO_MEMORY, "out of memory reading the run");
	}
	else
	{
		st = pa_read_run_equity(directory, &a->series, equity, position, &err);
	}
	if (st != DD_OK)
	{
		dd_free(a->alloc, equity, n * sizeof *equity);
		dd_free(a->alloc, position, n * sizeof *position);
		load_error(a, err.text);
		keep(a->run_problem, sizeof a->run_problem, str(err.text));
		return false;
	}
	clear_run(a);
	a->equity = equity;
	a->position = position;
	a->has_run = true;
	keep(a->run_id, sizeof a->run_id, str(directory));
	fill_records(a);
	bars_status(a);
	return true;
}

/* The name of one of libdesktop's agent switches (-mcp, -mcp-ui:, -mcp-allow:, -tool:), which the viewer leaves to the
   agent host, with *tool set for -tool:; false for any other token. */
static bool agent_switch(dd_string token, bool* tool)
{
	char name[16];
	size_t skip = 0;
	size_t n = 0;
	if (token.len >= 2 && token.p[0] == '-' && token.p[1] == '-')
	{
		skip = 2;
	}
	else if (token.len >= 1 && (token.p[0] == '-' || token.p[0] == '/'))
	{
		skip = 1;
	}
	else
	{
		return false;
	}
	for (size_t i = skip; i < token.len && n < sizeof name - 1; ++i)
	{
		const char c = (char)token.p[i];
		name[n] = c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
		n += 1;
	}
	name[n] = 0;
	if (token.len - skip == 3 && strcmp(name, "mcp") == 0)
	{
		return true;
	}
	if (strncmp(name, "mcp-ui:", 7) == 0 || strncmp(name, "mcp-allow:", 10) == 0)
	{
		return true;
	}
	if (strncmp(name, "tool:", 5) == 0)
	{
		*tool = true;
		return true;
	}
	return false;
}

static bool contains_equals(dd_string s)
{
	for (size_t i = 0; i < s.len; ++i)
	{
		if (s.p[i] == '=')
		{
			return true;
		}
	}
	return false;
}

/* The viewer's own arguments - the process's, less its name, the agent switches and a -tool: call's name=value pairs.
   An unknown option is refused: a typo must not turn its value into the bar file. */
static void load(pa_viewer* a, dd_view_string args)
{
	char bars_path[PA_PATH] = "data/bars/bars.bin";
	char run_path[PA_PATH] = {0};
	char model_path[PA_PATH] = {0};
	char data_path[PA_PATH] = {0};
	char problem[PA_PATH + 64];
	dd_string kept[256];
	size_t count = 0;
	bool tool = false;
	bool legacy = false;
	bool replay = false;
	bool all_dates = false;
	pa_text t;
	problem[0] = 0;
	for (size_t i = 1; i < args.len && count < sizeof kept / sizeof kept[0]; ++i)
	{
		const dd_string token = args.p[i];
		if (agent_switch(token, &tool))
		{
			continue;
		}
		if (tool && !(token.len > 0 && token.p[0] == '-') && contains_equals(token))
		{
			continue;
		}
		kept[count] = token;
		count += 1;
	}

	pa_text_init(&t, a->alloc);
	for (size_t i = 0; i < count; ++i)
	{
		const dd_string token = kept[i];
		const bool valued = pa_eq(token, "--bars") || pa_eq(token, "--run") || pa_eq(token, "--model") ||
		                    pa_eq(token, "--data");
		if (valued && (i + 1 >= count || pa_starts(kept[i + 1], "--")))
		{
			pa_text_put(&t, token);
			pa_text_cstr(&t, " needs a value");
			keep_text(problem, sizeof problem, &t);
		}
		else if (pa_eq(token, "--bars"))
		{
			legacy = true;
			i += 1;
			if (!pa_copy(bars_path, sizeof bars_path, kept[i]))
			{
				keep(problem, sizeof problem, str("bars path is too long"));
			}
		}
		else if (pa_eq(token, "--run"))
		{
			legacy = true;
			i += 1;
			if (!pa_copy(run_path, sizeof run_path, kept[i]))
			{
				keep(problem, sizeof problem, str("run path is too long"));
			}
		}
		else if (pa_eq(token, "--model") || pa_eq(token, "--data"))
		{
			char* const path = pa_eq(token, "--model") ? model_path : data_path;
			if (!pa_copy(path, PA_PATH, kept[++i]))
			{
				keep(problem, sizeof problem, str("model or data path is too long"));
			}
		}
		else if (pa_eq(token, "--simulate"))
		{
			replay = true;
		}
		else if (pa_eq(token, "--all"))
		{
			all_dates = true;
		}
		else if (pa_eq(token, "--offscreen"))
		{
			continue;
		}
		else if (pa_starts(token, "--"))
		{
			pa_text_cstr(&t, "unknown option ");
			pa_text_put(&t, token);
			keep_text(problem, sizeof problem, &t);
		}
		else
		{
			legacy = true;
			if (!pa_copy(bars_path, sizeof bars_path, token))
			{
				keep(problem, sizeof problem, str("bars path is too long"));
			}
		}
	}

	if ((legacy && (model_path[0] || data_path[0] || replay || all_dates)) ||
	    (!model_path[0] && (data_path[0] || replay || all_dates)) || (replay && !data_path[0]))
	{
		keep(problem, sizeof problem, str("Simulation needs a model and CSV data, not SPQB bars or a saved run"));
	}
	if (problem[0] != 0)
	{
		pa_text_cstr(&t, problem);
		pa_text_cstr(&t, "  -  " PA_USAGE);
		keep_text(a->status, sizeof a->status, &t);
		a->load_failed = true;
		pa_text_free(&t);
		return;
	}

	a->main.all_dates.value = all_dates ? UI_CHECK_ON : UI_CHECK_OFF;
	if (model_path[0])
	{
		if (load_model(a, model_path) && data_path[0] && load_bars(a, data_path, true) && replay)
		{
			pa_replay_result* result = simulate(a, all_dates);
			(void)apply_simulation(a, result);
			if (result != NULL)
			{
				dd_block_free(&result->block, a->alloc);
			}
		}
	}
	else if (!legacy && !pa_path_exists(bars_path))
	{
		keep(a->status, sizeof a->status, str("Load a saved model, then load CSV data."));
	}
	else if (!load_bars(a, bars_path, false))
	{
		keep(a->bars_path, sizeof a->bars_path, str(bars_path));
		pa_text_cstr(&t, a->status);
		pa_text_cstr(&t, "  -  Open a bars file or create one with dd train bars.");
		keep_text(a->status, sizeof a->status, &t);
	}
	else if (loaded(a) && run_path[0] != 0)
	{
		(void)load_run(a, run_path);
	}
	pa_text_free(&t);
}

/* ---- The window over the bars ------------------------------------------------------------------------------------ */

/* The bars shown: the first, and how many, from the price chart's window - both its edges 0 for every bar. */
static void shown_range(const pa_viewer* a, size_t* first, size_t* count)
{
	const size_t n = a->series.count;
	const ui_chart_state* s = &a->main.price;
	double lo = 0.0;
	double hi = 0.0;
	size_t from = 0;
	size_t to = 0;
	if (n == 0 || !(s->x_last > s->x_first))
	{
		*first = 0;
		*count = n;
		return;
	}
	lo = floor(s->x_first + 0.5);
	hi = ceil(s->x_last + 0.5);
	lo = pa_clamp(lo, 0.0, (double)n);
	hi = pa_clamp(hi, lo, (double)n);
	from = (size_t)lo;
	to = (size_t)hi;
	if (to <= from)
	{
		from = from >= n ? n - 1 : from;
		to = from + 1;
	}
	*first = from;
	*count = to - from;
}

/* The bar the readout describes: the one selected or under the pointer, where it is shown, or the last shown. */
static size_t readout_bar(const pa_viewer* a, size_t first, size_t count)
{
	const uint64_t hot = a->main.price.hot;
	if (hot > 0 && hot - 1 >= (uint64_t)first && hot - 1 < (uint64_t)(first + count))
	{
		return (size_t)(hot - 1);
	}
	return first + count - 1;
}

/* The readout bar's time and price, the market's conventions for generic data, and the run's position and equity. */
static void text_readout(pa_text* t, const pa_viewer* a)
{
	size_t first = 0;
	size_t count = 0;
	size_t at = 0;
	shown_range(a, &first, &count);
	if (!loaded(a) || count == 0)
	{
		return;
	}
	at = readout_bar(a, first, count);
	text_time(t, a->series.bars[at].time);
	pa_text_cstr(t, "   price ");
	text_price(t, a, a->series.bars[at].close);
	if (a->series.generic && !a->csv)
	{
		pa_text_cstr(t, " ");
		pa_text_cstr(t, a->series.market.currency);
		pa_text_cstr(t, "   ");
		pa_text_cstr(t, a->series.market.calendar);
		pa_text_cstr(t, "   ");
		pa_text_cstr(t, a->series.market.price_basis);
	}
	if (a->has_run)
	{
		pa_text_cstr(t, "   position ");
		pa_text_cstr(t, position_name(a->position[at]));
		if (a->records[at].change > 0.0)
		{
			pa_text_cstr(t, a->position[at] == PA_NO_POSITION ? "   forced exit" : "   position change");
		}
		if (!isnan(a->equity[at]))
		{
			pa_text_cstr(t, "   net log return ");
			pa_text_fixed(t, a->equity[at] * 100.0, 3);
			pa_text_cstr(t, "%");
		}
	}
}

/* The header, the readout and the footer, as the window now shows. */
static void show_labels(pa_viewer* a)
{
	pa_main_view* v = &a->main;
	pa_text t;
	size_t first = 0;
	size_t count = 0;
	if (!a->window_open)
	{
		return;
	}
	pa_text_init(&t, a->alloc);
	if (loaded(a))
	{
		shown_range(a, &first, &count);
		pa_text_cstr(&t, a->series.symbol);
		pa_text_cstr(&t, "   bars ");
		pa_text_u64(&t, (uint64_t)first);
		pa_text_cstr(&t, "..");
		pa_text_u64(&t, (uint64_t)(first + count));
		pa_text_cstr(&t, " of ");
		pa_text_u64(&t, (uint64_t)a->series.count);
		pa_text_cstr(&t, "   ");
		pa_text_cstr(&t, a->bars_path);
		(void)ui_set_text(&v->view, ID_HEADER, pa_text_string(&t));
		pa_text_clear(&t);
		text_readout(&t, a);
		(void)ui_set_text(&v->view, ID_READOUT, pa_text_string(&t));
		pa_text_clear(&t);
	}
	else
	{
		(void)ui_set_text(&v->view, ID_HEADER, str("Load a saved model, then load CSV data to simulate it."));
		(void)ui_set_text(&v->view, ID_READOUT,
		                  str(a->load_failed || !a->bars_path[0] ? "" : "There are no bars in this dataset."));
	}
	if (a->busy)
	{
		pa_text_cstr(&t, "Running simulation...");
	}
	else if (a->simulation_count != 0)
	{
		pa_text_cstr(&t, "Green long | Red short | Blank flat / unscored | Gold change   ");
		pa_text_cstr(&t, a->simulation_summary);
	}
	else if (a->has_run)
	{
		pa_text_cstr(&t, "Model run: ");
		pa_text_cstr(&t, a->run_id);
		pa_text_cstr(&t, "  |  Positions: green long, red short, blank flat or outside the run");
	}
	else if (a->model.policy != NULL)
	{
		pa_text_cstr(&t, "Model: ");
		pa_text_cstr(&t, a->model.symbol);
		pa_text_cstr(&t, " / ");
		pa_text_i64(&t, a->model.interval_ms);
		pa_text_cstr(&t, " ms / ");
		pa_text_cstr(&t, a->model.calendar);
		pa_text_cstr(&t, " | Trained through ");
		text_time(&t, a->model.trained_through);
	}
	else
	{
		pa_text_cstr(&t, "Train saves a .alpha model. View simulates it offline without recording a run.");
	}
	(void)ui_set_text(&v->view, ID_FOOTER, pa_text_string(&t));
	(void)ui_set_text(&v->view, ID_LOAD_ERROR, str(a->load_failed ? a->status : ""));
	ui_show(&v->view, ID_LOAD_ERROR, a->load_failed);
	pa_text_free(&t);
}

static ui_chart_state* chart_of(pa_viewer* a, uint32_t id)
{
	switch (id)
	{
	case ID_PRICE: return &a->main.price;
	case ID_BAND: return &a->main.band;
	case ID_EQUITY: return &a->main.equity;
	default: return NULL;
	}
}

static const uint32_t chart_ids[] = {ID_PRICE, ID_BAND, ID_EQUITY};

/* Every chart shows the x from x_first to x_last: both 0 for every bar. */
static void set_x(pa_viewer* a, double x_first, double x_last, uint32_t except)
{
	for (size_t i = 0; i < sizeof chart_ids / sizeof chart_ids[0]; ++i)
	{
		if (chart_ids[i] == except)
		{
			continue;
		}
		ui_chart_state* s = chart_of(a, chart_ids[i]);
		LD_CHECK(s != NULL);
		s->x_first = x_first;
		s->x_last = x_last;
		ui_update(&a->main.view, chart_ids[i]);
	}
}

/* Shows count bars from first: the bars are slots, bar i from i - 0.5 to i + 0.5. */
static void show_bars(pa_viewer* a, size_t first, size_t count)
{
	if (first == 0 && count >= a->series.count)
	{
		set_x(a, 0.0, 0.0, 0);
	}
	else
	{
		set_x(a, (double)first - 0.5, (double)(first + count) - 0.5, 0);
	}
	show_labels(a);
}

/* The bars shown, held to the series and to the fewest the window's width shows. */
static void clamp_and_show(pa_viewer* a, int64_t start, int64_t span)
{
	pf_window_info info;
	const int64_t all = (int64_t)a->series.count;
	int64_t width = 0;
	int64_t minimum = 64;
	memset(&info, 0, sizeof info);
	if (pf_window_get(WINDOW_MAIN, &info) == DD_OK && info.scale > 0.0)
	{
		width = (int64_t)((double)info.size.width / info.scale);
	}
	if (width / 8 > minimum)
	{
		minimum = width / 8;
	}
	if (minimum > all)
	{
		minimum = all;
	}
	span = span < minimum ? minimum : (span > all ? all : span);
	start = start < 0 ? 0 : (start > all - span ? all - span : start);
	show_bars(a, (size_t)start, (size_t)span);
}

/* ---- The tables -------------------------------------------------------------------------------------------------- */

static const ui_command pa_commands[] = {
	{.id = CMD_EXIT,
     .text = DD_STR("E&xit"),
     .name = DD_STR("file_exit"),
     .flags = UI_COMMAND_NO_REPEAT,
     .tier = UI_AGENT_TIER_REFUSED,
     .role = UI_COMMAND_ROLE_QUIT},
	{.id = CMD_ABOUT,
     .text = DD_STR("&About"),
     .name = DD_STR("help_about"),
     .flags = UI_COMMAND_NO_REPEAT,
     .role = UI_COMMAND_ROLE_ABOUT},
};

_Static_assert(sizeof pa_commands / sizeof pa_commands[0] == COMMAND_COUNT, "a state byte for each command");

static const ui_app_def pa_tables = {
	.name = DD_STR("price-app"),
	.command_count = COMMAND_COUNT,
	.commands = pa_commands,
	.command_states = app.command_states,
};

/* ---- The views --------------------------------------------------------------------------------------------------- */

static const ui_slot pa_slots[] = {
	{.slot = SLOT_MAIN, .dock = UI_FILL},
};

/* The price chart takes the keyboard: Left and Right move the selected bar, Home and End go to the first and the last,
   + and - zoom and Escape shows every bar. The band and the equity follow its window. */
// clang-format off
static const ui_def pa_main_def[] = {
	{.kind = UI_COLUMN, .children = 10, .pad = 12, .gap = 6, .state = offsetof(pa_main_view, root)},
	{.kind = UI_ROW, .children = 2, .gap = BRANDING_GAP, .align = UI_ALIGN_STRETCH,
	 .state = offsetof(pa_main_view, branding)},
	{.kind = UI_LABEL, .id = ID_TITLE, .width = TITLE_WIDTH, .state = offsetof(pa_main_view, title), .text = DD_STR("Alpha Experiments"),
	 .style = UI_TEXT_HEADING},
	{.kind = UI_LABEL, .width = BADGE_WIDTH, .state = offsetof(pa_main_view, badge), .text = DD_STR("VIEW / RL MODEL BEHAVIOUR"),
	 .style = UI_TEXT_BADGE},
	{.kind = UI_ROW, .children = 4, .gap = 8, .flags = UI_WRAP},
	{.kind = UI_BUTTON, .id = ID_OPEN_MODEL, .state = offsetof(pa_main_view, open_model), .text = DD_STR("Load model")},
	{.kind = UI_BUTTON, .id = ID_OPEN_DATA, .state = offsetof(pa_main_view, open_data), .text = DD_STR("Load data")},
	{.kind = UI_BUTTON, .id = ID_SIMULATE, .state = offsetof(pa_main_view, simulate), .text = DD_STR("Run simulation"),
	 .flags = UI_PRIMARY},
	{.kind = UI_CHECK, .id = ID_ALL_DATES, .state = offsetof(pa_main_view, all_dates), .text = DD_STR("All dates")},
	{.kind = UI_ROW, .children = 4, .gap = 8, .flags = UI_WRAP},
	{.kind = UI_BUTTON, .id = ID_OPEN_BARS, .state = offsetof(pa_main_view, open_bars), .text = DD_STR("Open bars")},
	{.kind = UI_BUTTON, .id = ID_OPEN_RUN, .state = offsetof(pa_main_view, open_run), .text = DD_STR("Open saved run")},
	{.kind = UI_BUTTON, .id = ID_SHOW_ALL, .state = offsetof(pa_main_view, show_all), .text = DD_STR("Show all bars")},
	{.kind = UI_BUTTON, .id = ID_HELP, .state = offsetof(pa_main_view, help), .text = DD_STR("Help")},
	{.kind = UI_LABEL,
     .id = ID_HEADER,
     .state = offsetof(pa_main_view, header),
     .buffer = offsetof(pa_main_view, header_text),
     .capacity = sizeof(((pa_main_view*)0)->header_text),
     .style = UI_TEXT_STRONG},
	{.kind = UI_LABEL,
     .id = ID_READOUT,
     .state = offsetof(pa_main_view, readout),
     .buffer = offsetof(pa_main_view, readout_text),
     .capacity = sizeof(((pa_main_view*)0)->readout_text),
     .flags = UI_SELECTABLE},
	{.kind = UI_CHART,
     .id = ID_PRICE,
     .grow = 3,
     .state = offsetof(pa_main_view, price),
     .style = UI_CHART_CANDLE,
     .text = DD_STR("Price candles"),
     .flags = UI_FOCUSABLE},
	{.kind = UI_CHART,
     .id = ID_BAND,
     .height = 86,
     .state = offsetof(pa_main_view, band),
     .style = UI_CHART_BAR,
     .text = DD_STR("Model positions"),
     .flags = UI_HIDDEN},
	{.kind = UI_CHART,
     .id = ID_EQUITY,
     .grow = 1,
     .state = offsetof(pa_main_view, equity),
     .style = UI_CHART_BAR,
     .text = DD_STR("Cumulative net log return"),
     .flags = UI_HIDDEN},
	{.kind = UI_LABEL,
     .id = ID_FOOTER,
     .state = offsetof(pa_main_view, footer),
     .buffer = offsetof(pa_main_view, footer_text),
     .capacity = sizeof(((pa_main_view*)0)->footer_text),
     .flags = UI_WRAP,
     .max_height = 42,
     .style = UI_TEXT_SMALL},
	{.kind = UI_LABEL, .id = ID_LOAD_ERROR, .state = offsetof(pa_main_view, load_error),
	 .buffer = offsetof(pa_main_view, error_text), .capacity = sizeof(((pa_main_view*)0)->error_text),
	 .flags = UI_HIDDEN | UI_WRAP | UI_SELECTABLE, .style = UI_TEXT_SMALL},
};
// clang-format on

static const ui_def pa_about_def[] = {
	{.kind = UI_COLUMN, .children = 2, .gap = 16, .state = offsetof(pa_about_view, root)},
	{.kind = UI_LABEL,
     .id = ID_ABOUT_TEXT,
     .state = offsetof(pa_about_view, text),
     .text = DD_STR("View inspects model behaviour; it never trains or trades.\n\n"
                    "Load an .alpha model, load an OHLCV CSV using that model's interval and session convention, "
                    "then run the simulation. All dates includes any training overlap. Gold marks position changes.\n\n"
                    "To read an experiment run, open its matching SPQB bars and run folder.\n\n" PA_CONTROLS
                    " Use the bottom overview strip to jump to a range."),
     .flags = UI_WRAP | UI_SELECTABLE},
	{.kind = UI_BUTTON,
     .id = ID_ABOUT_OK,
     .align = UI_ALIGN_END,
     .state = offsetof(pa_about_view, ok),
     .text = DD_STR("OK"),
     .flags = UI_PRIMARY | UI_CANCEL},
};

static const ui_field pa_price_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(pa_view_bar, key)},
	{.use = UI_USE_OPEN, .type = UI_TYPE_F64, .at = offsetof(pa_view_bar, open), .text = DD_STR("open")},
	{.use = UI_USE_HIGH, .type = UI_TYPE_F64, .at = offsetof(pa_view_bar, high), .text = DD_STR("high")},
	{.use = UI_USE_LOW, .type = UI_TYPE_F64, .at = offsetof(pa_view_bar, low), .text = DD_STR("low")},
	{.use = UI_USE_CLOSE, .type = UI_TYPE_F64, .at = offsetof(pa_view_bar, close), .text = DD_STR("close")},
};

/* 0xAABBGGRR. */
static const ui_field pa_band_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(pa_view_bar, key)},
	{.use = UI_USE_VALUE,
     .type = UI_TYPE_F64,
     .at = offsetof(pa_view_bar, long_side),
     .text = DD_STR("long"),
     .color = 0xFF7EC22Eu},
	{.use = UI_USE_VALUE,
     .type = UI_TYPE_F64,
     .at = offsetof(pa_view_bar, short_side),
     .text = DD_STR("short"),
     .color = 0xFF5F4FE0u},
	{.use = UI_USE_VALUE,
     .type = UI_TYPE_F64,
     .at = offsetof(pa_view_bar, change),
     .text = DD_STR("position change"),
     .color = 0xFF36B6EAu},
};

static const ui_field pa_equity_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(pa_view_bar, key)},
	{.use = UI_USE_VALUE,
     .type = UI_TYPE_F64,
     .at = offsetof(pa_view_bar, equity),
     .text = DD_STR("equity"),
     .digits = 4},
};

static void bind_chart(pa_viewer* a, uint32_t id, const ui_field* fields, size_t field_count)
{
	ui_binding b;
	memset(&b, 0, sizeof b);
	b.fields = fields;
	b.field_count = (uint32_t)field_count;
	b.records = a->records;
	b.count = a->record_count > (size_t)UINT32_MAX ? UINT32_MAX : (uint32_t)a->record_count;
	b.stride = (uint32_t)sizeof(pa_view_bar);
	const dd_status status = ui_bind(&a->main.view, id, b);
	if (status != DD_OK)
	{
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, str("View chart binding"), dd_status_name(status));
	}
}

/* ---- What the views hear ----------------------------------------------------------------------------------------- */

static void show_data(pa_viewer* a, bool new_bars)
{
	ui_view* v = &a->main.view;
	const bool interactive = !a->agent && !a->offscreen && !a->busy;
	const bool ready = a->csv && a->model.policy != NULL && a->series.interval_ms == a->model.interval_ms &&
	                   strcmp(a->series.market.calendar, a->model.calendar) == 0;
	ui_show(v, ID_BAND, a->has_run);
	ui_show(v, ID_EQUITY, a->has_run);
	ui_enable(v, ID_OPEN_MODEL, interactive);
	ui_enable(v, ID_OPEN_DATA, interactive && a->model.policy != NULL);
	ui_enable(v, ID_SIMULATE, !a->offscreen && !a->busy && ready);
	ui_enable(v, ID_ALL_DATES, !a->offscreen && !a->busy && ready);
	ui_enable(v, ID_OPEN_BARS, interactive);
	ui_enable(v, ID_OPEN_RUN, loaded(a) && !a->csv && interactive);
	ui_enable(v, ID_SHOW_ALL, loaded(a));
	if (a->has_run)
	{
		bind_chart(a, ID_BAND, pa_band_fields, sizeof pa_band_fields / sizeof pa_band_fields[0]);
		bind_chart(a, ID_EQUITY, pa_equity_fields, sizeof pa_equity_fields / sizeof pa_equity_fields[0]);
	}
	if (new_bars)
	{
		a->main.price.hot = a->main.band.hot = a->main.equity.hot = 0;
		a->main.price.hot_at = a->main.band.hot_at = a->main.equity.hot_at = 0;
		if (loaded(a))
		{
			bind_chart(a, ID_PRICE, pa_price_fields, sizeof pa_price_fields / sizeof pa_price_fields[0]);
			(void)ui_focus(v, ID_PRICE);
		}
		if (a->simulation_count == 0)
		{
			show_bars(a, 0, a->series.count < PA_INITIAL_SPAN ? a->series.count : PA_INITIAL_SPAN);
		}
		else
		{
			show_bars(a, a->simulation_first, a->simulation_count + 1);
		}
	}
	else
	{
		show_labels(a);
	}
}

static void choose_path(pa_viewer* a, uint32_t token)
{
	const bool run = token == OPEN_RUN;
	if (a->agent || a->offscreen || a->busy || (run && !loaded(a)))
	{
		return;
	}
	static const pf_file_filter bars_filter[] = {
		{DD_STR("SPQB bars"), DD_STR("*.bin")},
		{DD_STR("All files"), DD_STR("*")},
	};
	static const pf_file_filter model_filter[] = {{DD_STR("Alpha Experiments model"), DD_STR("*.alpha")}};
	static const pf_file_filter data_filter[] = {{DD_STR("OHLCV CSV"), DD_STR("*.csv")}};
	const pf_file_filters filters = token == OPEN_MODEL  ? (pf_file_filters){model_filter, 1}
	                                : token == OPEN_DATA ? (pf_file_filters){data_filter, 1}
	                                : run ? (pf_file_filters){0}
	                                      : (pf_file_filters){bars_filter, sizeof bars_filter / sizeof bars_filter[0]};
	const char* title = run                   ? "Open saved model run folder"
	                    : token == OPEN_MODEL ? "Load a saved model"
	                    : token == OPEN_DATA  ? "Load historical CSV data"
	                                          : "Open SPQB bars file";
	const pf_file_dialog dialog = {
		.kind = run ? PF_DIALOG_FOLDER : PF_DIALOG_OPEN,
		.window = WINDOW_MAIN,
		.view = &a->main.view,
		.token = token,
		.generation = a->main.view.generation,
		.title = str(title),
		.filters = filters,
	};
	const dd_status status = pf_file_dialog_show(&dialog);
	if (status != DD_OK)
	{
		char message[160];
		const dd_string why = dd_status_name(status);
		(void)snprintf(message, sizeof message, "Could not open the picker (%.*s).", (int)why.len, (const char*)why.p);
		load_error(a, message);
		show_labels(a);
	}
}

static void chosen_path(pa_viewer* a, const ui_posted* posted)
{
	if (a->agent || a->offscreen || a->busy || posted->generation != a->main.view.generation)
	{
		return;
	}
	const pf_paths_block* paths = pf_paths_check(posted->payload);
	if (paths != NULL && (paths->flags & PF_PATHS_CANCELLED) != 0)
	{
		return;
	}
	char path[PA_PATH];
	if (paths == NULL || paths->kind != PF_PATHS_FILES || pf_paths_count(paths) != 1)
	{
		load_error(a, "No file or folder was returned by the picker.");
	}
	else if (!pa_copy(path, sizeof path, pf_paths_at(paths, 0)))
	{
		load_error(a, "The selected path is too long.");
	}
	else
	{
		const bool bars = posted->token == OPEN_BARS || posted->token == OPEN_DATA;
		const bool opened = bars                          ? load_bars(a, path, posted->token == OPEN_DATA)
		                    : posted->token == OPEN_MODEL ? load_model(a, path)
		                                                  : load_run(a, path);
		if (opened)
		{
			show_data(a, bars);
			return;
		}
	}
	show_labels(a);
}

typedef struct pa_replay_request
{
	uint64_t generation;
	bool all_dates;
} pa_replay_request;

static void replay_job(void* ctx, dd_view_u8 data)
{
	pa_viewer* a = ctx;
	pa_replay_request request;
	memcpy(&request, data.p, sizeof request);
	pa_replay_result* result = simulate(a, request.all_dates);
	if (result != NULL)
	{
		const dd_status st = pf_post_block(&a->main.view, SIMULATION_DONE, request.generation, &result->block);
		if (st == DD_OK)
		{
			return;
		}
		dd_block_free(&result->block, a->alloc);
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, str("View simulation delivery"), dd_status_name(st));
	}
	/* No result to hand over, or it was refused: the view must still hear the job end, or it stays busy. */
	const dd_status st = pf_post(&a->main.view, SIMULATION_DONE, request.generation, dd_view_of(NULL, 0));
	if (st != DD_OK)
	{
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, str("View simulation delivery"), dd_status_name(st));
	}
}

static void start_simulation(pa_viewer* a)
{
	if (a->busy || a->offscreen || !a->csv || a->model.policy == NULL)
	{
		return;
	}
	const pa_replay_request request = {.generation = a->main.view.generation,
	                                   .all_dates = a->main.all_dates.value == UI_CHECK_ON};
	const dd_status st = sys_queue_post(&a->queue, replay_job, a, dd_view_of(&request, sizeof request));
	if (st == DD_OK)
	{
		a->busy = true;
		a->load_failed = false;
		show_data(a, false);
	}
	else
	{
		load_error(a, "Could not start the simulation.");
		show_labels(a);
	}
}

static void replay_done(pa_viewer* a, const ui_posted* posted)
{
	/* One simulation runs at a time, so its end frees the controls whichever showing it was asked for. */
	a->busy = false;
	if (posted->generation != a->main.view.generation)
	{
		show_data(a, false);
		return;
	}
	const dd_block* block = dd_block_check(posted->payload, PA_REPLAY_MAGIC, 1);
	const pa_replay_result* result = block != NULL && block->size >= sizeof(pa_replay_result)
	                                     ? (const pa_replay_result*)block
	                                     : NULL;
	const bool applied = apply_simulation(a, result);
	show_data(a, false);
	if (applied)
	{
		show_bars(a, a->simulation_first, a->simulation_count + 1);
	}
}

static uint32_t about_heard(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)ctx;
	(void)reply;
	if (e->type == (uint16_t)UI_EV_PRESS && e->id == ID_ABOUT_OK)
	{
		ui_view_close(view);
		return UI_DONE;
	}
	return UI_DEFAULT;
}

static void show_about(pa_viewer* a)
{
	ui_window* w = pf_window_ui(WINDOW_MAIN);
	ui_dialog_desc desc;
	if (w == NULL || ui_view_shown(&a->about.view))
	{
		return;
	}
	memset(&a->about, 0, sizeof a->about);
	a->about.view.def = pa_about_def;
	a->about.view.count = (uint32_t)(sizeof pa_about_def / sizeof pa_about_def[0]);
	a->about.view.size = (uint32_t)sizeof a->about;
	a->about.view.name = str("about");
	memset(&desc, 0, sizeof desc);
	desc.title = str("Using View");
	desc.flags = UI_DIALOG_MODAL;
	if (ui_dialog_show(w, &a->about.view, about_heard, a, &desc) != DD_OK)
	{
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, str("price-app"), str("the About dialog could not be shown"));
	}
}

static uint32_t command_heard(pa_viewer* a, uint32_t id)
{
	switch (id)
	{
	case CMD_EXIT: (void)pf_window_close(WINDOW_MAIN); return UI_DONE;
	case CMD_ABOUT: show_about(a); return UI_DONE;
	default: return UI_DEFAULT;
	}
}

/* Offscreen: report what was presented once something was, then leave. A window that never presents fails. */
static void offscreen_tick(pa_viewer* a, ui_view* view)
{
	pf_window_info info;
	char line[2300];
	if (a->reported)
	{
		return;
	}
	memset(&info, 0, sizeof info);
	(void)pf_window_get(WINDOW_MAIN, &info);
	a->ticks += 1;
	if (info.frames == 0 && a->ticks < PA_TICKS)
	{
		return;
	}
	a->reported = true;
	(void)ui_view_timer(view, TIMER_OFFSCREEN, 0);
	(void)snprintf(line, sizeof line, "%" PRIu64 " paints  %" PRId32 "x%" PRId32 "  %s\n", info.frames, info.size.width,
	               info.size.height, a->status);
	pa_out(line);
	a->exit_code = info.frames > 0 ? 0 : 1;
	pf_quit(a->exit_code);
}

static uint32_t main_heard(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	pa_viewer* a = (pa_viewer*)ctx;
	(void)reply;
	switch (e->type)
	{
	case UI_EV_OPENED:
		if (a->offscreen)
		{
			(void)ui_view_timer(view, TIMER_OFFSCREEN, PA_TICK_MS);
		}
		return UI_DONE;
	case UI_EV_RESIZED:
		ui_show(view, ID_TITLE, a->main.branding.control.bounds.width >= TITLE_WIDTH + BRANDING_GAP + BADGE_WIDTH);
		return UI_DONE;
	case UI_EV_TIMER:
		if (e->id == TIMER_OFFSCREEN)
		{
			offscreen_tick(a, view);
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_PRESS:
		switch (e->id)
		{
		case ID_OPEN_BARS: choose_path(a, OPEN_BARS); return UI_DONE;
		case ID_OPEN_RUN: choose_path(a, OPEN_RUN); return UI_DONE;
		case ID_OPEN_MODEL: choose_path(a, OPEN_MODEL); return UI_DONE;
		case ID_OPEN_DATA: choose_path(a, OPEN_DATA); return UI_DONE;
		case ID_SIMULATE: start_simulation(a); return UI_DONE;
		case ID_SHOW_ALL: show_bars(a, 0, a->series.count); return UI_DONE;
		case ID_HELP: show_about(a); return UI_DONE;
		default: return UI_DEFAULT;
		}
	case UI_EV_POSTED:
		if (e->in.posted.token == SIMULATION_DONE)
		{
			replay_done(a, &e->in.posted);
			return UI_DONE;
		}
		if (e->in.posted.token >= OPEN_BARS && e->in.posted.token <= OPEN_DATA)
		{
			chosen_path(a, &e->in.posted);
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_VIEW:
	{
		/* One chart zoomed or panned: the others follow it. */
		const ui_chart_state* s = chart_of(a, e->id);
		if (s == NULL)
		{
			return UI_DEFAULT;
		}
		if (e->id != ID_PRICE)
		{
			a->main.price.x_first = s->x_first;
			a->main.price.x_last = s->x_last;
			ui_update(view, ID_PRICE);
		}
		set_x(a, a->main.price.x_first, a->main.price.x_last, ID_PRICE);
		show_labels(a);
		return UI_DONE;
	}
	case UI_EV_SELECT:
		if (e->id == ID_PRICE || e->id == ID_BAND || e->id == ID_EQUITY)
		{
			if (e->id != ID_PRICE)
			{
				a->main.price.hot = e->item;
				a->main.price.hot_at = e->in.value < 0 ? 0 : (uint32_t)e->in.value;
			}
			show_labels(a);
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_COMMAND: return command_heard(a, e->id);
	default: return UI_DEFAULT;
	}
}

/* ---- The agent --------------------------------------------------------------------------------------------------- */

static dd_string text_of(const pa_text* t)
{
	return pa_text_string(t);
}

/* What the window shows, as the view hook and chart_view answer. */
static void describe_view(pa_viewer* a, txt_json_writer* j, pa_text* t)
{
	txt_json_writer_member_text(j, str("bars_path"), str(a->bars_path));
	txt_json_writer_member_text(j, str("status"), str(a->status));
	if (!loaded(a))
	{
		txt_json_writer_member_boolean(j, str("loaded"), false);
		pa_text_cstr(t, "Nothing loaded: ");
		pa_text_cstr(t, a->status);
		return;
	}
	txt_json_writer_member_boolean(j, str("loaded"), true);
	txt_json_writer_member_text(j, str("symbol"), str(a->series.symbol));
	txt_json_writer_member_integer(j, str("bars"), (int64_t)a->series.count);
	pa_text_cstr(t, a->series.symbol);
	pa_text_cstr(t, "  ");
	pa_text_u64(t, (uint64_t)a->series.count);
	pa_text_cstr(t, " bars from ");
	pa_text_cstr(t, a->bars_path);
	if (a->window_open)
	{
		size_t first = 0;
		size_t count = 0;
		char from[PA_TIME_TEXT];
		char to[PA_TIME_TEXT];
		pa_text readout;
		shown_range(a, &first, &count);
		pa_format_time_ms(a->series.bars[first].time, from);
		pa_format_time_ms(a->series.bars[first + count - 1].time, to);
		pa_text_init(&readout, a->alloc);
		text_readout(&readout, a);
		txt_json_writer_key(j, str("shown"));
		txt_json_writer_object(j);
		txt_json_writer_member_integer(j, str("start"), (int64_t)first);
		txt_json_writer_member_integer(j, str("count"), (int64_t)count);
		txt_json_writer_member_text(j, str("from"), str(from));
		txt_json_writer_member_text(j, str("to"), str(to));
		txt_json_writer_end_object(j);
		txt_json_writer_member_text(j, str("readout"), text_of(&readout));
		pa_text_cstr(t, "\nShowing bars ");
		pa_text_u64(t, (uint64_t)first);
		pa_text_cstr(t, "..");
		pa_text_u64(t, (uint64_t)(first + count));
		pa_text_cstr(t, ", ");
		pa_text_cstr(t, from);
		pa_text_cstr(t, " to ");
		pa_text_cstr(t, to);
		pa_text_cstr(t, "\n");
		pa_text_put(t, text_of(&readout));
		pa_text_free(&readout);
	}
	if (a->has_run)
	{
		txt_json_writer_member_text(j, str("run"), str(a->run_id));
		pa_text_cstr(t, "\nRun ");
		pa_text_cstr(t, a->run_id);
	}
	if (a->run_problem[0] != 0)
	{
		txt_json_writer_member_text(j, str("run_problem"), str(a->run_problem));
		pa_text_cstr(t, "\n");
		pa_text_cstr(t, a->run_problem);
	}
}

static void agent_view(void* ctx, ui_agent_out* out, size_t listed)
{
	pa_viewer* a = (pa_viewer*)ctx;
	pa_text t;
	(void)listed;
	pa_text_init(&t, a->alloc);
	describe_view(a, out->json, &t);
	ld_string_buf_add(out->text, text_of(&t));
	pa_text_free(&t);
}

static void agent_busy(void* ctx, ui_agent_list* out)
{
	const pa_viewer* a = (const pa_viewer*)ctx;
	if (a->busy)
	{
		ui_agent_list_add(out, str("simulation"));
	}
}

/* A number argument as an index: held to 0 and to what an int64 holds exactly. */
static int64_t arg_index(const ui_agent_call* call, const char* name, int64_t fallback)
{
	double v = 0.0;
	if (!ui_agent_arg_number(call, str(name), &v))
	{
		return fallback;
	}
	if (!(v > 0.0))
	{
		return 0;
	}
	return v > 9.0e15 ? (int64_t)9.0e15 : (int64_t)v;
}

static void fail_with(ui_agent_result* r, const pa_viewer* a, const char* what, pa_text* t)
{
	pa_text_cstr(t, what);
	pa_text_cstr(t, a->status);
	ui_agent_result_fail(r, text_of(t));
}

static void tool_chart_series(void* ctx, ui_agent_call* call)
{
	pa_viewer* a = (pa_viewer*)ctx;
	ui_agent_result* r = ui_agent_call_result(call);
	txt_json_writer* j = ui_agent_result_json(r);
	const pa_series* s = &a->series;
	pa_text t;
	pa_text_init(&t, a->alloc);
	txt_json_writer_object(j);
	txt_json_writer_member_text(j, str("bars_path"), str(a->bars_path));
	txt_json_writer_member_text(j, str("status"), str(a->status));
	if (loaded(a))
	{
		char first[PA_TIME_TEXT];
		char last[PA_TIME_TEXT];
		char hash[17];
		pa_hex64(pa_hash_bars(s), hash);
		txt_json_writer_member_text(j, str("data_hash"), str(hash));
		pa_format_time_ms(s->bars[0].time, first);
		pa_format_time_ms(s->bars[s->count - 1].time, last);
		txt_json_writer_member_text(j, str("symbol"), str(s->symbol));
		txt_json_writer_member_integer(j, str("interval_ms"), s->interval_ms);
		txt_json_writer_member_integer(j, str("bars"), (int64_t)s->count);
		const char* format = a->csv ? "CSV" : pa_bar_format_name(s);
		txt_json_writer_member_text(j, str("format"), str(format));
		txt_json_writer_member_text(j, str("first"), str(first));
		txt_json_writer_member_text(j, str("last"), str(last));
		pa_text_cstr(&t, s->symbol);
		pa_text_cstr(&t, ": ");
		pa_text_u64(&t, (uint64_t)s->count);
		pa_text_cstr(&t, " bars of ");
		pa_text_i64(&t, s->interval_ms);
		pa_text_cstr(&t, " ms, ");
		pa_text_cstr(&t, first);
		pa_text_cstr(&t, " to ");
		pa_text_cstr(&t, last);
		pa_text_cstr(&t, " (");
		pa_text_cstr(&t, format);
		pa_text_cstr(&t, ")");
		if (s->generic)
		{
			txt_json_writer_member_text(j, str("calendar"), str(s->market.calendar));
			txt_json_writer_member_text(j, str("source"), str(s->market.source));
			txt_json_writer_member_boolean(j, str("volume_available"), s->market.volume_available);
			pa_text_cstr(&t, "; ");
			pa_text_cstr(&t, s->market.calendar);
			if (!a->csv)
			{
				txt_json_writer_member_text(j, str("currency"), str(s->market.currency));
				txt_json_writer_member_text(j, str("price_basis"), str(s->market.price_basis));
				pa_text_cstr(&t, " ");
				pa_text_cstr(&t, s->market.currency);
				pa_text_cstr(&t, " ");
				pa_text_cstr(&t, s->market.price_basis);
			}
		}
	}
	else
	{
		pa_text_cstr(&t, a->status);
	}
	if (a->model.policy != NULL)
	{
		txt_json_writer_member_text(j, str("model"), str(a->model_path));
		txt_json_writer_member_text(j, str("training_symbol"), str(a->model.symbol));
		txt_json_writer_member_integer(j, str("trained_through_ms"), a->model.trained_through);
		txt_json_writer_member_text(j, str("training_hash"), str(a->model.training_hash));
		txt_json_writer_member_text(j, str("fill"), str(a->model.next_open ? "next-open" : "same-close"));
	}
	if (a->simulation_count != 0)
	{
		txt_json_writer_member_boolean(j, str("simulation"), true);
	}
	if (a->has_run)
	{
		size_t matched = 0;
		for (size_t i = 0; i < s->count; ++i)
		{
			matched += a->position[i] != PA_NO_POSITION ? 1u : 0u;
		}
		txt_json_writer_member_text(j, str("run"), str(a->run_id));
		txt_json_writer_member_integer(j, str("run_bars"), (int64_t)matched);
		pa_text_cstr(&t, "\nRun ");
		pa_text_cstr(&t, a->run_id);
		pa_text_cstr(&t, ": ");
		pa_text_u64(&t, (uint64_t)matched);
		pa_text_cstr(&t, " bars lined up");
	}
	else if (a->run_problem[0] != 0)
	{
		txt_json_writer_member_text(j, str("run_problem"), str(a->run_problem));
		pa_text_cstr(&t, "\n");
		pa_text_cstr(&t, a->run_problem);
	}
	txt_json_writer_end_object(j);
	ui_agent_result_say(r, text_of(&t));
	pa_text_free(&t);
}

static void bar_json(txt_json_writer* j, const pa_viewer* a, size_t i)
{
	const pa_bar* b = &a->series.bars[i];
	char when[PA_TIME_TEXT];
	pa_format_time_ms(b->time, when);
	txt_json_writer_object(j);
	txt_json_writer_member_integer(j, str("index"), (int64_t)i);
	txt_json_writer_member_integer(j, str("time_ms"), b->time);
	txt_json_writer_member_text(j, str("time"), str(when));
	txt_json_writer_member_number(j, str("open"), b->open);
	txt_json_writer_member_number(j, str("high"), b->high);
	txt_json_writer_member_number(j, str("low"), b->low);
	txt_json_writer_member_number(j, str("close"), b->close);
	if (!a->series.generic || a->series.market.volume_available)
	{
		txt_json_writer_member_number(j, str("volume"), b->volume);
	}
	if (a->has_run)
	{
		const int8_t p = a->position[i];
		txt_json_writer_member_integer(j, str("position"), p == PA_NO_POSITION ? 0 : (int64_t)p);
		txt_json_writer_member_boolean(j, str("in_run"), p != PA_NO_POSITION);
		if (!isnan(a->equity[i]))
		{
			txt_json_writer_member_number(j, str("equity"), a->equity[i]);
		}
	}
	txt_json_writer_end_object(j);
}

static void tool_chart_bars(void* ctx, ui_agent_call* call)
{
	pa_viewer* a = (pa_viewer*)ctx;
	ui_agent_result* r = ui_agent_call_result(call);
	pa_text t;
	size_t shown_first = 0;
	size_t shown_count = 0;
	pa_text_init(&t, a->alloc);
	if (!loaded(a))
	{
		fail_with(r, a, "No bars are loaded: ", &t);
		pa_text_free(&t);
		return;
	}
	if (a->window_open)
	{
		shown_range(a, &shown_first, &shown_count);
	}
	{
		const size_t all = a->series.count;
		const int64_t start_arg = arg_index(call, "start", (int64_t)shown_first);
		const int64_t count_arg = arg_index(call, "count", 20);
		const size_t start = (size_t)start_arg;
		const size_t count = (size_t)(count_arg > 1000 ? 1000 : count_arg);
		size_t end = 0;
		txt_json_writer* j = NULL;
		if ((uint64_t)start_arg >= (uint64_t)all)
		{
			pa_text_cstr(&t, "start ");
			pa_text_i64(&t, start_arg);
			pa_text_cstr(&t, " is past the last bar, ");
			pa_text_u64(&t, (uint64_t)(all - 1));
			ui_agent_result_fail(r, text_of(&t));
			pa_text_free(&t);
			return;
		}
		end = all - start < count ? all : start + count;
		j = ui_agent_result_json(r);
		txt_json_writer_object(j);
		txt_json_writer_member_integer(j, str("start"), (int64_t)start);
		txt_json_writer_member_integer(j, str("count"), (int64_t)(end - start));
		txt_json_writer_key(j, str("bars"));
		txt_json_writer_array(j);
		pa_text_cstr(&t, a->series.symbol);
		pa_text_cstr(&t, " bars ");
		pa_text_u64(&t, (uint64_t)start);
		pa_text_cstr(&t, "..");
		pa_text_u64(&t, (uint64_t)end);
		pa_text_cstr(&t, ":");
		for (size_t i = start; i < end; ++i)
		{
			const pa_bar* b = &a->series.bars[i];
			bar_json(j, a, i);
			pa_text_cstr(&t, "\n  ");
			pa_text_u64(&t, (uint64_t)i);
			pa_text_cstr(&t, " ");
			text_time(&t, b->time);
			pa_text_cstr(&t, "  o ");
			text_g8(&t, b->open);
			pa_text_cstr(&t, " h ");
			text_g8(&t, b->high);
			pa_text_cstr(&t, " l ");
			text_g8(&t, b->low);
			pa_text_cstr(&t, " c ");
			text_g8(&t, b->close);
			if (a->has_run)
			{
				pa_text_cstr(&t, "  ");
				pa_text_cstr(&t, position_name(a->position[i]));
			}
		}
		txt_json_writer_end_array(j);
		txt_json_writer_end_object(j);
		ui_agent_result_say(r, text_of(&t));
	}
	pa_text_free(&t);
}

static void tool_chart_view(void* ctx, ui_agent_call* call)
{
	pa_viewer* a = (pa_viewer*)ctx;
	ui_agent_result* r = ui_agent_call_result(call);
	txt_json_writer* j = NULL;
	pa_text t;
	pa_text_init(&t, a->alloc);
	if (!a->window_open || !loaded(a))
	{
		fail_with(r, a, "No bars are shown: ", &t);
		pa_text_free(&t);
		return;
	}
	if (ui_agent_arg_flag(call, str("all"), false))
	{
		clamp_and_show(a, 0, (int64_t)a->series.count);
	}
	else
	{
		size_t first = 0;
		size_t count = 0;
		shown_range(a, &first, &count);
		clamp_and_show(a, arg_index(call, "start", (int64_t)first), arg_index(call, "count", (int64_t)count));
	}
	j = ui_agent_result_json(r);
	txt_json_writer_object(j);
	describe_view(a, j, &t);
	txt_json_writer_end_object(j);
	ui_agent_result_say(r, text_of(&t));
	pa_text_free(&t);
}

static const ui_agent_topic pa_topics[] = {
	{DD_STR("overview"),
     DD_STR("The price-app viewer over MCP. It is started with the bars to show and, optionally, a run: "
            "app --bars data/bars/X.bin --run runs/<id>; it never trains, and writes no bars or runs.\n"
            "- chart_view with no arguments answers what it shows: the instrument, the bars shown (first, count, "
            "times), the readout line and any problem loading; the tools that act answer with the same.\n"
            "- chart_series: what is loaded - symbol, interval, format, market conventions for generic data, the "
            "run and how many of its rows lined up.\n"
            "- chart_bars: bars from index start, count of them (at most 1000): time, OHLC, volume and, with a "
            "run, the position (-1 short, 0 flat, 1 long) and equity.\n"
            "- chart_view: shows count bars from index start, or every bar with all=true.\n"
            "- Keys, with the price chart's keyboard: Escape shows every bar, Home and End select the first and the "
            "last bar and bring it into view, Left and Right move the selection, add and subtract zoom. A drag pans, "
            "Ctrl with the wheel zooms about the pointer and the wheel alone scrolls.")},
};

static const ui_agent_tool pa_tools[] = {
	{DD_STR("chart_series"), DD_STR("Describe the loaded bars and run"),
     DD_STR("What the viewer has loaded: the bar file, symbol, interval, bar count, format (SPQB v1 Binance "
            "reproduction or v2 generic), first and last bar times, the market conventions of generic data "
            "(currency, calendar, price basis, whether volume is available), and the run - its directory and how "
            "many bars its equity.csv lined up with - or why there is none."),
     DD_STR("{\"type\":\"object\",\"additionalProperties\":false}"), DD_STR(""), UI_AGENT_TIER_READ,
     UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT, tool_chart_series, &app},
	{DD_STR("chart_bars"), DD_STR("Read bars with the run's positions"),
     DD_STR("Reads count bars (default 20, at most 1000) from index start (default: the first bar shown, or 0 "
            "without a window): index, time, open, high, low, close, volume where the data has it and, with a run, "
            "the position (-1 short, 0 flat, 1 long; in_run false where the run had none) and cumulative net log "
            "equity."),
     DD_STR("{\"type\":\"object\",\"properties\":{\"start\":{\"type\":\"integer\",\"minimum\":0,\"description\":"
            "\"Index of the first bar\"},\"count\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":1000,"
            "\"description\":\"How many bars (default 20)\"}},\"additionalProperties\":false}"),
     DD_STR(""), UI_AGENT_TIER_READ, UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT, tool_chart_bars, &app},
	{DD_STR("chart_view"), DD_STR("Show a range of bars"),
     DD_STR("Shows count bars from index start, or every bar with all=true, as panning and zooming would - held to "
            "the series and to the fewest the window's width shows - and answers what the window then shows. With "
            "no arguments it keeps what shows, and answers it."),
     DD_STR("{\"type\":\"object\",\"properties\":{\"start\":{\"type\":\"integer\",\"minimum\":0,\"description\":"
            "\"Index of the first bar to show\"},\"count\":{\"type\":\"integer\",\"minimum\":1,\"description\":"
            "\"How many bars to show\"},\"all\":{\"type\":\"boolean\",\"description\":\"Show every bar\"}},"
            "\"additionalProperties\":false}"),
     DD_STR(""), UI_AGENT_TIER_READ, UI_AGENT_TOOL_IDEMPOTENT | UI_AGENT_TOOL_NEEDS_WINDOW, tool_chart_view, &app},
};

static const ui_agent_app pa_view_agent = {
	.ctx = &app,
	.name = DD_STR("price-app"),
	.version = DD_STR("1.1.0"),
	.instructions = DD_STR(
		"price-app's viewer shows a bar series - price, the positions a walk-forward run took as a band and its "
		"equity - read-only. chart_view with no arguments says what it shows: the instrument, the bars in view and "
		"the readout of the selected bar, or of the last shown. chart_series describes what is loaded, chart_bars "
		"reads bars with the run's position and equity, and chart_view shows a range of bars. With the price chart's "
		"keyboard Escape shows every bar and add and subtract zoom; Ctrl with the wheel zooms, the wheel scrolls, and "
		"a drag pans."),
	.topics = pa_topics,
	.topic_count = sizeof pa_topics / sizeof pa_topics[0],
	.tools = pa_tools,
	.tool_count = sizeof pa_tools / sizeof pa_tools[0],
	.view = agent_view,
	.busy = agent_busy,
};

/* ---- The application --------------------------------------------------------------------------------------------- */

static dd_status app_start(void* ctx, const pf_start* start)
{
	pa_viewer* a = (pa_viewer*)ctx;
	pf_window_desc desc;
	ui_window* w = NULL;
	dd_status status = DD_OK;
	a->agent = start->agent;
	for (size_t i = 1; i < start->args.len; ++i)
	{
		if (pa_eq(start->args.p[i], "--offscreen"))
		{
			a->offscreen = true;
		}
	}
	load(a, start->args);

	memset(&desc, 0, sizeof desc);
	desc.title = str("Alpha Experiments - View");
	desc.size.width = 1400;
	desc.size.height = 900;
	desc.min_size.width = 480;
	desc.min_size.height = 320;
	if (a->offscreen)
	{
		desc.flags |= PF_WINDOW_OFFSCREEN;
	}
	status = pf_window_open(WINDOW_MAIN, &desc);
	if (status != DD_OK)
	{
		return status;
	}
	w = pf_window_ui(WINDOW_MAIN);
	if (w == NULL)
	{
		return DD_NOT_FOUND;
	}
	ui_window_set_slots(w, (ui_slot_list){pa_slots, sizeof pa_slots / sizeof pa_slots[0]});
	a->main.view.def = pa_main_def;
	a->main.view.count = (uint32_t)(sizeof pa_main_def / sizeof pa_main_def[0]);
	a->main.view.size = (uint32_t)sizeof a->main;
	a->main.view.name = str("chart");
	status = ui_window_set_view(w, SLOT_MAIN, &a->main.view, main_heard, a);
	if (status != DD_OK)
	{
		return status;
	}
	a->window_open = true;
	a->main.price.minimap = 1;
	if (!a->offscreen)
	{
		const sys_tasks_config task_config = {.threads = 1, .max_strands = 1};
		dd_error err = {0};
		status = sys_tasks_create(&task_config, a->alloc, &a->tasks, &err);
		if (status == DD_OK)
		{
			sys_queue_init(&a->queue, a->tasks, (sys_task_slice){&a->task, 1});
			a->queues[0] = &a->queue;
			const sys_strand_options options = {.priority = SYS_PRIORITY_NORMAL};
			status = sys_strand_start(a->tasks, (sys_queue_list){a->queues, 1}, &options, &a->strand);
		}
		if (status != DD_OK)
		{
			sys_tasks_destroy(a->tasks, a->alloc);
			a->tasks = NULL;
			return status;
		}
	}
	show_data(a, true);
	return DD_OK;
}

static void app_stop(void* ctx)
{
	pa_viewer* a = (pa_viewer*)ctx;
	sys_tasks_destroy(a->tasks, a->alloc);
	pa_model_free(&a->model);
	dd_free(a->alloc, a->records, a->record_count * sizeof *a->records);
	a->records = NULL;
	clear_run(a);
	pa_series_free(&a->series);
}

/* Whether the command line asks for a run nobody sees: --offscreen, or an agent's session or tool that does not ask to
   be seen. Its switches are ASCII, so the bytes main is given serve, whatever their encoding. */
static bool unseen_run(int argc, char** argv)
{
	dd_string parts[64];
	ui_agent_command_line line;
	ui_agent_options options;
	size_t count = 0;
	for (int i = 0; i < argc && count < sizeof parts / sizeof parts[0]; ++i)
	{
		if (i > 0 && strcmp(argv[i], "--offscreen") == 0)
		{
			return true;
		}
		parts[count] = str(argv[i]);
		count += 1;
	}
	ui_agent_command_line_parse(dd_view_string_make(parts, count), &line);
	ui_agent_command_line_options(&line, &options);
	return ui_agent_command_line_wanted(&line) && options.presence != (uint32_t)UI_AGENT_PRESENCE_VISIBLE;
}

int main(int argc, char** argv)
{
	pf_config config;
	pf_app callbacks;
	int code = 0;
	app.alloc = sys_heap_allocator();
	pa_series_init(&app.series, app.alloc);
	memset(&config, 0, sizeof config);
	/* A run nobody sees keeps no files: with no name, its log and settings are held in memory. */
	if (!unseen_run(argc, argv))
	{
		config.name = pa_tables.name;
	}
	config.ui = &pa_tables;
	config.agent = &pa_view_agent;
	config.alloc = app.alloc;
	config.render = PF_RENDER_SOFTWARE_DEFAULT;
	memset(&callbacks, 0, sizeof callbacks);
	callbacks.ctx = &app;
	callbacks.start = app_start;
	callbacks.stop = app_stop;
	code = pf_run(&config, &callbacks);
	return code != 0 ? code : app.exit_code;
}
