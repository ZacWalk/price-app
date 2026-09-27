/* SPDX-License-Identifier: MIT */
#include "alpaca.h"
#include "common.h"

#include "fg_os.h"
#include "fg_source_utils.h"
#include "libdesktop/platform.h"
#include "libdesktop/sys/heap.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/launch.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/log.h"
#include "libdesktop/sys/settings.h"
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
	ID_FILINGS,
	ID_ECONOMY,
	ID_POSITIONING,
	ID_ECONOMY_PICK,
	ID_POSITIONING_PICK,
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
	ID_FORMS,
	ID_FORMS_ALL,
	ID_FORMS_REPORTS,
	ID_FORMS_NEWS,
	ID_FORMS_INSIDERS,
	ID_HEADLINE,
	ID_SERIES,
	ID_TABLE,
	ID_FILINGS_TABLE,
	ID_NOTE,
	ID_MESSAGE,
	ID_MESSAGE_TITLE,
	ID_MESSAGE_TEXT,
	ID_CONTACT_ROW,
	ID_CONTACT,
	ID_CONTACT_SAVE,
	ID_RETRY,
	ID_KEY_PAGE,
	ID_FEED,
	ID_STATUS,
	ID_READOUT,
	TIMER_SMOKE,
	ID_APP_ICON,
	ID_PORTFOLIO,
	ID_ECONOMY_FIRST = 100, /* one for each economy_choices, then the next for any other series */
	ID_ECONOMY_OTHER = 108,
	ID_POSITIONING_FIRST = 120 /* one for each positioning_choices */
};

enum
{
	POST_DATA = 1,
	POST_SAVED, /* the cache's copy, while the network's is still being read */
	POST_ACCOUNT
};

/* What a failed request asks the user for. */
typedef enum job_need
{
	NEED_NOTHING,
	NEED_CONTACT,
	NEED_FRED_KEY
} job_need;

typedef enum value_kind
{
	VALUE_PLAIN,
	VALUE_PERCENT,
	VALUE_YEAR_CHANGE, /* shown as the percentage change from a year earlier */
	VALUE_INDEX,
	VALUE_THOUSANDS,
	VALUE_BILLIONS
} value_kind;

typedef struct economy_choice
{
	const char* series;
	const char* name;
	value_kind kind;
	double sample, swing; /* the demo's */
} economy_choice;

/* In the order of ID_ECONOMY_PICK's children. */
static const economy_choice economy_choices[] = {
	{"DGS10", "10-year Treasury yield", VALUE_PERCENT, 4.36, 0.3},
	{"FEDFUNDS", "Federal funds rate", VALUE_PERCENT, 3.88, 0.4},
	{"CPIAUCSL", "Inflation (CPI, change from a year earlier)", VALUE_YEAR_CHANGE, 320.0, 1.0},
	{"UNRATE", "Unemployment rate", VALUE_PERCENT, 4.3, 0.2},
	{"PAYEMS", "Jobs (nonfarm payrolls)", VALUE_THOUSANDS, 159000.0, 600.0},
	{"GDP", "GDP (annual rate)", VALUE_BILLIONS, 30500.0, 500.0},
	{"VIXCLS", "Stock volatility (VIX)", VALUE_INDEX, 17.0, 4.0},
	{"T10Y2Y", "Yield curve (10-year minus 2-year)", VALUE_PERCENT, 0.5, 0.2},
};
_Static_assert(ID_ECONOMY_OTHER == ID_ECONOMY_FIRST + sizeof economy_choices / sizeof economy_choices[0],
               "the other series follow the named ones");

/* In the order of ID_POSITIONING_PICK's children: the CFTC's contract codes. */
static const struct
{
	const char* code;
	const char* name;
} positioning_choices[] = {
	{"13874A", "S&P 500"}, {"209742", "Nasdaq-100"},           {"239742", "Russell 2000"},
	{"1170E1", "VIX"},     {"042601", "2-year Treasury note"}, {"043602", "10-year Treasury note"},
	{"099741", "euro"},    {"097741", "Japanese yen"},         {"133741", "Bitcoin"},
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

typedef struct series_line
{
	uint64_t key;
	char date[16];
	char value[24], change[24], bought[24], sold[24], open_interest[24];
} series_line;

typedef struct filing_line
{
	uint64_t key; /* its place in the snapshot + 1 */
	char date[16];
	char accepted[FG_S_TIME_TEXT];
	char form[24], name[64];
} filing_line;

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
	ui_tabs_state modes, intervals, forms;
	ui_dropdown_state economy, positioning;
	ui_box_state chart_tools, message, contact_row;
	ui_label_state input_label, feed, status, readout, headline, note, message_title, message_text;
	ui_button_state load, contact_save, retry, key_page;
	ui_check_state offline, log, sma;
	ui_edit_state input, contact;
	ui_chart_state price, series;
	ui_table_state table, filings;
	char input_text[PA_ALPACA_INPUT], undo[4096], label_text[64], feed_text[140], status_text[320], readout_text[192];
	char contact_text[PA_ALPACA_CONTACT], contact_undo[1024];
	char headline_text[256], note_text[192], title_text[96], message_text_buffer[320];
} work_view;

typedef struct job_result
{
	dd_block block;
	dd_error error;
	char env_file[PA_PATH];
	job_need need;
	bool cache_failed;
	union
	{
		pa_alpaca_account account;
		pa_alpaca_snapshot snapshot;
	} data;
	bool cached;
} job_result;

/* One kind of request: its worker reads the fields down to generation, which the UI thread leaves alone while busy. */
typedef struct job
{
	struct alpaca_app* app;
	pa_alpaca_query query;
	bool offline, live;
	char contact[PA_ALPACA_CONTACT];
	uint64_t generation;
	sys_queue queue;
	sys_task task;
	bool busy;
	bool wanted; /* another is to follow, for whatever is asked for when this one ends */
} job;

/* What one tab asks for and shows. */
typedef struct page
{
	pa_alpaca_query query;
	pa_alpaca_snapshot shown; /* nothing when its count is 0 */
	bool cached, failed, cache_failed;
	job_need need;
	int64_t loaded; /* when the network last answered; 0: not this session */
	char error[256];
} page;

typedef struct alpaca_app
{
	const dd_allocator* alloc;
	side_view side;
	work_view work;
	sys_tasks* tasks;
	job data_job, account_job;
	sys_queue* queues[2];
	sys_strand strands[2];
	pa_alpaca_mode mode;
	pa_alpaca_frame frame;
	pa_alpaca_forms forms;
	page pages[PA_ALPACA_ACCOUNT];
	pa_alpaca_query drawn; /* what the current tab last showed; mode ACCOUNT: nothing */
	char contact[PA_ALPACA_CONTACT];
	asset_line positions[PA_ALPACA_ASSETS], favourites[PA_ALPACA_ASSETS];
	pa_alpaca_watchlist watchlists[PA_ALPACA_WATCHLISTS];
	ui_section watch_sections[PA_ALPACA_WATCHLISTS];
	pa_alpaca_equity equity[PA_ALPACA_EQUITY_POINTS];
	/* The Economy or Positioning tab's: the chart's points oldest first, the table's lines newest first. */
	pa_alpaca_point points[PA_ALPACA_POINTS];
	series_line lines[PA_ALPACA_POINTS];
	filing_line filings[PA_ALPACA_ROWS];
	uint32_t position_count, favourite_count;
	uint32_t smoke_step;
	char env_path[PA_PATH], cache_path[PA_PATH];
	bool account_live, offline, demo, offscreen, accounts_loaded;
} alpaca_app;

static alpaca_app app;

