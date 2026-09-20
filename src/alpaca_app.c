/* SPDX-License-Identifier: MIT */
#include "alpaca.h"
#include "common.h"

#include "fg_os.h"
#include "fg_source_utils.h"
#include "libdesktop/platform.h"
#include "libdesktop/sys/heap.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/log.h"
#include "libdesktop/sys/tasks.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/ui.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>

enum
{
	WIN_MAIN = 1,
	SLOT_SIDE = 1,
	SLOT_WORK,
	ID_ACCOUNT = 10,
	ID_ACCOUNT_STATE,
	ID_ACCOUNT_ENDPOINT,
	ID_ENV_FILE,
	ID_REFRESH_ACCOUNT,
	ID_ACCOUNT_MODE,
	ID_ACCOUNT_PAPER,
	ID_ACCOUNT_LIVE,
	ID_EQUITY,
	ID_EQUITY_STATE,
	ID_POSITIONS_TITLE,
	ID_FAVOURITES_TITLE,
	ID_POSITIONS,
	ID_FAVOURITES,
	ID_MODES,
	ID_MARKET,
	ID_SEC,
	ID_FRED,
	ID_CFTC,
	ID_FINRA,
	ID_INPUT_LABEL,
	ID_INPUT,
	ID_LOAD,
	ID_OFFLINE,
	ID_INTERVALS,
	ID_FRAMES,
	ID_5MIN,
	ID_1HOUR,
	ID_1DAY,
	ID_LOG,
	ID_SMA,
	ID_PRICE,
	ID_TABLE,
	ID_FEED,
	ID_STATUS,
	ID_READOUT,
	TIMER_SMOKE,
	ID_APP_ICON,
	ID_PORTFOLIO
};

typedef struct asset_line
{
	uint64_t key;
	uint8_t selected;
	bool unsupported;
	int32_t trend;
	char symbol[PA_ALPACA_SYMBOL];
	char quantity[24], value[24], pnl[24], price[24], change[24];
} asset_line;

typedef struct research_line
{
	uint64_t key;
	char date[FG_S_TIME_TEXT];
	char known[FG_S_TIME_TEXT];
	pa_alpaca_row data;
} research_line;

typedef struct side_view
{
	ui_view view;
	ui_box_state root;
	ui_picture_state app_icon;
	ui_label_state heading, positions_title, favourites_title, summary, status, endpoint, env_file, equity_status;
	ui_tabs_state account_mode;
	ui_button_state refresh;
	ui_chart_state equity;
	ui_table_state positions, favourites;
	char summary_text[160], status_text[256], endpoint_text[80], env_text[PA_PATH + 8];
	char equity_text[112], positions_text[48], favourites_text[48];
} side_view;

typedef struct work_view
{
	ui_view view;
	ui_tabs_state modes, intervals;
	ui_box_state chart_tools;
	ui_label_state input_label, feed, status, readout;
	ui_button_state load;
	ui_check_state offline, log, sma;
	ui_edit_state input;
	ui_chart_state price;
	ui_table_state table;
	char input_text[PA_ALPACA_INPUT], undo[4096], label_text[64], feed_text[140], status_text[256], readout_text[192];
} work_view;

typedef struct job_result
{
	dd_block block;
	dd_error error;
	dd_error cache_error;
	char env_file[PA_PATH];
	union
	{
		pa_alpaca_account account;
		pa_alpaca_snapshot snapshot;
	} data;
	bool cached;
} job_result;

typedef struct alpaca_app
{
	const dd_allocator* alloc;
	side_view side;
	work_view work;
	sys_tasks* tasks;
	sys_task task;
	sys_queue queue;
	sys_queue* queues[1];
	sys_strand strand;
	pa_alpaca_mode mode;
	pa_alpaca_frame frame;
	pa_alpaca_query pending;
	pa_alpaca_snapshot snapshot;
	asset_line positions[PA_ALPACA_ASSETS], favourites[PA_ALPACA_ASSETS];
	pa_alpaca_watchlist watchlists[PA_ALPACA_WATCHLISTS];
	ui_section watch_sections[PA_ALPACA_WATCHLISTS];
	pa_alpaca_equity equity[PA_ALPACA_EQUITY_POINTS];
	research_line research[PA_ALPACA_ROWS];
	uint32_t position_count, favourite_count;
	uint32_t smoke_checks;
	char criteria[PA_ALPACA_ACCOUNT][PA_ALPACA_INPUT];
	char env_path[PA_PATH], cache_path[PA_PATH];
	bool account_live, offline, demo, offscreen, busy, initial_chart, accounts_loaded;
	bool smoke_switched, smoke_selected;
} alpaca_app;

static alpaca_app app;

/* A request in flight is work the agent waits for. */
static void alpaca_busy(void* ctx, ui_agent_list* out)
{
	const alpaca_app* a = (const alpaca_app*)ctx;
	if (a->busy)
	{
		ui_agent_list_add(out, dd_string_cstr("request"));
	}
}

static const ui_agent_app alpaca_agent = {.ctx = &app, .busy = alpaca_busy};
static const ui_app_def tables = {.name = DD_STR("Alpha Experiments - Alpaca")};
static const ui_slot slots[] = {
	{.slot = SLOT_SIDE, .dock = UI_LEFT, .split = {.initial = 458, .min = 385, .max = 620, .max_divisor = 2}},
	{.slot = SLOT_WORK, .dock = UI_FILL},
};

#define VIEW_FIELD(type, field) .state = offsetof(type, field)
#define TEXT_FIELD(type, field) .buffer = offsetof(type, field), .capacity = sizeof(((type*)0)->field)
#define CHARS(record, field) .type = UI_TYPE_CHARS, .at = offsetof(record, field), .size = sizeof(((record*)0)->field)

// clang-format off
static const ui_def side_def[] = {
	{.kind = UI_COLUMN, .children = 11, VIEW_FIELD(side_view, root), .pad = 10, .gap = 5, .flags = UI_PANEL},
	{.kind = UI_ROW, .children = 2, .gap = 8, .align = UI_ALIGN_CENTRE},
	{.kind = UI_PICTURE, .id = ID_APP_ICON, VIEW_FIELD(side_view, app_icon), .width = 72, .height = 72,
	 .flags = UI_DECORATIVE},
	{.kind = UI_COLUMN, .children = 2, .grow = 1, .gap = 5},
	{.kind = UI_LABEL, .id = ID_PORTFOLIO, VIEW_FIELD(side_view, heading), .text = DD_STR("PORTFOLIO"), .style = UI_TEXT_STRONG},
	{.kind = UI_ROW, .children = 2, .gap = 8, .flags = UI_WRAP, .align = UI_JUSTIFY_BETWEEN},
	{.kind = UI_TABS, .id = ID_ACCOUNT_MODE, .children = 2, VIEW_FIELD(side_view, account_mode),
	 .width = 152, .style = UI_TABS_SEGMENTED, .text = DD_STR("Alpaca account mode")},
	{.kind = UI_LABEL, .id = ID_ACCOUNT_PAPER, .text = DD_STR("Paper")},
	{.kind = UI_LABEL, .id = ID_ACCOUNT_LIVE, .text = DD_STR("Live")},
	{.kind = UI_BUTTON, .id = ID_REFRESH_ACCOUNT, VIEW_FIELD(side_view, refresh), .text = DD_STR("Refresh account")},
	{.kind = UI_LABEL, .id = ID_ACCOUNT, VIEW_FIELD(side_view, summary), TEXT_FIELD(side_view, summary_text),
	 .height = 34, .flags = UI_WRAP | UI_SELECTABLE},
	{.kind = UI_LABEL, .id = ID_EQUITY_STATE, VIEW_FIELD(side_view, equity_status), TEXT_FIELD(side_view, equity_text),
	 .style = UI_TEXT_STRONG},
	{.kind = UI_CHART, .id = ID_EQUITY, VIEW_FIELD(side_view, equity), .height = 94,
	 .style = UI_CHART_LINE, .flags = UI_CHART_HIDE_AXES, .text = DD_STR("Daily portfolio equity over 30 days")},
	{.kind = UI_LABEL, .id = ID_POSITIONS_TITLE, VIEW_FIELD(side_view, positions_title),
	 TEXT_FIELD(side_view, positions_text), .style = UI_TEXT_STRONG},
	{.kind = UI_TABLE, .id = ID_POSITIONS, VIEW_FIELD(side_view, positions), .grow = 1, .min_height = 60, .max_height = 145,
	 .text = DD_STR("Open positions")},
	{.kind = UI_LABEL, .id = ID_FAVOURITES_TITLE, VIEW_FIELD(side_view, favourites_title),
	 TEXT_FIELD(side_view, favourites_text), .style = UI_TEXT_STRONG},
	{.kind = UI_TABLE, .id = ID_FAVOURITES, VIEW_FIELD(side_view, favourites), .grow = 3, .min_height = 68,
	 .text = DD_STR("Saved Alpaca watchlists")},
	{.kind = UI_LABEL, .id = ID_ACCOUNT_STATE, VIEW_FIELD(side_view, status), TEXT_FIELD(side_view, status_text),
	 .height = 43, .flags = UI_WRAP | UI_SELECTABLE, .style = UI_TEXT_SMALL},
	{.kind = UI_LABEL, .id = ID_ACCOUNT_ENDPOINT, VIEW_FIELD(side_view, endpoint), TEXT_FIELD(side_view, endpoint_text),
	 .flags = UI_SELECTABLE, .style = UI_TEXT_SMALL},
	{.kind = UI_LABEL, .id = ID_ENV_FILE, VIEW_FIELD(side_view, env_file), TEXT_FIELD(side_view, env_text),
	 .flags = UI_SELECTABLE | UI_WRAP, .height = 32, .style = UI_TEXT_SMALL},
};