/* A request in flight is work the agent waits for. */
static void alpaca_busy(void* ctx, ui_agent_list* out)
{
	const alpaca_app* a = (const alpaca_app*)ctx;
	if (a->data_job.busy || a->account_job.busy)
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
	{.kind = UI_COLUMN, .children = 14, .pad = 12, .gap = 7},
	{.kind = UI_TABS, .children = 4, .id = ID_MODES, VIEW_FIELD(work_view, modes)},
	{.kind = UI_LABEL, .id = ID_MARKET, .text = DD_STR("Market")},
	{.kind = UI_LABEL, .id = ID_FILINGS, .text = DD_STR("Filings")},
	{.kind = UI_LABEL, .id = ID_ECONOMY, .text = DD_STR("Economy")},
	{.kind = UI_LABEL, .id = ID_POSITIONING, .text = DD_STR("Positioning")},
	{.kind = UI_DROPDOWN, .id = ID_ECONOMY_PICK, .children = 9, VIEW_FIELD(work_view, economy), .flags = UI_HIDDEN,
	 .text = DD_STR("Economic series")},
	{.kind = UI_LABEL, .id = ID_ECONOMY_FIRST, .text = DD_STR("10-year Treasury yield")},
	{.kind = UI_LABEL, .id = ID_ECONOMY_FIRST + 1, .text = DD_STR("Federal funds rate")},
	{.kind = UI_LABEL, .id = ID_ECONOMY_FIRST + 2, .text = DD_STR("Inflation (CPI)")},
	{.kind = UI_LABEL, .id = ID_ECONOMY_FIRST + 3, .text = DD_STR("Unemployment rate")},
	{.kind = UI_LABEL, .id = ID_ECONOMY_FIRST + 4, .text = DD_STR("Jobs (nonfarm payrolls)")},
	{.kind = UI_LABEL, .id = ID_ECONOMY_FIRST + 5, .text = DD_STR("GDP")},
	{.kind = UI_LABEL, .id = ID_ECONOMY_FIRST + 6, .text = DD_STR("Stock volatility (VIX)")},
	{.kind = UI_LABEL, .id = ID_ECONOMY_FIRST + 7, .text = DD_STR("Yield curve (10-year minus 2-year)")},
	{.kind = UI_LABEL, .id = ID_ECONOMY_OTHER, .text = DD_STR("Other series (type its ID)")},
	{.kind = UI_ROW, .children = 5, .gap = 8, .align = UI_ALIGN_CENTRE},
	{.kind = UI_DROPDOWN, .id = ID_POSITIONING_PICK, .children = 9, VIEW_FIELD(work_view, positioning), .grow = 1,
	 .flags = UI_HIDDEN, .text = DD_STR("Futures market")},
	{.kind = UI_LABEL, .id = ID_POSITIONING_FIRST, .text = DD_STR("S&&P 500")},
	{.kind = UI_LABEL, .id = ID_POSITIONING_FIRST + 1, .text = DD_STR("Nasdaq-100")},
	{.kind = UI_LABEL, .id = ID_POSITIONING_FIRST + 2, .text = DD_STR("Russell 2000")},
	{.kind = UI_LABEL, .id = ID_POSITIONING_FIRST + 3, .text = DD_STR("VIX")},
	{.kind = UI_LABEL, .id = ID_POSITIONING_FIRST + 4, .text = DD_STR("2-year Treasury note")},
	{.kind = UI_LABEL, .id = ID_POSITIONING_FIRST + 5, .text = DD_STR("10-year Treasury note")},
	{.kind = UI_LABEL, .id = ID_POSITIONING_FIRST + 6, .text = DD_STR("Euro")},
	{.kind = UI_LABEL, .id = ID_POSITIONING_FIRST + 7, .text = DD_STR("Japanese yen")},
	{.kind = UI_LABEL, .id = ID_POSITIONING_FIRST + 8, .text = DD_STR("Bitcoin")},
	{.kind = UI_LABEL, .id = ID_INPUT_LABEL, VIEW_FIELD(work_view, input_label), TEXT_FIELD(work_view, label_text),
	 .style = UI_TEXT_STRONG, .max_width = 110, .flags = UI_WRAP},
	{.kind = UI_EDIT, .id = ID_INPUT, VIEW_FIELD(work_view, input), TEXT_FIELD(work_view, input_text),
	 .extra = offsetof(work_view, undo), .extra_capacity = sizeof(((work_view*)0)->undo), .grow = 1},
	{.kind = UI_BUTTON, .id = ID_LOAD, VIEW_FIELD(work_view, load), .text = DD_STR("Load"), .flags = UI_PRIMARY},
	{.kind = UI_CHECK, .id = ID_OFFLINE, VIEW_FIELD(work_view, offline), .text = DD_STR("Offline")},
	{.kind = UI_TABS, .id = ID_FORMS, .children = 4, VIEW_FIELD(work_view, forms), .style = UI_TABS_SEGMENTED,
	 .flags = UI_HIDDEN,
	 .text = DD_STR("Kind of filing")},
	{.kind = UI_LABEL, .id = ID_FORMS_ALL, .text = DD_STR("All")},
	{.kind = UI_LABEL, .id = ID_FORMS_REPORTS, .text = DD_STR("Reports")},
	{.kind = UI_LABEL, .id = ID_FORMS_NEWS, .text = DD_STR("News")},
	{.kind = UI_LABEL, .id = ID_FORMS_INSIDERS, .text = DD_STR("Insiders")},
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
	{.kind = UI_LABEL, .id = ID_HEADLINE, VIEW_FIELD(work_view, headline), TEXT_FIELD(work_view, headline_text),
	 .style = UI_TEXT_STRONG, .flags = UI_SELECTABLE | UI_WRAP | UI_HIDDEN},
	{.kind = UI_CHART, .id = ID_PRICE, VIEW_FIELD(work_view, price), .grow = 1,
	 .style = UI_CHART_CANDLE, .flags = UI_FOCUSABLE, .text = DD_STR("Market candles")},
	{.kind = UI_CHART, .id = ID_SERIES, VIEW_FIELD(work_view, series), .grow = 3,
	 .style = UI_CHART_LINE, .flags = UI_FOCUSABLE | UI_HIDDEN, .text = DD_STR("Values over time")},
	{.kind = UI_TABLE, .id = ID_TABLE, VIEW_FIELD(work_view, table), .grow = 2,
	 .flags = UI_HIDDEN, .text = DD_STR("Values, newest first")},
	{.kind = UI_TABLE, .id = ID_FILINGS_TABLE, VIEW_FIELD(work_view, filings), .grow = 1,
	 .flags = UI_HIDDEN, .text = DD_STR("Filings, newest first")},
	{.kind = UI_LABEL, .id = ID_NOTE, VIEW_FIELD(work_view, note), TEXT_FIELD(work_view, note_text),
	 .style = UI_TEXT_SMALL, .flags = UI_WRAP | UI_HIDDEN},
	{.kind = UI_COLUMN, .id = ID_MESSAGE, .children = 4, VIEW_FIELD(work_view, message), .grow = 1, .gap = 10,
	 .align = UI_ALIGN_CENTRE | UI_JUSTIFY_CENTRE, .flags = UI_HIDDEN},
	{.kind = UI_LABEL, .id = ID_MESSAGE_TITLE, VIEW_FIELD(work_view, message_title), TEXT_FIELD(work_view, title_text),
	 .style = UI_TEXT_HEADING},
	{.kind = UI_LABEL, .id = ID_MESSAGE_TEXT, VIEW_FIELD(work_view, message_text),
	 TEXT_FIELD(work_view, message_text_buffer), .max_width = 440, .flags = UI_WRAP | UI_SELECTABLE},
	{.kind = UI_ROW, .id = ID_CONTACT_ROW, .children = 2, VIEW_FIELD(work_view, contact_row), .max_width = 440, .gap = 8,
	 .align = UI_ALIGN_CENTRE, .flags = UI_HIDDEN},
	{.kind = UI_EDIT, .id = ID_CONTACT, VIEW_FIELD(work_view, contact), TEXT_FIELD(work_view, contact_text),
	 .extra = offsetof(work_view, contact_undo), .extra_capacity = sizeof(((work_view*)0)->contact_undo), .grow = 1,
	 .text = DD_STR("Name and contact email")},
	{.kind = UI_BUTTON, .id = ID_CONTACT_SAVE, VIEW_FIELD(work_view, contact_save), .text = DD_STR("Save and load")},
	{.kind = UI_ROW, .children = 2, .gap = 8},
	{.kind = UI_BUTTON, .id = ID_RETRY, VIEW_FIELD(work_view, retry), .text = DD_STR("Retry"), .flags = UI_HIDDEN},
	{.kind = UI_BUTTON, .id = ID_KEY_PAGE, VIEW_FIELD(work_view, key_page), .text = DD_STR("Get a free key"),
	 .flags = UI_HIDDEN},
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
static const ui_field point_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_I64, .at = offsetof(pa_alpaca_point, date)},
	{.use = UI_USE_TIME, .type = UI_TYPE_TIME, .at = offsetof(pa_alpaca_point, date)},
	{.use = UI_USE_VALUE, .type = UI_TYPE_F64, .at = offsetof(pa_alpaca_point, value), .text = DD_STR("Value"), .digits = 2},
};
#define SERIES_COLUMN(field, heading, size) \
	{.use = UI_USE_COLUMN, CHARS(series_line, field), .text = DD_STR(heading), .width = size, .flags = UI_FIELD_RIGHT}