static const ui_def work_def[] = {
	{.kind = UI_COLUMN, .children = 7, .pad = 12, .gap = 7},
	{.kind = UI_TABS, .children = 5, .id = ID_MODES, VIEW_FIELD(work_view, modes)},
	{.kind = UI_LABEL, .id = ID_MARKET, .text = DD_STR("Market")},
	{.kind = UI_LABEL, .id = ID_SEC, .text = DD_STR("SEC")},
	{.kind = UI_LABEL, .id = ID_FRED, .text = DD_STR("FRED / ALFRED")},
	{.kind = UI_LABEL, .id = ID_CFTC, .text = DD_STR("CFTC")},
	{.kind = UI_LABEL, .id = ID_FINRA, .text = DD_STR("FINRA")},
	{.kind = UI_ROW, .children = 4, .gap = 8, .align = UI_ALIGN_CENTRE},
	{.kind = UI_LABEL, .id = ID_INPUT_LABEL, VIEW_FIELD(work_view, input_label), TEXT_FIELD(work_view, label_text),
	 .style = UI_TEXT_STRONG, .max_width = 110, .flags = UI_WRAP},
	{.kind = UI_EDIT, .id = ID_INPUT, VIEW_FIELD(work_view, input), TEXT_FIELD(work_view, input_text),
	 .extra = offsetof(work_view, undo), .extra_capacity = sizeof(((work_view*)0)->undo), .grow = 1},
	{.kind = UI_BUTTON, .id = ID_LOAD, VIEW_FIELD(work_view, load), .text = DD_STR("Load"), .flags = UI_PRIMARY},
	{.kind = UI_CHECK, .id = ID_OFFLINE, VIEW_FIELD(work_view, offline), .text = DD_STR("Offline")},
	{.kind = UI_ROW, .id = ID_INTERVALS, .children = 4, VIEW_FIELD(work_view, chart_tools), .gap = 10,
	 .align = UI_ALIGN_CENTRE, .flags = UI_WRAP},
	{.kind = UI_TABS, .id = ID_FRAMES, .children = 3, VIEW_FIELD(work_view, intervals)},
	{.kind = UI_LABEL, .id = ID_5MIN, .text = DD_STR("5m")},
	{.kind = UI_LABEL, .id = ID_1HOUR, .text = DD_STR("1h")},
	{.kind = UI_LABEL, .id = ID_1DAY, .text = DD_STR("1D")},
	{.kind = UI_CHECK, .id = ID_LOG, VIEW_FIELD(work_view, log), .text = DD_STR("Log scale")},
	{.kind = UI_CHECK, .id = ID_SMA, VIEW_FIELD(work_view, sma), .text = DD_STR("SMA 20")},
	{.kind = UI_LABEL, .id = ID_FEED, VIEW_FIELD(work_view, feed), TEXT_FIELD(work_view, feed_text),
	 .style = UI_TEXT_SMALL},
	{.kind = UI_LABEL, .id = ID_READOUT, VIEW_FIELD(work_view, readout), TEXT_FIELD(work_view, readout_text),
	 .style = UI_TEXT_CODE, .flags = UI_SELECTABLE},
	{.kind = UI_CHART, .id = ID_PRICE, VIEW_FIELD(work_view, price), .grow = 1,
	 .style = UI_CHART_CANDLE, .flags = UI_FOCUSABLE, .text = DD_STR("Market candles")},
	{.kind = UI_TABLE, .id = ID_TABLE, VIEW_FIELD(work_view, table), .grow = 1,
	 .flags = UI_HIDDEN, .text = DD_STR("Research observations")},
	{.kind = UI_LABEL, .id = ID_STATUS, VIEW_FIELD(work_view, status), TEXT_FIELD(work_view, status_text),
	 .style = UI_TEXT_SMALL, .flags = UI_WRAP | UI_SELECTABLE},
};

// clang-format on
#define ASSET_FIELDS                                                                                                   \
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(asset_line, key)},                                         \
		{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(asset_line, selected)},                               \
		{.use = UI_USE_TREND, .type = UI_TYPE_I32, .at = offsetof(asset_line, trend)},                                 \
	{                                                                                                                  \
		.use = UI_USE_TITLE, CHARS(asset_line, symbol), .text = DD_STR("Symbol")                                       \
	}
#define PRICE_FIELD                                                                                                    \
	{.use = UI_USE_COLUMN,                                                                                             \
	 CHARS(asset_line, price),                                                                                         \
	 .text = DD_STR("Price"),                                                                                          \
	 .width = 86,                                                                                                      \
	 .flags = UI_FIELD_RIGHT | UI_FIELD_TREND}
// clang-format off
static const ui_field position_fields[] = {
	ASSET_FIELDS,
	{.use = UI_USE_COLUMN, CHARS(asset_line, quantity), .text = DD_STR("Qty"), .width = 60, .flags = UI_FIELD_RIGHT},
	{.use = UI_USE_COLUMN, CHARS(asset_line, value), .text = DD_STR("Value"), .width = 92, .flags = UI_FIELD_RIGHT},
	{.use = UI_USE_COLUMN, CHARS(asset_line, pnl), .text = DD_STR("P/L"), .width = 83, .flags = UI_FIELD_RIGHT},
	PRICE_FIELD,
};
static const ui_field watch_fields[] = {
	ASSET_FIELDS,
	PRICE_FIELD,
	{.use = UI_USE_COLUMN, CHARS(asset_line, change), .text = DD_STR("Chg %"), .width = 80,
	 .flags = UI_FIELD_RIGHT | UI_FIELD_TREND},
};
#undef PRICE_FIELD
#undef ASSET_FIELDS
static const ui_field equity_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_I64, .at = offsetof(pa_alpaca_equity, time)},
	{.use = UI_USE_TIME, .type = UI_TYPE_TIME, .at = offsetof(pa_alpaca_equity, time)},
	{.use = UI_USE_VALUE, .type = UI_TYPE_F64, .at = offsetof(pa_alpaca_equity, value), .text = DD_STR("Equity"), .digits = 2},
};
static const ui_field candle_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_I64, .at = offsetof(pa_alpaca_candle, time)},
	{.use = UI_USE_TIME, .type = UI_TYPE_TIME, .at = offsetof(pa_alpaca_candle, time)},
	{.use = UI_USE_OPEN, .type = UI_TYPE_F64, .at = offsetof(pa_alpaca_candle, open)},
	{.use = UI_USE_HIGH, .type = UI_TYPE_F64, .at = offsetof(pa_alpaca_candle, high)},
	{.use = UI_USE_LOW, .type = UI_TYPE_F64, .at = offsetof(pa_alpaca_candle, low)},
	{.use = UI_USE_CLOSE, .type = UI_TYPE_F64, .at = offsetof(pa_alpaca_candle, close)},
	{.use = UI_USE_VOLUME, .type = UI_TYPE_F64, .at = offsetof(pa_alpaca_candle, volume)},
	{.use = UI_USE_VALUE, .type = UI_TYPE_F64, .at = offsetof(pa_alpaca_candle, sma20), .text = DD_STR("SMA 20")},
};
static const ui_field research_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(research_line, key)},
	{.use = UI_USE_COLUMN, CHARS(research_line, date), .text = DD_STR("Observation / report"), .width = 165},
	{.use = UI_USE_COLUMN, CHARS(research_line, known), .text = DD_STR("Known at (UTC)"), .width = 170},
	{.use = UI_USE_COLUMN, CHARS(research_line, data.item), .text = DD_STR("Series / form / market"), .width = 210},
	{.use = UI_USE_COLUMN, CHARS(research_line, data.detail), .text = DD_STR("Value / detail"), .width = 265},
};
// clang-format on

static void label(ui_view* view, uint32_t id, const char* text)
{
	const dd_status status = ui_set_text(view, id, dd_string_cstr(text));
	if (status != DD_OK)
	{
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("alpaca label"), dd_status_name(status));
	}
}

static void bind_records(ui_view* view, uint32_t id, ui_binding binding)
{
	const dd_status status = ui_bind(view, id, binding);
	if (status != DD_OK)
	{
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("alpaca data binding"), dd_status_name(status));
	}
}

static void bind(ui_view* view, uint32_t id, const ui_field* fields, size_t field_count, void* records, uint32_t count,
                 size_t stride)
{
	bind_records(view, id,
	             (ui_binding){.fields = fields,
	                          .field_count = (uint32_t)field_count,
	                          .records = records,
	                          .count = count,
	                          .stride = (uint32_t)stride});
}

static void bind_candles(alpaca_app* a)
{
	const uint32_t count = a->snapshot.query.mode == PA_ALPACA_MARKET ? a->snapshot.count : 0;
	const bool average = a->work.sma.value != 0 && count >= 20;
	bind(&a->work.view, ID_PRICE, candle_fields, sizeof candle_fields / sizeof candle_fields[0] - (average ? 0 : 1),
	     a->snapshot.data.candles, count, sizeof(pa_alpaca_candle));
}

static void show_readout(alpaca_app* a, uint64_t time)
{
	if (a->snapshot.count == 0 || a->snapshot.query.mode != PA_ALPACA_MARKET)
	{
		return;
	}
	const pa_alpaca_candle* row = &a->snapshot.data.candles[a->snapshot.count - 1];
	for (uint32_t i = 0; time != 0 && i < a->snapshot.count; ++i)
	{
		if ((uint64_t)a->snapshot.data.candles[i].time == time)
		{
			row = &a->snapshot.data.candles[i];
			break;
		}
	}
	char date[FG_S_TIME_TEXT] = "?";
	char text[192];
	(void)fg_s_format_time(row->time, dd_slice_u8_make((uint8_t*)date, sizeof date), false, NULL);
	(void)snprintf(text, sizeof text, "%s  O %.6g  H %.6g  L %.6g  C %.6g  Vol %.6g", date, row->open, row->high,
	               row->low, row->close, row->volume);
	label(&a->work.view, ID_READOUT, text);
}

static void show_snapshot(alpaca_app* a, const job_result* result)
{
	a->snapshot = result->data.snapshot;
	if (a->mode == PA_ALPACA_MARKET)
	{
		ui_chart_state* chart = &a->work.price;
		const uint32_t count = a->snapshot.count;
		chart->x_first = count > 120 ? (double)a->snapshot.data.candles[count - 120].time : 0;
		chart->x_last = count > 120 ? (double)a->snapshot.data.candles[count - 1].time : 0;
		chart->hot = 0;
		bind_candles(a);
		show_readout(a, 0);
		char feed[140];
		(void)snprintf(feed, sizeof feed, "%.31s | %s", a->snapshot.query.input,
		               strchr(a->snapshot.query.input, '/') != NULL ? "Alpaca US crypto" : "IEX equities | raw");
		label(&a->work.view, ID_FEED, feed);
	}
	else
	{
		for (uint32_t i = 0; i < a->snapshot.count; ++i)
		{
			research_line* row = &a->research[i];
			memset(row, 0, sizeof *row);
			row->key = i + 1u;
			row->data = a->snapshot.data.rows[i];
			(void)fg_s_format_time(row->data.date, dd_slice_u8_make((uint8_t*)row->date, sizeof row->date), true, NULL);
			if (row->data.known == INT64_MIN)
			{
				memcpy(row->known, "Not provided", sizeof "Not provided");
			}
			else
			{
				(void)fg_s_format_time(row->data.known, dd_slice_u8_make((uint8_t*)row->known, sizeof row->known),
				                       false, NULL);
			}
		}
		bind(&a->work.view, ID_TABLE, research_fields, sizeof research_fields / sizeof research_fields[0], a->research,
		     a->snapshot.count, sizeof a->research[0]);
	}
	char date[FG_S_TIME_TEXT] = "?";
	char status[256];
	(void)fg_s_format_time(a->snapshot.fetched, dd_slice_u8_make((uint8_t*)date, sizeof date), false, NULL);
	if (!a->offline && result->cached)
	{
		(void)snprintf(status, sizeof status, "Showing saved data (%s) | %.190s", date,
		               result->error.text[0] ? result->error.text : "Refresh failed.");
	}
	else
	{
		(void)snprintf(status, sizeof status, "%s | %s | %" PRIu32 " %s%s",
		               a->demo ? "Demo" : (result->cached ? "Cached" : "Loaded"), date, a->snapshot.count,
		               a->mode == PA_ALPACA_MARKET ? "candles" : "rows",
		               !result->cached && result->cache_error.status != DD_OK ? " | Cache write failed" : "");
	}
	label(&a->work.view, ID_STATUS, status);
}

static void asset_row(asset_line* row, uint32_t index, const pa_alpaca_asset* asset, bool position)
{
	*row = (asset_line){.key = index + 1u, .unsupported = asset->unsupported, .price = "-", .change = "-"};
	memcpy(row->symbol, asset->symbol, sizeof row->symbol);
	if (position)
	{
		(void)snprintf(row->quantity, sizeof row->quantity, "%.8g", asset->quantity);
		(void)snprintf(row->value, sizeof row->value, fabs(asset->value) < 1e9 ? "%.2f" : "%.5g", asset->value);
		(void)snprintf(row->pnl, sizeof row->pnl, fabs(asset->pnl) < 1e9 ? "%+.2f" : "%+.5g", asset->pnl);
	}
	if (asset->price > 0.0)
	{
		(void)snprintf(row->price, sizeof row->price, asset->price >= 0.01 && asset->price < 1e6 ? "%.2f" : "%.5g",
		               asset->price);
		if (asset->previous_close > 0.0)
		{
			row->trend = (asset->price > asset->previous_close) - (asset->price < asset->previous_close);
			const double change = (asset->price / asset->previous_close - 1.0) * 100.0;
			if (isfinite(change))
			{
				(void)snprintf(row->change, sizeof row->change, fabs(change) < 1000.0 ? "%+.2f" : "%+.3g", change);
			}
		}
	}
}