static const ui_field economy_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(series_line, key)},
	{.use = UI_USE_COLUMN, CHARS(series_line, date), .text = DD_STR("Date"), .width = 110},
	SERIES_COLUMN(value, "Value", 130),
	SERIES_COLUMN(change, "Change", 130),
};
static const ui_field positioning_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(series_line, key)},
	{.use = UI_USE_COLUMN, CHARS(series_line, date), .text = DD_STR("Date"), .width = 100},
	SERIES_COLUMN(value, "Net", 95),
	SERIES_COLUMN(change, "Change", 95),
	SERIES_COLUMN(bought, "Long", 95),
	SERIES_COLUMN(sold, "Short", 95),
	SERIES_COLUMN(open_interest, "Open interest", 115),
};
#undef SERIES_COLUMN
static const ui_field filing_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(filing_line, key)},
	{.use = UI_USE_COLUMN, CHARS(filing_line, date), .text = DD_STR("Filed"), .width = 105},
	{.use = UI_USE_COLUMN, CHARS(filing_line, form), .text = DD_STR("Form"), .width = 90},
	{.use = UI_USE_COLUMN, CHARS(filing_line, name), .text = DD_STR("What it is"), .width = 240},
	{.use = UI_USE_COLUMN, CHARS(filing_line, accepted), .text = DD_STR("Accepted (UTC)"), .width = 175},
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

static page* current(alpaca_app* a)
{
	return &a->pages[a->mode];
}

/* A date, with its time to the minute in UTC. */
static void date_text(int64_t time, bool date_only, char out[FG_S_TIME_TEXT])
{
	memset(out, 0, FG_S_TIME_TEXT);
	if (fg_s_format_time(time, dd_slice_u8_make((uint8_t*)out, FG_S_TIME_TEXT), date_only, NULL) != DD_OK)
	{
		out[0] = '?';
		out[1] = 0;
	}
	else if (!date_only)
	{
		out[10] = ' ';
		out[16] = 0;
	}
}

static void bind_candles(alpaca_app* a)
{
	pa_alpaca_snapshot* data = &a->pages[PA_ALPACA_MARKET].shown;
	const bool average = a->work.sma.value != 0 && data->count >= 20;
	bind(&a->work.view, ID_PRICE, candle_fields, sizeof candle_fields / sizeof candle_fields[0] - (average ? 0 : 1),
	     data->data.candles, data->count, sizeof(pa_alpaca_candle));
}

static void show_readout(alpaca_app* a, uint64_t time)
{
	const pa_alpaca_snapshot* data = &a->pages[PA_ALPACA_MARKET].shown;
	if (data->count == 0)
	{
		return;
	}
	const pa_alpaca_candle* row = &data->data.candles[data->count - 1];
	for (uint32_t i = 0; time != 0 && i < data->count; ++i)
	{
		if ((uint64_t)data->data.candles[i].time == time)
		{
			row = &data->data.candles[i];
			break;
		}
	}
	char date[FG_S_TIME_TEXT];
	char text[192];
	date_text(row->time, false, date);
	(void)snprintf(text, sizeof text, "%s  O %.6g  H %.6g  L %.6g  C %.6g  Vol %.6g", date, row->open, row->high,
	               row->low, row->close, row->volume);
	label(&a->work.view, ID_READOUT, text);
}

/* A whole number with its thousands separated. */
static void grouped(double value, bool sign, char out[24])
{
	char digits[24];
	const int n = snprintf(digits, sizeof digits, "%.0f", fabs(value));
	if (n < 0 || n > 15)
	{
		(void)snprintf(out, 24, sign ? "%+.6g" : "%.6g", value);
		return;
	}
	size_t at = 0;
	if (value <= -0.5 || sign)
	{
		out[at++] = value <= -0.5 ? '-' : '+';
	}
	for (int i = 0; i < n; ++i)
	{
		if (i > 0 && (n - i) % 3 == 0)
		{
			out[at++] = ',';
		}
		out[at++] = digits[i];
	}
	out[at] = 0;
}

static void value_text(value_kind kind, double value, bool change, char out[24])
{
	switch (kind)
	{
	case VALUE_PLAIN: (void)snprintf(out, 24, change ? "%+.8g" : "%.8g", value); break;
	case VALUE_PERCENT: (void)snprintf(out, 24, change ? "%+.2f" : "%.2f%%", value); break;
	case VALUE_YEAR_CHANGE: (void)snprintf(out, 24, change ? "%+.1f" : "%.1f%%", value); break;
	case VALUE_INDEX: (void)snprintf(out, 24, change ? "%+.2f" : "%.2f", value); break;
	case VALUE_THOUSANDS:
	case VALUE_BILLIONS: grouped(value, change, out); break;
	}
}

static const economy_choice* economy_find(const char* series)
{
	for (size_t i = 0; i < sizeof economy_choices / sizeof economy_choices[0]; ++i)
	{
		if (strcmp(series, economy_choices[i].series) == 0)
		{
			return &economy_choices[i];
		}
	}
	return NULL;
}

static uint32_t positioning_find(const char* code)
{
	for (uint32_t i = 0; i < sizeof positioning_choices / sizeof positioning_choices[0]; ++i)
	{
		if (strcmp(code, positioning_choices[i].code) == 0)
		{
			return i;
		}
	}
	return 0;
}

/* What moved since the observation before, as ", up 0.04 points from 2026-05-28". */
static void movement(const char* change, const char* unit, const char* from, char* out, size_t capacity)
{
	if (strpbrk(change, "123456789") == NULL)
	{
		(void)snprintf(out, capacity, ", unchanged from %s", from);
	}
	else
	{
		(void)snprintf(out, capacity, ", %s %s%s from %s", change[0] == '-' ? "down" : "up", change + 1, unit, from);
	}
}

/* The Economy or Positioning tab's chart, table and headline; returns the number of observations. */
static uint32_t show_series(alpaca_app* a, const pa_alpaca_snapshot* data, bool reset)
{
	const bool economy = data->query.mode == PA_ALPACA_ECONOMY;
	const economy_choice* const choice = economy ? economy_find(data->query.input) : NULL;
	const value_kind kind = !economy ? VALUE_THOUSANDS : (choice != NULL ? choice->kind : VALUE_PLAIN);
	uint32_t count = data->count;
	for (uint32_t i = 0; i < count; ++i)
	{
		const pa_alpaca_report* report = &data->data.reports[i];
		a->points[i] = economy ? data->data.points[i] : (pa_alpaca_point){report->date, report->bought - report->sold};
	}
	if (kind == VALUE_YEAR_CHANGE)
	{
		count = pa_alpaca_year_change(a->points, count);
	}
	for (uint32_t i = 0; i < count; ++i)
	{
		pa_alpaca_point* point = &a->points[i];
		series_line* line = &a->lines[count - i - 1];
		memset(line, 0, sizeof *line);
		line->key = i + 1u;
		char date[FG_S_TIME_TEXT];
		date_text(point->date, true, date);
		(void)snprintf(line->date, sizeof line->date, "%.15s", date);
		value_text(kind, point->value, false, line->value);
		if (i > 0)
		{
			value_text(kind, point->value - a->points[i - 1].value, true, line->change);
		}
		if (!economy)
		{
			const pa_alpaca_report* report = &data->data.reports[i];
			grouped(report->bought, false, line->bought);
			grouped(report->sold, false, line->sold);
			grouped(report->open_interest, false, line->open_interest);
		}
		/* Noon, so the chart's local time names the same day. */
		point->date += 43200;
	}
	if (count == 0)
	{
		return 0;
	}
	ui_view* const view = &a->work.view;
	if (reset)
	{
		a->work.series.x_first = 0;
		a->work.series.x_last = 0;
		a->work.series.hot = 0;
	}
	bind(view, ID_SERIES, point_fields, sizeof point_fields / sizeof point_fields[0], a->points, count,
	     sizeof a->points[0]);
	bind(view, ID_TABLE, economy ? economy_fields : positioning_fields,
	     economy ? sizeof economy_fields / sizeof economy_fields[0]
	             : sizeof positioning_fields / sizeof positioning_fields[0],
	     a->lines, count, sizeof a->lines[0]);
	const series_line* const last = &a->lines[0];
	static const char* const value_units[] = {"", "", "", "", " thousand", " billion"};
	static const char* const change_units[] = {"", " points", " points", "", " thousand", " billion"};
	char moved[96] = "";
	char text[256];
	if (economy)
	{
		if (count > 1)
		{
			movement(last->change, change_units[kind], a->lines[1].date, moved, sizeof moved);
		}
		(void)snprintf(text, sizeof text, "%.80s: %s%s%s (%s)%s", choice != NULL ? choice->name : data->query.input,
		               kind == VALUE_BILLIONS ? "$" : "", last->value, value_units[kind], last->date, moved);
	}
	else
	{
		const char* const market = positioning_choices[positioning_find(data->query.input)].name;
		const bool sold_more = last->value[0] == '-';
		if (count > 1)
		{
			(void)snprintf(moved, sizeof moved, " (%s since %s)", last->change, a->lines[1].date);
		}
		(void)snprintf(text, sizeof text, "Hedge funds were net %s %s %s futures contracts on %s%s",
		               sold_more ? "short" : "long", last->value + (sold_more ? 1 : 0), market, last->date, moved);
	}
	label(view, ID_HEADLINE, text);
	label(view, ID_NOTE,
	      economy
	          ? "From FRED. These are today's revised values, not those first published, so do not backtest on them."
	          : "CFTC Traders in Financial Futures: leveraged funds, futures only. Counted on a Tuesday, normally "
	            "published that Friday.");
	return count;
}