static void show_account(alpaca_app* a, const pa_alpaca_account* account)
{
	ui_view* const view = &a->side.view;
	label(view, ID_ACCOUNT, account->summary);
	a->accounts_loaded = true;
	a->position_count = account->position_count;
	a->favourite_count = account->favourite_count;
	for (uint32_t i = 0; i < a->position_count; ++i)
	{
		asset_row(&a->positions[i], i, &account->positions[i], true);
	}
	for (uint32_t i = 0; i < a->favourite_count; ++i)
	{
		asset_row(&a->favourites[i], i, &account->favourites[i], false);
	}
	memcpy(a->watchlists, account->watchlists, sizeof a->watchlists);
	for (uint32_t i = 0; i < account->watchlist_count; ++i)
	{
		const pa_alpaca_watchlist* list = &a->watchlists[i];
		a->watch_sections[i] = (ui_section){.first = list->first,
		                                    .count = list->count,
		                                    .title = dd_string_cstr(list->name)};
	}
	bind(view, ID_POSITIONS, position_fields, sizeof position_fields / sizeof position_fields[0], a->positions,
	     a->position_count, sizeof a->positions[0]);
	bind_records(view, ID_FAVOURITES,
	             (ui_binding){.fields = watch_fields,
	                          .field_count = sizeof watch_fields / sizeof watch_fields[0],
	                          .records = a->favourites,
	                          .count = a->favourite_count,
	                          .stride = sizeof a->favourites[0],
	                          .sections = a->watch_sections,
	                          .section_count = account->watchlist_count});
	label(view, ID_POSITIONS_TITLE, a->position_count == 0 ? "Open positions | None" : "Open positions");
	label(view, ID_FAVOURITES_TITLE, account->watchlist_count == 0 ? "Watchlists | None saved" : "Watchlists");

	char text[112];
	const bool has_chart = account->history_error.status == DD_OK && account->equity_count >= 2;
	if (has_chart)
	{
		memcpy(a->equity, account->equity, sizeof a->equity);
		bind(view, ID_EQUITY, equity_fields, sizeof equity_fields / sizeof equity_fields[0], a->equity,
		     account->equity_count, sizeof a->equity[0]);
		(void)snprintf(text, sizeof text, "30-day equity  |  %.2f", a->equity[account->equity_count - 1].value);
	}
	else
	{
		ui_unbind(view, ID_EQUITY);
		(void)snprintf(text, sizeof text, "30-day equity  |  %s",
		               account->history_error.status == DD_NOT_FOUND ? "Not enough history" : "Unavailable");
	}
	ui_show(view, ID_EQUITY, has_chart);
	label(view, ID_EQUITY_STATE, text);
	char status[256];
	(void)snprintf(status, sizeof status, "%s%s%.215s", a->demo ? "Sample portfolio" : "Account connected.",
	               account->quote_error.status == DD_OK ? "" : " Quotes: ",
	               account->quote_error.status == DD_OK
	                   ? ""
	                   : (account->quote_error.text[0] != 0 ? account->quote_error.text : "Unavailable."));
	label(view, ID_ACCOUNT_STATE, status);
}

static void demo_result(const pa_alpaca_query* query, job_result* result)
{
	if (query->mode == PA_ALPACA_ACCOUNT)
	{
		pa_alpaca_account* data = &result->data.account;
		memcpy(data->summary, "USD | Equity 102,500 | Cash 24,200", sizeof "USD | Equity 102,500 | Cash 24,200");
		data->position_count = 2;
		data->favourite_count = 4;
		data->watchlist_count = 2;
		data->positions[0] = (pa_alpaca_asset){.symbol = "AAPL",
		                                       .quantity = 25,
		                                       .value = 5250,
		                                       .pnl = 312,
		                                       .price = 211.67,
		                                       .previous_close = 209};
		data->positions[1] = (pa_alpaca_asset){.symbol = "SPY",
		                                       .quantity = 50,
		                                       .value = 30100,
		                                       .pnl = -878,
		                                       .price = 602.42,
		                                       .previous_close = 605};
		data->favourites[0] = data->positions[0];
		data->favourites[1] = (pa_alpaca_asset){.symbol = "MSFT", .price = 478.31, .previous_close = 484};
		data->favourites[2] = (pa_alpaca_asset){.symbol = "NVDA", .price = 181.49, .previous_close = 181.49};
		data->favourites[3] = (pa_alpaca_asset){.symbol = "BTC/USD", .price = 96390.55, .previous_close = 95150};
		data->watchlists[0] = (pa_alpaca_watchlist){.name = "Large cap", .count = 3};
		data->watchlists[1] = (pa_alpaca_watchlist){.name = "Digital assets", .first = 3, .count = 1};
		for (int64_t i = 0; i < 30; ++i)
		{
			if (i % 7 < 5)
			{
				const double amount = 98000.0 + 150.0 * (double)i + 900.0 * sin((double)i * 0.65);
				data->equity[data->equity_count++] = (pa_alpaca_equity){INT64_C(1777870800) + i * 86400, amount};
			}
		}
		data->equity[data->equity_count - 1].value = 102500.0;
		return;
	}
	pa_alpaca_snapshot* data = &result->data.snapshot;
	data->query = *query;
	data->fetched = INT64_C(1780315200);
	if (query->mode == PA_ALPACA_MARKET)
	{
		data->count = 240;
		const int64_t step[] = {300, 3600, 86400};
		for (uint32_t i = 0; i < data->count; ++i)
		{
			const double trend = 180.0 + (double)i * 0.15 + 13.0 * sin((double)i * 0.058);
			const double open = trend + 1.8 * sin((double)i * 1.15);
			const double close = trend + 1.7 * cos((double)i * 1.75);
			pa_alpaca_candle* row = &data->data.candles[i];
			*row = (pa_alpaca_candle){data->fetched - (int64_t)(data->count - i) * step[query->frame],
			                          open,
			                          fmax(open, close) + 0.9,
			                          fmin(open, close) - 0.9,
			                          close,
			                          2000.0 + (double)((i * 7919u) % 7000u),
			                          i < 19 ? (double)NAN : 0.0};
			if (i >= 19)
			{
				for (uint32_t j = i - 19; j <= i; ++j)
				{
					row->sma20 += data->data.candles[j].close / 20.0;
				}
			}
		}
	}
	else
	{
		const pa_alpaca_row example[] = {
			{INT64_C(1778803200), INT64_C(1778866200), "10-Q", "0000000000-26-000001"},
			{INT64_C(1778803200), INT64_C(1778866200), "DGS10", "4.36"},
			{INT64_C(1778803200), INT64_MIN, "E-mini S&P 500", "Open interest 1,200,000"},
			{INT64_C(1777593600), INT64_MIN, "Debit balances (USD millions)", "1,025,000"},
		};
		data->count = 1;
		data->data.rows[0] = example[query->mode - PA_ALPACA_SEC];
	}
}

static dd_status load_env(const alpaca_app* a, dd_arena* area, dd_arena* scratch, fg_env* env, char selected[PA_PATH],
                          dd_error* err)
{
	if (a->env_path[0] == 0)
	{
		return fg_os_env_load_upward(dd_string_make(NULL, 0), 0, area, scratch, env,
		                             dd_slice_u8_make((uint8_t*)selected, PA_PATH), err);
	}
	const dd_string path = dd_string_cstr(a->env_path);
	uint8_t full_path[PA_PATH];
	dd_string full;
	const bool resolved = sys_path_canonical(path, dd_slice_u8_make(full_path, sizeof full_path), &full, NULL) ==
	                          DD_OK &&
	                      full.len < PA_PATH;
	const dd_string chosen = resolved ? full : path;
	(void)pa_copy(selected, PA_PATH, chosen);
	dd_string text;
	const dd_status status = fg_os_read_file(chosen, FG_OS_MAX_ENV_FILE, scratch, &text, err);
	return status == DD_OK ? fg_env_parse(text, area, env, err) : status;
}

static dd_status env_key(const fg_env* env, const char* name, dd_string* value, dd_error* err)
{
	const dd_status status = fg_env_get(env, dd_string_cstr(name), value, err);
	if (status != DD_OK && status != DD_NOT_FOUND)
	{
		return status;
	}
	if (status == DD_OK && value->len != 0)
	{
		return DD_OK;
	}
	char message[96];
	(void)snprintf(message, sizeof message, "%s is %s in .env.", name, status == DD_OK ? "empty" : "missing");
	return pa_fail(err, DD_NOT_FOUND, message);
}

static void show_env_file(alpaca_app* a, const char* path)
{
	char text[PA_PATH + 8];
	(void)snprintf(text, sizeof text, ".env: %s", path);
	label(&a->side.view, ID_ENV_FILE, text);
}