static void show_filings(alpaca_app* a, const pa_alpaca_snapshot* data)
{
	for (uint32_t i = 0; i < data->count; ++i)
	{
		const pa_alpaca_filing* filing = &data->data.filings[i];
		filing_line* row = &a->filings[i];
		memset(row, 0, sizeof *row);
		row->key = i + 1u;
		char date[FG_S_TIME_TEXT];
		date_text(filing->date, true, date);
		(void)snprintf(row->date, sizeof row->date, "%.15s", date);
		if (filing->accepted != INT64_MIN)
		{
			date_text(filing->accepted, false, row->accepted);
		}
		memcpy(row->form, filing->form, sizeof row->form);
		memcpy(row->name, filing->name, sizeof row->name);
	}
	bind(&a->work.view, ID_FILINGS_TABLE, filing_fields, sizeof filing_fields / sizeof filing_fields[0], a->filings,
	     data->count, sizeof a->filings[0]);
	char text[256];
	(void)snprintf(text, sizeof text, "%.40s: latest is %s (%s), filed %s", data->query.input, a->filings[0].name,
	               a->filings[0].form, a->filings[0].date);
	label(&a->work.view, ID_HEADLINE, text);
	label(&a->work.view, ID_NOTE, "Double-click a filing to open it in your browser.");
}

static void show_candles(alpaca_app* a, const pa_alpaca_snapshot* data, bool reset)
{
	if (reset)
	{
		ui_chart_state* chart = &a->work.price;
		const uint32_t count = data->count;
		chart->x_first = count > 120 ? (double)data->data.candles[count - 120].time : 0;
		chart->x_last = count > 120 ? (double)data->data.candles[count - 1].time : 0;
		chart->hot = 0;
	}
	bind_candles(a);
	show_readout(a, 0);
}

/* Whether the page's own request is running or about to. */
static bool page_loading(const alpaca_app* a, const page* p)
{
	return a->data_job.wanted || (a->data_job.busy && pa_alpaca_query_same(&a->data_job.query, &p->query));
}

static void show_status(alpaca_app* a, const page* p)
{
	static const char* const units[] = {"candles", "filings", "observations", "weekly reports"};
	char date[FG_S_TIME_TEXT];
	char text[320];
	date_text(p->shown.fetched, false, date);
	if (p->shown.count == 0)
	{
		(void)snprintf(text, sizeof text, "%s", page_loading(a, p) ? "Loading..." : "Nothing loaded.");
	}
	else if (page_loading(a, p))
	{
		(void)snprintf(text, sizeof text, "Showing data from %s UTC. Refreshing...", date);
	}
	else if (p->failed)
	{
		(void)snprintf(text, sizeof text, "Showing data from %s UTC. %.220s", date, p->error);
	}
	else
	{
		(void)snprintf(text, sizeof text, "%s %s UTC | %" PRIu32 " %s%s",
		               a->demo ? "Demo" : (p->cached ? "Saved" : "Updated"), date, p->shown.count, units[p->query.mode],
		               p->cache_failed ? " | Could not save a copy for offline use" : "");
	}
	label(&a->work.view, ID_STATUS, text);
}

/* Whether the page must ask for SEC's contact. Offline needs none, so saved filings show. */
static bool asks_contact(const alpaca_app* a, const page* p)
{
	return p->need == NEED_CONTACT && !a->offline;
}

/* What stands in for the data: that it is loading, or why it is missing and what to do. */
static void show_message(alpaca_app* a, const page* p, bool shown)
{
	ui_view* const view = &a->work.view;
	const bool waiting = page_loading(a, p);
	const bool contact = shown && !waiting && asks_contact(a, p);
	ui_show(view, ID_MESSAGE, shown);
	ui_show(view, ID_CONTACT_ROW, contact);
	ui_show(view, ID_RETRY, shown && !waiting && !contact);
	ui_show(view, ID_KEY_PAGE, shown && !waiting && p->need == NEED_FRED_KEY);
	if (!shown)
	{
		return;
	}
	label(view, ID_MESSAGE_TITLE,
	      waiting                    ? "Loading..."
	      : contact                  ? "SEC asks who is calling"
	      : p->need == NEED_FRED_KEY ? "One free key needed"
	                                 : "Nothing to show");
	char text[320];
	if (waiting)
	{
		text[0] = 0;
	}
	else if (contact)
	{
		(void)snprintf(text, sizeof text,
		               "%.120s%sSEC requires a name and contact email from every program that reads its filings. Enter "
		               "yours once: it stays on this computer and goes only to SEC.",
		               p->error, p->error[0] != 0 ? " " : "");
	}
	else
	{
		(void)snprintf(text, sizeof text, "%s", p->error[0] != 0 ? p->error : "There is not enough history to show.");
	}
	label(view, ID_MESSAGE_TEXT, text);
}

/* Draw the current tab from what its page holds. */
static void show_page(alpaca_app* a)
{
	ui_view* const view = &a->work.view;
	const page* p = current(a);
	const pa_alpaca_mode mode = a->mode;
	const bool market = mode == PA_ALPACA_MARKET;
	const bool filings = mode == PA_ALPACA_FILINGS;
	uint32_t count = asks_contact(a, p) ? 0 : p->shown.count;
	const bool reset = !pa_alpaca_query_same(&a->drawn, &p->query);
	if (count != 0 && market)
	{
		show_candles(a, &p->shown, reset);
	}
	else if (count != 0 && filings)
	{
		show_filings(a, &p->shown);
	}
	else if (count != 0)
	{
		count = show_series(a, &p->shown, reset);
	}
	a->drawn = count != 0 ? p->query : (pa_alpaca_query){.mode = PA_ALPACA_ACCOUNT};
	const bool data = count != 0;
	if (!data || !market)
	{
		ui_unbind(view, ID_PRICE);
		label(view, ID_READOUT, "");
	}
	if (!data || !filings)
	{
		ui_unbind(view, ID_FILINGS_TABLE);
	}
	if (!data || market || filings)
	{
		ui_unbind(view, ID_SERIES);
		ui_unbind(view, ID_TABLE);
	}
	if (market)
	{
		char feed[140];
		(void)snprintf(feed, sizeof feed, "%.31s | %s", p->query.input,
		               strchr(p->query.input, '/') != NULL ? "Alpaca US crypto" : "IEX equities | raw");
		label(view, ID_FEED, feed);
	}
	ui_show(view, ID_INTERVALS, market);
	ui_show(view, ID_READOUT, market && data);
	ui_show(view, ID_PRICE, market && data);
	ui_show(view, ID_FORMS, filings);
	ui_show(view, ID_FILINGS_TABLE, filings && data);
	ui_show(view, ID_ECONOMY_PICK, mode == PA_ALPACA_ECONOMY);
	ui_show(view, ID_POSITIONING_PICK, mode == PA_ALPACA_POSITIONING);
	ui_show(view, ID_INPUT_LABEL, mode != PA_ALPACA_POSITIONING);
	ui_show(view, ID_INPUT, mode != PA_ALPACA_POSITIONING);
	ui_show(view, ID_SERIES, !market && !filings && data);
	ui_show(view, ID_TABLE, !market && !filings && data);
	ui_show(view, ID_HEADLINE, !market && data);
	ui_show(view, ID_NOTE, !market && data);
	show_message(a, p, !data);
	show_status(a, p);
}