static dd_status fetch_online(const alpaca_app* a, int64_t now, job_result* result)
{
	const pa_alpaca_mode mode = a->pending.mode;
	dd_arena arena, secrets;
	dd_arena_init_growable(&arena, a->alloc, 0);
	dd_arena_init_growable(&secrets, a->alloc, 0);
	dd_error* const err = &result->error;
	dd_status status = DD_OK;
	fg_client* client = NULL;
	fg_transport transport = {0};
	pa_alpaca_credentials keys = {0};
	dd_string fred_key = {0};
	fg_client_config config = {.transport = &transport,
	                           .clock = fg_os_clock(),
	                           .max_response_bytes = 16 * 1024 * 1024,
	                           .timeout_ms = 8000};
	if (mode != PA_ALPACA_CFTC && mode != PA_ALPACA_FINRA)
	{
		fg_env env = {0};
		status = load_env(a, &secrets, &arena, &env, result->env_file, err);
		if (status == DD_NOT_FOUND && a->env_path[0] != 0)
		{
			status = pa_fail(err, status, "The file selected by --env was not found.");
		}
		else if (status != DD_OK)
		{
			char message[256];
			(void)snprintf(message, sizeof message, "%s%.205s",
			               status == DD_MALFORMED ? "Invalid .env: " : "Cannot load credentials: ", err->text);
			status = pa_fail(err, status, message);
		}
		if (status == DD_OK && (mode == PA_ALPACA_ACCOUNT || mode == PA_ALPACA_MARKET))
		{
			status = env_key(&env, "ALPACA_API_KEY", &keys.key, err);
			if (status == DD_OK)
			{
				status = env_key(&env, "ALPACA_API_SECRET", &keys.secret, err);
			}
		}
		if (status == DD_OK && mode == PA_ALPACA_SEC)
		{
			if (fg_env_get(&env, dd_string_cstr("SEC_USER_AGENT"), &config.user_agent, NULL) != DD_OK ||
			    config.user_agent.len == 0)
			{
				status = pa_fail(err, DD_NOT_FOUND, "Set SEC_USER_AGENT to your name and contact email in .env.");
			}
		}
		if (status == DD_OK && mode == PA_ALPACA_FRED)
		{
			if (fg_env_get(&env, dd_string_cstr("FRED_API_KEY"), &fred_key, NULL) != DD_OK || fred_key.len == 0)
			{
				status = pa_fail(err, DD_NOT_FOUND, "Set FRED_API_KEY in .env to fetch first releases.");
			}
		}
		if (status == DD_OK)
		{
			status = fg_os_transport_open(a->alloc, &transport, err);
		}
		if (status == DD_OK)
		{
			transport.post = NULL;
			status = fg_client_create(&config, a->alloc, &client, err);
		}
	}
	if (status == DD_OK)
	{
		if (mode == PA_ALPACA_ACCOUNT)
		{
			status = pa_alpaca_read_account(client, keys, a->account_live, &arena, &result->data.account, err);
		}
		else if (mode == PA_ALPACA_MARKET)
		{
			status = pa_alpaca_read_market(client, keys, &a->pending, now, &arena, &result->data.snapshot, err);
		}
		else
		{
			status = pa_alpaca_read_research(client, fred_key, &a->pending, now, &arena, &result->data.snapshot, err);
		}
	}
	fg_client_destroy(client, a->alloc);
	fg_os_transport_close(&transport, a->alloc);
	dd_arena_free(&arena);
	dd_arena_free(&secrets);
	return status;
}

/* The request's answer: the demo's, the network's, or the cache's when the network has none. */
static void fill_result(alpaca_app* a, job_result* result)
{
	if (a->demo)
	{
		demo_result(&a->pending, result);
		return;
	}
	const int64_t now = sys_utc_now() / INT64_C(10000000) - INT64_C(11644473600);
	const dd_string path = dd_string_cstr(a->cache_path);
	dd_status status = a->offline ? DD_NOT_FOUND : fetch_online(a, now, result);
	result->error.status = status;
	if (a->pending.mode == PA_ALPACA_ACCOUNT)
	{
		return;
	}
	if (status == DD_OK)
	{
		result->cache_error.status = pa_alpaca_cache_write(path, &result->data.snapshot, a->alloc,
		                                                   &result->cache_error);
		return;
	}
	status = pa_alpaca_cache_read(path, &a->pending, a->alloc, &result->data.snapshot, &result->cache_error);
	result->cache_error.status = status;
	result->cached = status == DD_OK;
	if (a->offline)
	{
		result->error = result->cache_error;
	}
}

static void run_job(void* ctx, dd_view_u8 payload)
{
	alpaca_app* a = ctx;
	uint64_t generation = 0;
	memcpy(&generation, payload.p, sizeof generation);
	job_result* result = dd_alloc(a->alloc, sizeof *result);
	if (result != NULL)
	{
		memset(result, 0, sizeof *result);
		result->block = (dd_block){.magic = 0x414c5041, .version = 1, .size = sizeof *result};
		fill_result(a, result);
		const dd_status posted = pf_post_block(&a->work.view, 1, generation, &result->block);
		if (posted == DD_OK)
		{
			return;
		}
		dd_block_free(&result->block, a->alloc);
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("alpaca refresh delivery"), dd_status_name(posted));
	}
	/* No result to hand over, or it was refused: the view must still hear the request end, or it stays busy. */
	const dd_status posted = pf_post(&a->work.view, 1, generation, dd_view_of(NULL, 0));
	if (posted != DD_OK)
	{
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("alpaca refresh delivery"), dd_status_name(posted));
	}
}

static void controls(alpaca_app* a)
{
	const bool account = !a->busy && (!a->offline || a->demo);
	ui_enable(&a->work.view, ID_MODES, !a->busy);
	ui_enable(&a->work.view, ID_FRAMES, !a->busy);
	ui_enable(&a->work.view, ID_OFFLINE, !a->busy);
	ui_enable(&a->work.view, ID_LOAD, !a->busy);
	ui_enable(&a->work.view, ID_INPUT, !a->busy);
	ui_enable(&a->side.view, ID_ACCOUNT_MODE, account);
	ui_enable(&a->side.view, ID_REFRESH_ACCOUNT, account);
	ui_enable(&a->side.view, ID_POSITIONS, !a->busy);
	ui_enable(&a->side.view, ID_FAVOURITES, !a->busy);
}

static void start_job(alpaca_app* a, bool account)
{
	if (a->busy || (account && a->offline && !a->demo))
	{
		return;
	}
	dd_error err = {0};
	dd_status status = DD_OK;
	if (account)
	{
		a->pending.mode = PA_ALPACA_ACCOUNT;
	}
	else
	{
		status = pa_alpaca_query_set(&a->pending, a->mode, a->frame, dd_string_cstr(a->work.input_text), &err);
		if (status == DD_OK)
		{
			if (a->pending.mode != a->snapshot.query.mode || a->pending.frame != a->snapshot.query.frame ||
			    strcmp(a->pending.input, a->snapshot.query.input) != 0)
			{
				a->snapshot.count = 0;
				ui_unbind(&a->work.view, ID_PRICE);
				ui_unbind(&a->work.view, ID_TABLE);
				label(&a->work.view, ID_READOUT, "");
			}
			(void)snprintf(a->criteria[a->mode], sizeof a->criteria[0], "%s", a->pending.input);
		}
	}
	if (status == DD_OK)
	{
		const uint64_t generation = a->work.view.generation;
		status = sys_queue_post(&a->queue, run_job, a, dd_view_of(&generation, sizeof generation));
		if (status == DD_OK)
		{
			a->busy = true;
			controls(a);
			label(account ? &a->side.view : &a->work.view, account ? ID_ACCOUNT_STATE : ID_STATUS,
			      account ? "Reading Alpaca account..." : (a->offline ? "Reading cache..." : "Loading data..."));
			return;
		}
	}
	label(account ? &a->side.view : &a->work.view, account ? ID_ACCOUNT_STATE : ID_STATUS,
	      err.text[0] ? err.text : "Could not queue the request.");
}

static void set_mode(alpaca_app* a, pa_alpaca_mode next)
{
	const bool chart = next == PA_ALPACA_MARKET;
	a->mode = next;
	a->work.modes.selected = (uint32_t)ID_MARKET + (uint32_t)next;
	ui_update(&a->work.view, ID_MODES);
	ui_show(&a->work.view, ID_INTERVALS, chart);
	ui_show(&a->work.view, ID_READOUT, chart);
	ui_show(&a->work.view, ID_PRICE, chart);
	ui_show(&a->work.view, ID_TABLE, !chart);
	static const char* const labels[] = {"Symbol", "Ticker / CIK", "Series ID", "TFF CSV / TSV", "Margin CSV / TSV"};
	label(&a->work.view, ID_INPUT_LABEL, labels[next]);
	label(&a->work.view, ID_INPUT, a->criteria[next]);
	label(&a->work.view, ID_STATUS,
	      chart ? "Load a symbol or select an asset from the sidebar." : "Enter a series or file, then Load.");
	a->snapshot.count = 0;
	ui_unbind(&a->work.view, ID_PRICE);
	ui_unbind(&a->work.view, ID_TABLE);
	label(&a->work.view, ID_READOUT, "");
	if (a->demo || a->criteria[next][0] != 0)
	{
		start_job(a, false);
	}
}

static void job_done(alpaca_app* a, const ui_posted* posted)
{
	const bool account = a->pending.mode == PA_ALPACA_ACCOUNT;
	/* One request runs at a time, so its end frees the controls; a result for a showing since ended is dropped. */
	a->busy = false;
	controls(a);
	if (posted->generation != a->work.view.generation)
	{
		return;
	}
	const dd_block* block = dd_block_check(posted->payload, 0x414c5041, 1);
	if (block == NULL || block->size != sizeof(job_result))
	{
		label(account ? &a->side.view : &a->work.view, account ? ID_ACCOUNT_STATE : ID_STATUS,
		      "Could not allocate the request result.");
	}
	else
	{
		const job_result* result = (const job_result*)block;
		if (!a->demo && !a->offline && a->pending.mode != PA_ALPACA_CFTC && a->pending.mode != PA_ALPACA_FINRA)
		{
			show_env_file(a, result->env_file[0] != 0 ? result->env_file : "no file selected");
		}
		if (account)
		{
			if (result->error.status == DD_OK)
			{
				show_account(a, &result->data.account);
			}
			else
			{
				char status[256];
				(void)snprintf(status, sizeof status, "%s%.205s",
				               a->accounts_loaded ? "Refresh failed; previous data. " : "",
				               result->error.text[0] ? result->error.text : "Could not read account.");
				label(&a->side.view, ID_ACCOUNT_STATE, status);
			}
		}
		else if (result->error.status == DD_OK || result->cached)
		{
			show_snapshot(a, result);
		}
		else
		{
			char status[256];
			(void)snprintf(status, sizeof status, "%.195s%s",
			               result->error.text[0] ? result->error.text : "Could not load data.",
			               !a->offline && result->cache_error.status != DD_NOT_FOUND &&
			                       result->cache_error.status != DD_OK
			                   ? " | Cache read failed"
			                   : "");
			label(&a->work.view, ID_STATUS, status);
		}
	}
	if (account && a->initial_chart)
	{
		a->initial_chart = false;
		start_job(a, false);
	}
}

static void show_account_mode(alpaca_app* a)
{
	label(&a->side.view, ID_ACCOUNT, a->demo ? "Demo account" : (a->account_live ? "Alpaca live" : "Alpaca paper"));
	label(&a->side.view, ID_EQUITY_STATE, "30-day equity");
	label(&a->side.view, ID_POSITIONS_TITLE, "Open positions");
	label(&a->side.view, ID_FAVOURITES_TITLE, "Watchlists");
	ui_show(&a->side.view, ID_EQUITY, false);
	char endpoint[80];
	(void)snprintf(endpoint, sizeof endpoint, "%s | %s", a->account_live ? "Live" : "Paper",
	               pa_alpaca_account_host(a->account_live));
	label(&a->side.view, ID_ACCOUNT_ENDPOINT, a->demo ? "Demo | no connection" : endpoint);
}

static void load_app_icon(alpaca_app* a)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, a->alloc, 0);
	dd_pack pack = dd_pack_alloc(a->alloc);
	const pf_image_block* image = NULL;
	const dd_status status = pf_image_app_icon(&pack, &scratch, &image);
	const dd_string category = DD_STR("alpaca app icon");
	if (status != DD_OK)
	{
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, category, dd_status_name(status));
	}
	else
	{
		if (pf_image_success(image))
		{
			const dd_image_view pixels = pf_image_view(image);
			const dd_status put = draw_textures_put(pf_textures(), pixels, &a->side.app_icon.texture);
			if (put == DD_OK)
			{
				a->side.app_icon.size = (ld_size){pixels.width, pixels.height};
			}
			else
			{
				sys_log_write(pf_log(), SYS_LOG_MESSAGE, category, dd_status_name(put));
			}
		}
		else
		{
			sys_log_write(pf_log(), SYS_LOG_MESSAGE, category, pf_image_diagnostic(image));
		}
		dd_block_free(&image->header, a->alloc);
	}
	dd_arena_free(&scratch);
}

static uint32_t side_heard(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)reply;
	alpaca_app* a = ctx;
	if (e->type == UI_EV_RESIZED)
	{
		/* A wrapped Refresh takes the heading's line, never the account selector's. */
		const ld_rectf account = a->side.account_mode.control.bounds;
		ui_show(view, ID_PORTFOLIO, a->side.refresh.control.bounds.y < account.y + account.height);
		return UI_DONE;
	}
	if (e->type == UI_EV_OPENED)
	{
		load_app_icon(a);
		return UI_DONE;
	}
	if (e->type == UI_EV_CLOSED)
	{
		draw_textures_remove(pf_textures(), a->side.app_icon.texture);
		a->side.app_icon.texture = (draw_texture_ref){0};
		return UI_DONE;
	}
	if (e->type == UI_EV_PRESS && e->id == ID_REFRESH_ACCOUNT)
	{
		start_job(a, true);
		return UI_DONE;
	}
	if (!a->busy && (!a->offline || a->demo) && e->type == UI_EV_SELECT && e->id == ID_ACCOUNT_MODE &&
	    (e->in.value == ID_ACCOUNT_PAPER || e->in.value == ID_ACCOUNT_LIVE))
	{
		const bool live = e->in.value == ID_ACCOUNT_LIVE;
		if (live != a->account_live)
		{
			a->account_live = live;
			a->side.account_mode.selected = live ? ID_ACCOUNT_LIVE : ID_ACCOUNT_PAPER;
			ui_update(&a->side.view, ID_ACCOUNT_MODE);
			a->accounts_loaded = false;
			a->position_count = 0;
			a->favourite_count = 0;
			ui_unbind(&a->side.view, ID_POSITIONS);
			ui_unbind(&a->side.view, ID_FAVOURITES);
			ui_unbind(&a->side.view, ID_EQUITY);
			show_account_mode(a);
			show_env_file(a, a->demo ? "not read" : "checking");
			start_job(a, true);
		}
		return UI_DONE;
	}
	if (!a->busy && (e->type == UI_EV_SELECT || e->type == UI_EV_OPEN))
	{
		const uint64_t key = e->type == UI_EV_OPEN ? e->item : e->in.selection.focus;
		const asset_line* asset = NULL;
		if (e->id == ID_POSITIONS && key > 0 && key <= a->position_count)
		{
			asset = &a->positions[key - 1];
		}
		if (e->id == ID_FAVOURITES && key > 0 && key <= a->favourite_count)
		{
			asset = &a->favourites[key - 1];
		}
		if (asset != NULL)
		{
			if (asset->unsupported)
			{
				label(&a->work.view, ID_STATUS, "Charts are available for US equities and supported crypto pairs.");
			}
			else
			{
				(void)snprintf(a->criteria[PA_ALPACA_MARKET], sizeof a->criteria[0], "%s", asset->symbol);
				set_mode(a, PA_ALPACA_MARKET);
			}
			return UI_DONE;
		}
	}
	return UI_DEFAULT;
}