static void asset_row(asset_line* row, uint32_t index, const pa_alpaca_asset* asset, bool position)
{
	*row = (asset_line){.key = index + 1u,
	                    .unsupported = asset->unsupported,
	                    .value = "-",
	                    .pnl = "-",
	                    .price = "-",
	                    .change = "-"};
	memcpy(row->symbol, asset->symbol, sizeof row->symbol);
	if (position)
	{
		(void)snprintf(row->quantity, sizeof row->quantity, "%.8g", asset->quantity);
		if (isfinite(asset->value))
		{
			(void)snprintf(row->value, sizeof row->value, fabs(asset->value) < 1e9 ? "%.2f" : "%.5g", asset->value);
		}
		if (isfinite(asset->pnl))
		{
			(void)snprintf(row->pnl, sizeof row->pnl, fabs(asset->pnl) < 1e9 ? "%+.2f" : "%+.5g", asset->pnl);
		}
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
	else if (query->mode == PA_ALPACA_FILINGS)
	{
		static const struct
		{
			int32_t days;
			const char *form, *name;
			bool forms[4]; /* by pa_alpaca_forms */
		} filings[] = {
			{0, "4", "Insider trade", {true, false, false, true}},
			{4, "8-K", "News: a material event", {true, false, true, false}},
			{24, "10-Q", "Quarterly report", {true, true, false, false}},
			{25, "8-K", "News: a material event", {true, false, true, false}},
			{88, "DEF 14A", "Proxy statement: votes and pay", {true, false, false, false}},
			{160, "10-K", "Annual report", {true, true, false, false}},
		};
		data->cik = 1;
		for (size_t i = 0; i < sizeof filings / sizeof filings[0]; ++i)
		{
			if (filings[i].forms[query->forms])
			{
				pa_alpaca_filing* row = &data->data.filings[data->count++];
				row->date = INT64_C(1780012800) - filings[i].days * INT64_C(86400);
				row->accepted = row->date + 75600;
				(void)snprintf(row->form, sizeof row->form, "%s", filings[i].form);
				(void)snprintf(row->name, sizeof row->name, "%s", filings[i].name);
				(void)snprintf(row->accession, sizeof row->accession, "0000000000-26-%06u", (unsigned)(6 - i));
			}
		}
	}
	else if (query->mode == PA_ALPACA_ECONOMY)
	{
		const economy_choice* choice = economy_find(query->input);
		const double sample = choice != NULL ? choice->sample : 100.0;
		const double swing = choice != NULL ? choice->swing : 5.0;
		/* A change from a year earlier needs a second year, and every day of it. */
		const bool yearly = choice != NULL && choice->kind == VALUE_YEAR_CHANGE;
		data->count = yearly ? 730 : 261;
		int64_t day = INT64_C(1780012800) / 86400; /* a Friday */
		for (uint32_t i = data->count; i-- > 0; --day)
		{
			while (!yearly && (day + 4) % 7 % 6 == 0)
			{
				--day;
			}
			const double back = (double)(data->count - 1 - i);
			const double wave = swing * (sin(back * 0.045) + 0.25 * sin(back * 0.61));
			data->data.points[i] = (pa_alpaca_point){day * 86400, sample + wave - (yearly ? back * 0.024 : 0.0)};
		}
	}
	else
	{
		data->count = 104;
		for (uint32_t i = 0; i < data->count; ++i)
		{
			const double back = (double)(data->count - 1 - i);
			const double sold = 410000.0 + floor(60000.0 * sin(back * 0.09));
			const double bought = 140000.0 + floor(25000.0 * cos(back * 0.17));
			data->data.reports[i] = (pa_alpaca_report){INT64_C(1779753600) - (int64_t)back * 604800, bought, sold,
			                                           2100000.0 + floor(90000.0 * sin(back * 0.05))};
		}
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

/* SEC is told who is asking: .env's SEC_USER_AGENT, or else the contact the Filings tab saved. */
static dd_status fetch_online(const alpaca_app* a, const job* j, int64_t now, job_result* result)
{
	const pa_alpaca_mode mode = j->query.mode;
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
	fg_env env = {0};
	if (mode != PA_ALPACA_POSITIONING)
	{
		status = load_env(a, &secrets, &arena, &env, result->env_file, err);
		if (mode == PA_ALPACA_FILINGS && status != DD_OK)
		{
			env = (fg_env){0};
			*err = (dd_error){0};
			status = DD_OK;
		}
		else if (status == DD_NOT_FOUND && a->env_path[0] != 0)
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
	}
	if (status == DD_OK && (mode == PA_ALPACA_ACCOUNT || mode == PA_ALPACA_MARKET))
	{
		status = env_key(&env, "ALPACA_API_KEY", &keys.key, err);
		if (status == DD_OK)
		{
			status = env_key(&env, "ALPACA_API_SECRET", &keys.secret, err);
		}
	}
	bool own_contact = false;
	if (status == DD_OK && mode == PA_ALPACA_FILINGS)
	{
		own_contact = fg_env_get(&env, dd_string_cstr("SEC_USER_AGENT"), &config.user_agent, NULL) != DD_OK ||
		              config.user_agent.len == 0;
		if (own_contact)
		{
			config.user_agent = dd_string_cstr(j->contact);
		}
		if (config.user_agent.len == 0)
		{
			result->need = NEED_CONTACT;
			status = pa_fail(err, DD_NOT_FOUND, "");
		}
	}
	if (status == DD_OK && mode == PA_ALPACA_ECONOMY &&
	    (fg_env_get(&env, dd_string_cstr("FRED_API_KEY"), &fred_key, NULL) != DD_OK || fred_key.len == 0))
	{
		result->need = NEED_FRED_KEY;
		status = pa_fail(err, DD_NOT_FOUND,
		                 "Economic data comes from FRED, which needs a free API key. Get one, add a line "
		                 "FRED_API_KEY=your-key to .env, then choose Retry.");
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
	if (status == DD_OK)
	{
		if (mode == PA_ALPACA_ACCOUNT)
		{
			status = pa_alpaca_read_account(client, keys, j->live, &arena, &result->data.account, err);
		}
		else if (mode == PA_ALPACA_MARKET)
		{
			status = pa_alpaca_read_market(client, keys, &j->query, now, &arena, &result->data.snapshot, err);
		}
		else
		{
			status = pa_alpaca_read_research(client, fred_key, &j->query, now, &arena, &result->data.snapshot, err);
			if (mode == PA_ALPACA_FILINGS && status == DD_REFUSED && fg_client_http_status(client) == 403)
			{
				result->need = own_contact ? NEED_CONTACT : NEED_NOTHING;
				status = pa_fail(err, status,
				                 own_contact ? "SEC refused the saved contact."
				                             : "SEC refused the request. Check SEC_USER_AGENT in .env: it should be "
				                               "your name and contact email.");
			}
		}
	}
	fg_client_destroy(client, a->alloc);
	fg_os_transport_close(&transport, a->alloc);
	dd_arena_free(&arena);
	dd_arena_free(&secrets);
	return status;
}

static int64_t unix_now(void)
{
	return sys_utc_now() / INT64_C(10000000) - INT64_C(11644473600);
}

static job_result* new_result(const alpaca_app* a)
{
	job_result* result = dd_alloc(a->alloc, sizeof *result);
	if (result != NULL)
	{
		memset(result, 0, sizeof *result);
		result->block = (dd_block){.magic = 0x414c5041, .version = 1, .size = sizeof *result};
	}
	return result;
}

/* Hands the result to the view, or frees it. */
static bool post_result(alpaca_app* a, uint64_t token, uint64_t generation, job_result* result)
{
	const dd_status posted = pf_post_block(&a->work.view, token, generation, &result->block);
	if (posted != DD_OK)
	{
		dd_block_free(&result->block, a->alloc);
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("alpaca refresh delivery"), dd_status_name(posted));
	}
	return posted == DD_OK;
}

/* Saved data is posted at once, then what the network answers. */
static void run_job(void* ctx, dd_view_u8 payload)
{
	(void)payload;
	const job* j = ctx;
	alpaca_app* a = j->app;
	const bool account = j->query.mode == PA_ALPACA_ACCOUNT;
	const dd_string path = dd_string_cstr(a->cache_path);
	job_result* result = new_result(a);
	if (result != NULL && a->demo)
	{
		demo_result(&j->query, result);
	}
	else if (result != NULL)
	{
		dd_status status = DD_OK;
		if (!account)
		{
			status = pa_alpaca_cache_read(path, &j->query, a->alloc, &result->data.snapshot, &result->error);
			result->cached = status == DD_OK;
			result->error.status = status;
			if (!j->offline)
			{
				if (result->cached)
				{
					(void)post_result(a, POST_SAVED, j->generation, result);
				}
				else
				{
					dd_block_free(&result->block, a->alloc);
				}
				result = new_result(a);
			}
		}
		if (result != NULL && !j->offline)
		{
			status = fetch_online(a, j, unix_now(), result);
			result->error.status = status;
			if (status == DD_OK && !account)
			{
				result->cache_failed = pa_alpaca_cache_write(path, &result->data.snapshot, a->alloc, NULL) != DD_OK;
			}
		}
	}
	const uint64_t token = account ? POST_ACCOUNT : POST_DATA;
	if (result != NULL && post_result(a, token, j->generation, result))
	{
		return;
	}
	/* No result to hand over, or it was refused: the view must still hear the request end, or it stays busy. */
	const dd_status posted = pf_post(&a->work.view, token, j->generation, dd_view_of(NULL, 0));
	if (posted != DD_OK)
	{
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("alpaca refresh delivery"), dd_status_name(posted));
	}
}

static bool start_job(alpaca_app* a, job* j, const pa_alpaca_query* query)
{
	j->app = a;
	j->query = *query;
	j->offline = a->offline && !a->demo;
	j->live = a->account_live;
	memcpy(j->contact, a->contact, sizeof j->contact);
	j->generation = a->work.view.generation;
	j->wanted = false;
	j->busy = sys_queue_post(&j->queue, run_job, j, dd_view_of(NULL, 0)) == DD_OK;
	return j->busy;
}

static void start_account(alpaca_app* a)
{
	job* j = &a->account_job;
	if (a->offline && !a->demo)
	{
		return;
	}
	if (j->busy)
	{
		j->wanted = j->live != a->account_live;
		label(&a->side.view, ID_ACCOUNT_STATE, "Reading Alpaca account...");
		return;
	}
	static const pa_alpaca_query query = {.mode = PA_ALPACA_ACCOUNT};
	label(&a->side.view, ID_ACCOUNT_STATE,
	      start_job(a, j, &query) ? "Reading Alpaca account..." : "Could not start the request.");
}

static void start_data(alpaca_app* a)
{
	page* p = current(a);
	if (!start_job(a, &a->data_job, &p->query))
	{
		p->failed = true;
		(void)snprintf(p->error, sizeof p->error, "Could not start the request.");
	}
}

/* Show the current tab, and refresh it unless its data is recent; force asks regardless. */
static void load_page(alpaca_app* a, bool force)
{
	page* p = current(a);
	job* j = &a->data_job;
	const bool offline = a->offline && !a->demo;
	const int64_t age = unix_now() - p->loaded;
	const bool recent = p->loaded != 0 && age >= 0 && age < (a->mode == PA_ALPACA_MARKET ? 60 : 600);
	j->wanted = false;
	if (p->shown.count == 0 || (!offline && (force || !recent)))
	{
		p->failed = false;
		p->need = NEED_NOTHING;
		p->error[0] = 0;
		if (!j->busy)
		{
			start_data(a);
		}
		else if (!pa_alpaca_query_same(&j->query, &p->query) || j->offline != offline ||
		         strcmp(j->contact, a->contact) != 0)
		{
			j->wanted = true;
		}
	}
	show_page(a);
}

/* What a tab asks for next. An equity's symbol is also the Filings tab's ticker. */
static dd_status set_query(alpaca_app* a, pa_alpaca_mode mode, dd_string input, dd_error* err)
{
	pa_alpaca_query query;
	const dd_status status = pa_alpaca_query_set(&query, mode, a->frame, pa_trim(input), err);
	if (status != DD_OK)
	{
		return status;
	}
	if (mode == PA_ALPACA_FILINGS)
	{
		query.forms = a->forms;
	}
	page* p = &a->pages[mode];
	if (!pa_alpaca_query_same(&query, &p->query))
	{
		p->query = query;
		p->shown.count = 0;
		p->loaded = 0;
		p->failed = false;
		p->need = NEED_NOTHING;
		p->error[0] = 0;
	}
	if (mode == PA_ALPACA_MARKET && strchr(query.input, '/') == NULL)
	{
		return set_query(a, PA_ALPACA_FILINGS, dd_string_cstr(query.input), err);
	}
	return DD_OK;
}

/* The edit and the lists say what the current tab asks for. */
static void show_query(alpaca_app* a)
{
	const page* p = current(a);
	label(&a->work.view, ID_INPUT, p->query.input);
	if (a->mode == PA_ALPACA_ECONOMY)
	{
		const economy_choice* choice = economy_find(p->query.input);
		a->work.economy.value = choice == NULL ? (uint32_t)ID_ECONOMY_OTHER
		                                       : (uint32_t)ID_ECONOMY_FIRST + (uint32_t)(choice - economy_choices);
		ui_update(&a->work.view, ID_ECONOMY_PICK);
	}
	if (a->mode == PA_ALPACA_POSITIONING)
	{
		a->work.positioning.value = (uint32_t)ID_POSITIONING_FIRST + positioning_find(p->query.input);
		ui_update(&a->work.view, ID_POSITIONING_PICK);
	}
}

static void choose(alpaca_app* a, dd_string input, bool force)
{
	dd_error err = {0};
	if (set_query(a, a->mode, input, &err) != DD_OK)
	{
		label(&a->work.view, ID_STATUS, err.text);
		return;
	}
	show_query(a);
	load_page(a, force);
}

static void load_typed(alpaca_app* a)
{
	choose(a, dd_string_cstr(a->mode == PA_ALPACA_POSITIONING ? current(a)->query.input : a->work.input_text), true);
}

static void set_mode(alpaca_app* a, pa_alpaca_mode next)
{
	static const char* const labels[] = {"Symbol", "Ticker", "Series ID", ""};
	a->mode = next;
	a->work.modes.selected = (uint32_t)ID_MARKET + (uint32_t)next;
	ui_update(&a->work.view, ID_MODES);
	label(&a->work.view, ID_INPUT_LABEL, labels[next]);
	show_query(a);
	load_page(a, false);
}

static void save_contact(alpaca_app* a)
{
	const dd_string contact = pa_trim(dd_string_cstr(a->work.contact_text));
	if (!pa_alpaca_contact_valid(contact))
	{
		label(&a->work.view, ID_STATUS, "Enter a name and an email address, such as: Jane Smith jane@example.com");
		return;
	}
	(void)pa_copy(a->contact, sizeof a->contact, contact);
	if (!a->demo)
	{
		(void)sys_settings_set_text(pf_settings(), dd_string_cstr("sec"), dd_string_cstr("contact"), contact);
	}
	load_page(a, true);
}

/* A sample has no page of its own, and nothing a test does reaches the browser. */
static void open_url(alpaca_app* a, dd_string url)
{
	dd_error err = {0};
	if (a->demo)
	{
		label(&a->work.view, ID_STATUS, "The demo opens nothing in the browser.");
	}
	else if (sys_open_url(url, &err) != DD_OK)
	{
		label(&a->work.view, ID_STATUS, "Could not open the browser.");
	}
}

static void open_filing(alpaca_app* a, uint64_t key)
{
	const pa_alpaca_snapshot* data = &a->pages[PA_ALPACA_FILINGS].shown;
	if (key == 0 || key > data->count)
	{
		return;
	}
	char url[320];
	if (!pa_alpaca_filing_url(data->cik, &data->data.filings[key - 1], url, sizeof url))
	{
		label(&a->work.view, ID_STATUS, "This filing has no address to open.");
		return;
	}
	open_url(a, dd_string_cstr(url));
}

static const job_result* posted_result(const alpaca_app* a, const ui_posted* posted)
{
	const dd_block* block = posted->generation == a->work.view.generation
	                            ? dd_block_check(posted->payload, 0x414c5041, 1)
	                            : NULL;
	return block != NULL && block->size == sizeof(job_result) ? (const job_result*)block : NULL;
}

static void account_done(alpaca_app* a, const ui_posted* posted)
{
	job* j = &a->account_job;
	const job_result* result = posted_result(a, posted);
	j->busy = false;
	if (posted->generation != a->work.view.generation)
	{
		return;
	}
	if (j->wanted)
	{
		j->wanted = false;
		start_account(a);
	}
	if (j->live != a->account_live || j->busy)
	{
		return;
	}
	if (result == NULL)
	{
		label(&a->side.view, ID_ACCOUNT_STATE, "Could not allocate the request result.");
		return;
	}
	if (!a->demo)
	{
		show_env_file(a, result->env_file[0] != 0 ? result->env_file : "no file selected");
	}
	if (result->error.status == DD_OK)
	{
		show_account(a, &result->data.account);
	}
	else
	{
		char status[256];
		(void)snprintf(status, sizeof status, "%s%.205s", a->accounts_loaded ? "Refresh failed; previous data. " : "",
		               result->error.text[0] ? result->error.text : "Could not read account.");
		label(&a->side.view, ID_ACCOUNT_STATE, status);
	}
}

/* A page takes only the answer to what it asks for now; one overtaken by another choice is dropped. */
static void data_done(alpaca_app* a, const ui_posted* posted)
{
	job* j = &a->data_job;
	const bool saved = posted->token == POST_SAVED;
	const job_result* result = posted_result(a, posted);
	j->busy = saved;
	if (posted->generation != a->work.view.generation)
	{
		return;
	}
	page* p = &a->pages[j->query.mode];
	if (pa_alpaca_query_same(&p->query, &j->query))
	{
		if (result == NULL)
		{
			p->failed = true;
			(void)snprintf(p->error, sizeof p->error, "Could not allocate the request result.");
		}
		else if (saved)
		{
			if (p->shown.count == 0)
			{
				p->shown = result->data.snapshot;
				p->cached = true;
			}
		}
		else if (result->error.status == DD_OK)
		{
			p->shown = result->data.snapshot;
			p->cached = result->cached;
			p->cache_failed = result->cache_failed;
			p->loaded = j->offline ? 0 : unix_now();
		}
		else
		{
			p->failed = true;
			p->need = result->need;
			const char* reason = result->error.text;
			if (j->offline)
			{
				reason = "There is no saved copy of this. Turn off Offline to load it.";
			}
			else if (reason[0] == 0 && result->need != NEED_CONTACT)
			{
				reason = "The request failed. Try again.";
			}
			(void)snprintf(p->error, sizeof p->error, "%.250s", reason);
		}
	}
	if (!a->demo && result != NULL && result->env_file[0] != 0)
	{
		show_env_file(a, result->env_file);
	}
	if (!saved && j->wanted)
	{
		start_data(a);
	}
	show_page(a);
}

static void controls(alpaca_app* a)
{
	const bool account = !a->offline || a->demo;
	ui_enable(&a->side.view, ID_ACCOUNT_MODE, account);
	ui_enable(&a->side.view, ID_REFRESH_ACCOUNT, account);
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

/* The symbol's chart, or its filings when those are what is being read. */
static void show_asset(alpaca_app* a, const char* symbol)
{
	dd_error err = {0};
	if (set_query(a, PA_ALPACA_MARKET, dd_string_cstr(symbol), &err) != DD_OK)
	{
		label(&a->work.view, ID_STATUS, err.text);
		return;
	}
	set_mode(a, a->mode == PA_ALPACA_FILINGS && strchr(symbol, '/') == NULL ? PA_ALPACA_FILINGS : PA_ALPACA_MARKET);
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
		start_account(a);
		return UI_DONE;
	}
	if ((!a->offline || a->demo) && e->type == UI_EV_SELECT && e->id == ID_ACCOUNT_MODE &&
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
			start_account(a);
		}
		return UI_DONE;
	}
	if (e->type == UI_EV_SELECT || e->type == UI_EV_OPEN)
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
				show_asset(a, asset->symbol);
			}
			return UI_DONE;
		}
	}
	return UI_DEFAULT;
}