static uint32_t work_heard(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)reply;
	alpaca_app* a = ctx;
	if (e->type == UI_EV_POSTED && e->in.posted.token == 1)
	{
		job_done(a, &e->in.posted);
		return UI_DONE;
	}
	if (e->type == UI_EV_PRESS && e->id == ID_LOAD)
	{
		start_job(a, false);
		return UI_DONE;
	}
	if (e->type == UI_EV_COMMIT && e->id == ID_INPUT && e->via == UI_VIA_KEY &&
	    strcmp(a->work.input_text, a->criteria[a->mode]) != 0)
	{
		start_job(a, false);
		return UI_DONE;
	}
	if (e->type == UI_EV_SELECT)
	{
		if (!a->busy && e->id == ID_MODES && e->in.value >= ID_MARKET && e->in.value <= ID_FINRA)
		{
			set_mode(a, (pa_alpaca_mode)(e->in.value - ID_MARKET));
			return UI_DONE;
		}
		if (!a->busy && e->id == ID_FRAMES && e->in.value >= ID_5MIN && e->in.value <= ID_1DAY)
		{
			a->frame = (pa_alpaca_frame)(e->in.value - ID_5MIN);
			start_job(a, false);
			return UI_DONE;
		}
		if (e->id == ID_PRICE)
		{
			show_readout(a, e->item);
			return UI_DONE;
		}
	}
	if (e->type == UI_EV_TOGGLE)
	{
		if (e->id == ID_OFFLINE && !a->busy)
		{
			a->offline = e->in.value != 0;
			controls(a);
			show_env_file(a, a->demo || a->offline ? "not read" : "not checked");
			label(&a->side.view, ID_ACCOUNT_STATE,
			      a->offline ? "Offline: account refresh disabled." : "Select Refresh account.");
			start_job(a, false);
			return UI_DONE;
		}
		if (e->id == ID_LOG)
		{
			a->work.price.log_scale = e->in.value != 0 ? 1 : 0;
			ui_update(view, ID_PRICE);
			return UI_DONE;
		}
		if (e->id == ID_SMA)
		{
			bind_candles(a);
			return UI_DONE;
		}
	}
	if (e->type == UI_EV_TIMER && e->id == TIMER_SMOKE && !a->busy)
	{
		pf_window_info info;
		const bool market = a->mode == PA_ALPACA_MARKET;
		const ui_picture_state* icon = &a->side.app_icon;
		const ld_rectf icon_bounds = icon->control.bounds;
		const ld_rectf account = a->side.account_mode.control.bounds;
		const ld_rectf refresh = a->side.refresh.control.bounds;
		const ld_rectf offline = a->work.offline.control.bounds;
		if (account.width < 120 || refresh.width <= 0 || refresh.x + refresh.width > a->side.view.bounds.width ||
		    a->work.input.control.bounds.width <= 0 || a->work.load.control.bounds.width <= 0 || offline.width <= 0 ||
		    offline.x + offline.width > view->bounds.width || a->work.status.control.bounds.height <= 0)
		{
			fputs("Alpaca demo clipped the account or research controls.\n", stderr);
			pf_quit(1);
			return UI_DONE;
		}
		if (icon->texture.generation == 0 || fabsf(icon_bounds.width - 72.0f) > 0.01f ||
		    fabsf(icon_bounds.height - 72.0f) > 0.01f ||
		    icon_bounds.x + icon_bounds.width > a->side.account_mode.control.bounds.x)
		{
			fputs("Alpaca demo failed to display its 72-DIP icon left of the account selector.\n", stderr);
			pf_quit(1);
			return UI_DONE;
		}
		const bool ok = pf_window_get(WIN_MAIN, &info) == DD_OK && info.frames > 0 && a->position_count == 2 &&
		                a->favourite_count == 4 && a->side.positions.items.binding.count == 2 &&
		                a->side.favourites.items.binding.count == 4 &&
		                a->side.favourites.items.binding.section_count == 2 &&
		                a->side.favourites.items.binding.sections[1].first == 3 && a->side.equity.binding.count == 22 &&
		                a->side.equity.control.bounds.height > 0.0f && a->positions[0].trend > 0 &&
		                a->positions[1].trend < 0 && a->favourites[2].trend == 0 &&
		                pa_eq(dd_string_cstr(a->favourites[1].price), "478.31") && a->snapshot.query.mode == a->mode &&
		                (market ? a->work.price.binding.count == 240 : a->work.table.items.binding.count == 1);
		if (!ok)
		{
			fputs("Alpaca demo failed to bind or paint its data.\n", stderr);
			pf_quit(1);
		}
		else if (!a->smoke_switched)
		{
			if (pf_window_set_size(WIN_MAIN, (ld_size){740, 560}) != DD_OK)
			{
				pf_quit(1);
				return UI_DONE;
			}
			const bool live = !a->account_live;
			const uint32_t target = live ? ID_ACCOUNT_LIVE : ID_ACCOUNT_PAPER;
			const ui_event select = {.type = UI_EV_SELECT, .id = ID_ACCOUNT_MODE, .in.value = target};
			(void)side_heard(a, &a->side.view, &select, NULL);
			if (a->account_live != live || a->accounts_loaded || a->position_count != 0 || a->favourite_count != 0 ||
			    !a->busy || a->side.account_mode.selected != target || a->side.positions.items.binding.count != 0 ||
			    a->side.favourites.items.binding.count != 0 || a->side.favourites.items.binding.section_count != 0 ||
			    a->side.equity.binding.count != 0)
			{
				fputs("Alpaca demo failed to switch accounts without showing the previous portfolio.\n", stderr);
				pf_quit(1);
			}
			a->smoke_switched = true;
			return UI_DONE;
		}
		else if (!a->smoke_selected)
		{
			const ui_action select = {.kind = UI_DO_SELECT,
			                          .via = UI_VIA_TEST,
			                          .view = a->side.view.index,
			                          .id = ID_FAVOURITES,
			                          .key = 4};
			if (ui_window_act(pf_window_ui(WIN_MAIN), &select) != DD_OK)
			{
				fputs("Alpaca demo could not select a ticker from a watchlist.\n", stderr);
				pf_quit(1);
			}
			a->smoke_selected = true;
		}
		else if (a->smoke_checks == 0 && strcmp(a->snapshot.query.input, "BTC/USD") != 0)
		{
			fputs("Alpaca demo failed to chart the ticker selected from a watchlist.\n", stderr);
			pf_quit(1);
		}
		else
		{
			++a->smoke_checks;
			if (a->mode == PA_ALPACA_FINRA)
			{
				printf("Alpaca demo painted %" PRIu32 " modes, 2 positions, 2 watchlists and an equity chart.\n",
				       a->smoke_checks);
				pf_quit(0);
			}
			else
			{
				set_mode(a, (pa_alpaca_mode)((uint32_t)a->mode + 1));
			}
		}
		return UI_DONE;
	}
	return UI_DEFAULT;
}

/* An argument the viewer reads elsewhere: main's checks, libdesktop's renderer switches, and agent mode's switches with
   a -tool: call's name=value pairs. */
static bool read_elsewhere(ui_agent_command_line* line, dd_string arg)
{
	return pa_eq(arg, "--check-providers") || pa_eq(arg, "--check-account") || pa_eq(arg, "-gpu") ||
	       pa_eq(arg, "--gpu") || pa_eq(arg, "-cpu") || pa_eq(arg, "--cpu") || ui_agent_command_line_read(line, arg);
}

/* Any other argument is refused: a typo must not open the viewer on the defaults it meant to change. */
static dd_status setup_arguments(alpaca_app* a, dd_view_string args, bool agent)
{
	ui_agent_command_line line;
	memset(&line, 0, sizeof line);
	a->demo = agent;
	a->frame = PA_ALPACA_1DAY;
	memcpy(a->criteria[PA_ALPACA_MARKET], "AAPL", sizeof "AAPL");
	memcpy(a->criteria[PA_ALPACA_SEC], "AAPL", sizeof "AAPL");
	memcpy(a->criteria[PA_ALPACA_FRED], "DGS10", sizeof "DGS10");
	for (size_t i = 1; i < args.len; ++i)
	{
		const dd_string arg = args.p[i];
		if (pa_eq(arg, "--demo"))
		{
			a->demo = true;
		}
		else if (pa_eq(arg, "--offscreen"))
		{
			a->demo = true;
			a->offscreen = true;
		}
		else if (pa_eq(arg, "--offline"))
		{
			a->offline = true;
		}
		else if (pa_eq(arg, "--live"))
		{
			a->account_live = true;
		}
		else if (pa_eq(arg, "--paper"))
		{
			a->account_live = false;
		}
		else if (pa_eq(arg, "--env") || pa_eq(arg, "--symbol"))
		{
			const bool env = pa_eq(arg, "--env");
			char* out = env ? a->env_path : a->criteria[PA_ALPACA_MARKET];
			const size_t capacity = env ? sizeof a->env_path : sizeof a->criteria[0];
			if (i + 1 == args.len || args.p[i + 1].len == 0 || args.p[i + 1].len >= capacity)
			{
				fputs("Alpaca viewer: --env and --symbol require a value.\n", stderr);
				return DD_INVALID_ARGUMENT;
			}
			const dd_string value = args.p[++i];
			memcpy(out, value.p, value.len);
			out[value.len] = 0;
		}
		else if (!read_elsewhere(&line, arg))
		{
			const int shown = arg.len < 200 ? (int)arg.len : 200;
			fprintf(stderr, "Alpaca viewer: unknown argument %.*s\n", shown, (const char*)arg.p);
			return DD_INVALID_ARGUMENT;
		}
	}
	return DD_OK;
}