/* The offscreen demo's next step, once its requests have ended; returns what went wrong. */
static const char* smoke_step(alpaca_app* a)
{
	const work_view* const work = &a->work;
	const side_view* const side = &a->side;
	const float width = work->view.bounds.width;
	const ld_rectf icon = side->app_icon.control.bounds;
	const ld_rectf account = side->account_mode.control.bounds;
	const ld_rectf refresh = side->refresh.control.bounds;
	const ld_rectf offline = work->offline.control.bounds;
	const ld_rectf pick = a->mode == PA_ALPACA_POSITIONING ? work->positioning.control.bounds
	                                                       : work->input.control.bounds;
	if (account.width < 120 || refresh.width <= 0 || refresh.x + refresh.width > side->view.bounds.width ||
	    pick.width <= 0 || work->load.control.bounds.width <= 0 || offline.width <= 0 ||
	    offline.x + offline.width > width || work->status.control.bounds.height <= 0)
	{
		return "clipped the account or research controls";
	}
	if (side->app_icon.texture.generation == 0 || fabsf(icon.width - 72.0f) > 0.01f ||
	    fabsf(icon.height - 72.0f) > 0.01f || icon.x + icon.width > account.x)
	{
		return "failed to display its 72-DIP icon left of the account selector";
	}
	if (a->smoke_step == 7)
	{
		const ld_rectf contact = work->contact.control.bounds;
		const ld_rectf save = work->contact_save.control.bounds;
		if (contact.width < 100 || save.width <= 0 || contact.x < 0 || save.x + save.width > width ||
		    save.y + save.height > work->status.control.bounds.y || work->filings.items.binding.count != 0)
		{
			return "clipped the panel that asks for SEC's contact";
		}
		a->offline = true;
		show_page(a);
		if (work->filings.items.binding.count == 0)
		{
			return "hid saved filings offline behind the panel that asks for SEC's contact";
		}
		puts("Alpaca demo painted 4 modes, the contact panel, 2 positions, 2 watchlists and an equity chart.");
		pf_quit(0);
		return NULL;
	}
	pf_window_info info;
	const ui_binding* const favourites = &side->favourites.items.binding;
	if (pf_window_get(WIN_MAIN, &info) != DD_OK || info.frames == 0 || a->position_count != 2 ||
	    a->favourite_count != 4 || side->positions.items.binding.count != 2 || favourites->count != 4 ||
	    favourites->section_count != 2 || favourites->sections[1].first != 3 || side->equity.binding.count != 22 ||
	    side->equity.control.bounds.height <= 0.0f || a->positions[0].trend <= 0 || a->positions[1].trend >= 0 ||
	    a->favourites[2].trend != 0 || !pa_eq(dd_string_cstr(a->favourites[1].price), "478.31"))
	{
		return "failed to bind or paint its account";
	}
	static const uint32_t rows[] = {240, 6, 261, 104};
	const uint32_t bound = a->mode == PA_ALPACA_MARKET    ? work->price.binding.count
	                       : a->mode == PA_ALPACA_FILINGS ? work->filings.items.binding.count
	                                                      : work->table.items.binding.count;
	if (bound != rows[a->mode] || (a->mode >= PA_ALPACA_ECONOMY && work->series.binding.count != bound))
	{
		return "failed to bind or paint its data";
	}
	switch (a->smoke_step++)
	{
	case 0:
	{
		if (pf_window_set_size(WIN_MAIN, (ld_size){740, 560}) != DD_OK)
		{
			return "could not resize its window";
		}
		const bool live = !a->account_live;
		const uint32_t target = live ? ID_ACCOUNT_LIVE : ID_ACCOUNT_PAPER;
		const ui_event select = {.type = UI_EV_SELECT, .id = ID_ACCOUNT_MODE, .in.value = target};
		(void)side_heard(a, &a->side.view, &select, NULL);
		if (a->account_live != live || a->accounts_loaded || a->position_count != 0 || a->favourite_count != 0 ||
		    !a->account_job.busy || side->account_mode.selected != target || side->positions.items.binding.count != 0 ||
		    favourites->count != 0 || favourites->section_count != 0 || side->equity.binding.count != 0)
		{
			return "failed to switch accounts without showing the previous portfolio";
		}
		break;
	}
	case 1:
	{
		const ui_action select = {.kind = UI_DO_SELECT,
		                          .via = UI_VIA_TEST,
		                          .view = side->view.index,
		                          .id = ID_FAVOURITES,
		                          .key = 4};
		if (ui_window_act(pf_window_ui(WIN_MAIN), &select) != DD_OK)
		{
			return "could not select a ticker from a watchlist";
		}
		break;
	}
	case 2:
		if (strcmp(a->pages[PA_ALPACA_MARKET].shown.query.input, "BTC/USD") != 0)
		{
			return "failed to chart the ticker selected from a watchlist";
		}
		/* The second choice comes while the first is loading, and must win. */
		set_mode(a, PA_ALPACA_FILINGS);
		set_mode(a, PA_ALPACA_ECONOMY);
		break;
	case 3:
		if (a->mode != PA_ALPACA_ECONOMY)
		{
			return "lost a tab chosen while another was loading";
		}
		set_mode(a, PA_ALPACA_FILINGS);
		break;
	case 4: set_mode(a, PA_ALPACA_POSITIONING); break;
	case 5: set_mode(a, PA_ALPACA_FILINGS); break;
	default:
		current(a)->need = NEED_CONTACT;
		show_page(a);
		break;
	}
	return NULL;
}

static uint32_t work_heard(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)reply;
	alpaca_app* a = ctx;
	if (e->type == UI_EV_POSTED && (e->in.posted.token == POST_DATA || e->in.posted.token == POST_SAVED))
	{
		data_done(a, &e->in.posted);
		return UI_DONE;
	}
	if (e->type == UI_EV_POSTED && e->in.posted.token == POST_ACCOUNT)
	{
		account_done(a, &e->in.posted);
		return UI_DONE;
	}
	if (e->type == UI_EV_PRESS)
	{
		switch (e->id)
		{
		case ID_LOAD: load_typed(a); return UI_DONE;
		case ID_RETRY: load_page(a, true); return UI_DONE;
		case ID_CONTACT_SAVE: save_contact(a); return UI_DONE;
		case ID_KEY_PAGE:
			open_url(a, dd_string_cstr("https://fred.stlouisfed.org/docs/api/api_key.html"));
			return UI_DONE;
		default: break;
		}
	}
	if (e->type == UI_EV_COMMIT && e->via == UI_VIA_KEY)
	{
		if (e->id == ID_INPUT && strcmp(a->work.input_text, current(a)->query.input) != 0)
		{
			load_typed(a);
			return UI_DONE;
		}
		if (e->id == ID_CONTACT && a->work.contact_text[0] != 0)
		{
			save_contact(a);
			return UI_DONE;
		}
	}
	if (e->type == UI_EV_OPEN && e->id == ID_FILINGS_TABLE)
	{
		open_filing(a, e->item);
		return UI_DONE;
	}
	if (e->type == UI_EV_SELECT)
	{
		const uint32_t value = (uint32_t)e->in.value;
		if (e->id == ID_MODES && value >= ID_MARKET && value <= ID_POSITIONING)
		{
			set_mode(a, (pa_alpaca_mode)(value - ID_MARKET));
			return UI_DONE;
		}
		if (e->id == ID_FRAMES && value >= ID_5MIN && value <= ID_1DAY)
		{
			a->frame = (pa_alpaca_frame)(value - ID_5MIN);
			choose(a, dd_string_cstr(current(a)->query.input), false);
			return UI_DONE;
		}
		if (e->id == ID_FORMS && value >= ID_FORMS_ALL && value <= ID_FORMS_INSIDERS)
		{
			a->forms = (pa_alpaca_forms)(value - ID_FORMS_ALL);
			choose(a, dd_string_cstr(current(a)->query.input), false);
			return UI_DONE;
		}
		if (e->id == ID_ECONOMY_PICK && value >= ID_ECONOMY_FIRST && value < ID_ECONOMY_OTHER)
		{
			choose(a, dd_string_cstr(economy_choices[value - ID_ECONOMY_FIRST].series), false);
			return UI_DONE;
		}
		if (e->id == ID_ECONOMY_PICK && value == ID_ECONOMY_OTHER)
		{
			label(view, ID_INPUT, "");
			ui_focus(view, ID_INPUT);
			return UI_DONE;
		}
		if (e->id == ID_POSITIONING_PICK && value >= ID_POSITIONING_FIRST &&
		    value < ID_POSITIONING_FIRST + sizeof positioning_choices / sizeof positioning_choices[0])
		{
			choose(a, dd_string_cstr(positioning_choices[value - ID_POSITIONING_FIRST].code), false);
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
		if (e->id == ID_OFFLINE)
		{
			a->offline = e->in.value != 0;
			controls(a);
			show_env_file(a, a->demo || a->offline ? "not read" : "not checked");
			label(&a->side.view, ID_ACCOUNT_STATE,
			      a->offline ? "Offline: account refresh disabled." : "Select Refresh account.");
			load_page(a, true);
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
	if (e->type == UI_EV_TIMER && e->id == TIMER_SMOKE)
	{
		if (!a->data_job.busy && !a->account_job.busy)
		{
			const char* const wrong = smoke_step(a);
			if (wrong != NULL)
			{
				fprintf(stderr, "Alpaca demo %s.\n", wrong);
				pf_quit(1);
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
	static const char* const inputs[] = {"AAPL", "AAPL", "DGS10", "13874A"};
	for (uint32_t i = 0; i < PA_ALPACA_ACCOUNT; ++i)
	{
		const dd_status status = pa_alpaca_query_set(&a->pages[i].query, (pa_alpaca_mode)i, a->frame,
		                                             dd_string_cstr(inputs[i]), NULL);
		if (status != DD_OK)
		{
			return status;
		}
	}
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
			if (i + 1 == args.len || args.p[i + 1].len == 0 || (env && args.p[i + 1].len >= sizeof a->env_path))
			{
				fputs("Alpaca viewer: --env and --symbol require a value.\n", stderr);
				return DD_INVALID_ARGUMENT;
			}
			const dd_string value = args.p[++i];
			dd_error err = {0};
			if (env)
			{
				(void)pa_copy(a->env_path, sizeof a->env_path, value);
			}
			else if (set_query(a, PA_ALPACA_MARKET, value, &err) != DD_OK)
			{
				fprintf(stderr, "Alpaca viewer: --symbol: %s\n", err.text);
				return DD_INVALID_ARGUMENT;
			}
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
		if (!pa_join(a->cache_path, path, "market-research-v2.cdb"))
		{
			return DD_LIMIT;
		}
		size_t needed = 0;
		dd_string contact = {0};
		const dd_status found = sys_settings_get_text(pf_settings(), dd_string_cstr("sec"), dd_string_cstr("contact"),
		                                              dd_slice_u8_make((uint8_t*)path, sizeof path), &contact, &needed);
		if (found == DD_OK && pa_alpaca_contact_valid(contact))
		{
			(void)pa_copy(a->contact, sizeof a->contact, contact);
		}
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
	a->work.forms.selected = ID_FORMS_ALL;
	a->work.economy.value = ID_ECONOMY_FIRST;
	a->work.positioning.value = ID_POSITIONING_FIRST;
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
	a->work.series.minimap = 1;
	a->drawn.mode = PA_ALPACA_ACCOUNT;
	const sys_tasks_config task_config = {.threads = 2, .max_strands = 2};
	dd_error err;
	status = sys_tasks_create(&task_config, a->alloc, &a->tasks, &err);
	if (status == DD_OK)
	{
		job* const jobs[] = {&a->data_job, &a->account_job};
		const sys_strand_options options = {.priority = SYS_PRIORITY_NORMAL};
		for (uint32_t i = 0; status == DD_OK && i < 2; ++i)
		{
			sys_queue_init(&jobs[i]->queue, a->tasks, (sys_task_slice){&jobs[i]->task, 1});
			a->queues[i] = &jobs[i]->queue;
			status = sys_strand_start(a->tasks, (sys_queue_list){&a->queues[i], 1}, &options, &a->strands[i]);
		}
	}
	if (status != DD_OK)
	{
		sys_tasks_destroy(a->tasks, a->alloc);
		a->tasks = NULL;
		return status;
	}
	show_account_mode(a);
	show_env_file(a, a->demo || a->offline ? "not read" : "searching");
	controls(a);
	if (a->offline && !a->demo)
	{
		label(&a->side.view, ID_ACCOUNT_STATE, "Offline: account data is not cached.");
	}
	start_account(a);
	set_mode(a, PA_ALPACA_MARKET);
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
		{PA_ALPACA_ACCOUNT, "Alpaca account", ""}, {PA_ALPACA_MARKET, "Alpaca market data", NULL},
		{PA_ALPACA_FILINGS, "SEC", "BE"},          {PA_ALPACA_ECONOMY, "FRED", "DGS10"},
		{PA_ALPACA_POSITIONING, "CFTC", "13874A"},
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
	job* const j = &a->data_job;
	j->live = a->account_live;
	const size_t count = account_only ? 1 : sizeof checks / sizeof checks[0];
	for (size_t i = 0; i < count; ++i)
	{
		memset(result, 0, sizeof *result);
		dd_status status = DD_OK;
		const char* input = checks[i].input != NULL ? checks[i].input : a->pages[PA_ALPACA_MARKET].query.input;
		if (checks[i].mode == PA_ALPACA_ACCOUNT)
		{
			j->query.mode = PA_ALPACA_ACCOUNT;
		}
		else
		{
			status = pa_alpaca_query_set(&j->query, checks[i].mode, PA_ALPACA_1DAY, dd_string_cstr(input),
			                             &result->error);
		}
		if (status == DD_OK)
		{
			status = fetch_online(a, j, unix_now(), result);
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
			               result->need == NEED_CONTACT ? "this check needs SEC_USER_AGENT in .env"
			                                            : result->error.text);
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