static dd_status app_start(void* ctx, const pf_start* start)
{
	alpaca_app* a = ctx;
	const dd_status setup = setup_arguments(a, start->args, start->agent);
	if (setup != DD_OK)
	{
		return setup;
	}
	if (!a->demo)
	{
		dd_string folder;
		char path[PA_PATH];
		const dd_status status = pf_app_data_folder(dd_slice_u8_make((uint8_t*)path, sizeof path), &folder);
		if (status != DD_OK || folder.len >= sizeof path)
		{
			fputs("Alpaca viewer: cannot open its local data folder.\n", stderr);
			return status == DD_OK ? DD_LIMIT : status;
		}
		path[folder.len] = 0;
		if (!pa_join(a->cache_path, path, "market-research-v1.cdb"))
		{
			return DD_LIMIT;
		}
	}
	else
	{
		memcpy(a->criteria[PA_ALPACA_CFTC], "sample-tff.csv", sizeof "sample-tff.csv");
		memcpy(a->criteria[PA_ALPACA_FINRA], "sample-margin.csv", sizeof "sample-margin.csv");
	}
	const pf_window_desc desc = {.title = DD_STR("Alpha Experiments - Alpaca"),
	                             .size = {1400, 850},
	                             .min_size = {740, 480},
	                             .flags = a->offscreen ? PF_WINDOW_OFFSCREEN : 0};
	dd_status status = pf_window_open(WIN_MAIN, &desc);
	if (status != DD_OK)
	{
		return status;
	}
	ui_window* w = pf_window_ui(WIN_MAIN);
	ui_window_set_slots(w, (ui_slot_list){slots, sizeof slots / sizeof slots[0]});
	a->side.view = (ui_view){.def = side_def,
	                         .count = sizeof side_def / sizeof side_def[0],
	                         .size = sizeof a->side,
	                         .name = DD_STR("Portfolio")};
	a->work.view = (ui_view){.def = work_def,
	                         .count = sizeof work_def / sizeof work_def[0],
	                         .size = sizeof a->work,
	                         .name = DD_STR("Markets and research")};
	a->work.modes.selected = ID_MARKET;
	a->work.intervals.selected = ID_1DAY;
	a->work.offline.value = a->offline ? 1 : 0;
	a->side.account_mode.selected = a->account_live ? ID_ACCOUNT_LIVE : ID_ACCOUNT_PAPER;
	status = ui_window_set_view(w, SLOT_SIDE, &a->side.view, side_heard, a);
	if (status == DD_OK)
	{
		status = ui_window_set_view(w, SLOT_WORK, &a->work.view, work_heard, a);
	}
	if (status != DD_OK)
	{
		return status;
	}
	a->work.price.minimap = 1;
	const sys_tasks_config task_config = {.threads = 1, .max_strands = 1};
	dd_error err;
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
	label(&a->work.view, ID_INPUT_LABEL, "Symbol");
	label(&a->work.view, ID_INPUT, a->criteria[PA_ALPACA_MARKET]);
	show_account_mode(a);
	show_env_file(a, a->demo || a->offline ? "not read" : "searching");
	controls(a);
	if (!a->offline || a->demo)
	{
		a->initial_chart = true;
		start_job(a, true);
	}
	else
	{
		label(&a->side.view, ID_ACCOUNT_STATE, "Offline: account data is not cached.");
		start_job(a, false);
	}
	if (a->offscreen)
	{
		status = ui_view_timer(&a->work.view, TIMER_SMOKE, 250);
	}
	return status;
}

static void app_stop(void* ctx)
{
	alpaca_app* a = ctx;
	sys_tasks_destroy(a->tasks, a->alloc);
}

static int check_providers(alpaca_app* a, bool account_only)
{
	static const struct
	{
		pa_alpaca_mode mode;
		const char* name;
		const char* input;
	} checks[] = {
		{PA_ALPACA_ACCOUNT, "Alpaca account", ""},
		{PA_ALPACA_MARKET, "Alpaca market data", NULL},
		{PA_ALPACA_SEC, "SEC", "BE"},
		{PA_ALPACA_FRED, "FRED/ALFRED", "DGS10"},
	};
	job_result* result = dd_alloc(a->alloc, sizeof *result);
	if (result == NULL)
	{
		pa_err("Could not allocate provider check.\n");
		return 2;
	}
	char text[PA_PATH + 128];
	(void)snprintf(text, sizeof text, "Account endpoint: %s (%s)\n", pa_alpaca_account_host(a->account_live),
	               a->account_live ? "Live" : "Paper");
	pa_out(text);
	int code = 0;
	const int64_t now = sys_utc_now() / INT64_C(10000000) - INT64_C(11644473600);
	const size_t count = account_only ? 1 : sizeof checks / sizeof checks[0];
	for (size_t i = 0; i < count; ++i)
	{
		memset(result, 0, sizeof *result);
		dd_status status = DD_OK;
		const char* input = checks[i].input != NULL ? checks[i].input : a->criteria[PA_ALPACA_MARKET];
		if (checks[i].mode == PA_ALPACA_ACCOUNT)
		{
			a->pending.mode = PA_ALPACA_ACCOUNT;
		}
		else
		{
			status = pa_alpaca_query_set(&a->pending, checks[i].mode, PA_ALPACA_1DAY, dd_string_cstr(input),
			                             &result->error);
		}
		if (status == DD_OK)
		{
			status = fetch_online(a, now, result);
		}
		if (i == 0)
		{
			(void)snprintf(text, sizeof text, ".env: %s\n",
			               result->env_file[0] ? result->env_file : "no file selected");
			pa_out(text);
		}
		if (status != DD_OK)
		{
			const dd_string why = dd_status_name(status);
			(void)snprintf(text, sizeof text, "%s [%.*s]: %s\n", checks[i].name, (int)why.len, (const char*)why.p,
			               result->error.text);
			code = 1;
		}
		else if (checks[i].mode == PA_ALPACA_ACCOUNT)
		{
			const pa_alpaca_account* account = &result->data.account;
			(void)snprintf(text, sizeof text,
			               "%s: account, positions and watchlists loaded; quotes %s; 30-day equity %s\n",
			               checks[i].name, account->quote_error.status == DD_OK ? "OK" : "incomplete",
			               account->history_error.status == DD_OK ? "OK" : "unavailable");
			if (account->quote_error.status != DD_OK || account->history_error.status != DD_OK)
			{
				code = 1;
			}
		}
		else
		{
			(void)snprintf(text, sizeof text, "%s: %" PRIu32 " rows (%s)\n", checks[i].name,
			               result->data.snapshot.count, input);
		}
		pa_out(text);
	}
	dd_free(a->alloc, result, sizeof *result);
	return code;
}

int main(int argc, char** argv)
{
	dd_string parts[64];
	uint32_t count = 0;
	bool isolated = false;
	bool check = false;
	bool account_only = false;
	for (int i = 0; i < argc && count < sizeof parts / sizeof parts[0]; ++i)
	{
		parts[count++] = dd_string_cstr(argv[i]);
		check = check || (i > 0 && strcmp(argv[i], "--check-providers") == 0);
		account_only = account_only || (i > 0 && strcmp(argv[i], "--check-account") == 0);
		if (i > 0 && (strcmp(argv[i], "--offscreen") == 0 || strcmp(argv[i], "--demo") == 0))
		{
			isolated = true;
		}
	}
	ui_agent_command_line line;
	ui_agent_command_line_parse(dd_view_string_make(parts, count), &line);
	isolated = isolated || ui_agent_command_line_wanted(&line);
	app.alloc = sys_heap_allocator();
	if (check || account_only)
	{
		dd_arena scratch;
		dd_arena_init_growable(&scratch, app.alloc, 0);
		dd_view_string args;
		if (sys_command_line(&scratch, &args) != DD_OK)
		{
			args = dd_view_string_make(parts, count);
		}
		ui_agent_command_line_parse(args, &line);
		const bool agent = ui_agent_command_line_wanted(&line);
		const dd_status status = setup_arguments(&app, args, false);
		dd_arena_free(&scratch);
		if (status != DD_OK || isolated || app.offline || app.demo || agent)
		{
			pa_err("Provider checks require an online, non-demo invocation outside agent mode.\n");
			return 2;
		}
		return check_providers(&app, account_only && !check);
	}
	const pf_config config = {.name = isolated ? dd_string_make(NULL, 0) : dd_string_cstr("AlphaExperimentsAlpaca"),
	                          .ui = &tables,
	                          .agent = &alpaca_agent,
	                          .alloc = app.alloc,
	                          .render = PF_RENDER_SOFTWARE_DEFAULT};
	const pf_app callbacks = {.ctx = &app, .start = app_start, .stop = app_stop};
	return pf_run(&config, &callbacks);
}
