/* SPDX-License-Identifier: MIT */
#ifndef PA_ALPACA_H
#define PA_ALPACA_H

#include "fg.h"

enum
{
	PA_ALPACA_INPUT = 768,
	PA_ALPACA_SYMBOL = 32,
	PA_ALPACA_ASSETS = 256,
	PA_ALPACA_WATCHLISTS = 32,
	PA_ALPACA_EQUITY_POINTS = 32,
	PA_ALPACA_CANDLES = 512,
	PA_ALPACA_ROWS = 256,
	PA_ALPACA_POINTS = 3900,
	PA_ALPACA_REPORTS = 1500,
	PA_ALPACA_CONTACT = 200
};

typedef enum pa_alpaca_mode
{
	PA_ALPACA_MARKET,
	PA_ALPACA_FILINGS,
	PA_ALPACA_ECONOMY,
	PA_ALPACA_POSITIONING,
	PA_ALPACA_ACCOUNT
} pa_alpaca_mode;

typedef enum pa_alpaca_frame
{
	PA_ALPACA_5MIN,
	PA_ALPACA_1HOUR,
	PA_ALPACA_1DAY
} pa_alpaca_frame;

typedef enum pa_alpaca_forms
{
	PA_ALPACA_ALL_FORMS,
	PA_ALPACA_REPORTS_ONLY,
	PA_ALPACA_NEWS_ONLY,
	PA_ALPACA_INSIDERS_ONLY
} pa_alpaca_forms;

typedef struct pa_alpaca_query
{
	pa_alpaca_mode mode;
	pa_alpaca_frame frame; /* MARKET's; else 1DAY */
	pa_alpaca_forms forms; /* FILINGS'; else ALL_FORMS */
	char input[PA_ALPACA_INPUT];
} pa_alpaca_query;

typedef struct pa_alpaca_credentials
{
	dd_string key;
	dd_string secret;
} pa_alpaca_credentials;

typedef struct pa_alpaca_asset
{
	char symbol[PA_ALPACA_SYMBOL];
	double quantity;
	double value, pnl; /* NaN when Alpaca has no price for the position. */
	double price, previous_close;
	bool unsupported;
} pa_alpaca_asset;

typedef struct pa_alpaca_watchlist
{
	char name[128];
	uint32_t first, count;
} pa_alpaca_watchlist;

typedef struct pa_alpaca_equity
{
	int64_t time;
	double value;
} pa_alpaca_equity;

typedef struct pa_alpaca_account
{
	uint32_t position_count, favourite_count, watchlist_count, equity_count;
	dd_error quote_error, history_error;
	char summary[160];
	pa_alpaca_asset positions[PA_ALPACA_ASSETS];
	pa_alpaca_asset favourites[PA_ALPACA_ASSETS];
	pa_alpaca_watchlist watchlists[PA_ALPACA_WATCHLISTS];
	pa_alpaca_equity equity[PA_ALPACA_EQUITY_POINTS];
} pa_alpaca_account;

typedef struct pa_alpaca_candle
{
	int64_t time;
	double open, high, low, close, volume, sma20;
} pa_alpaca_candle;

typedef struct pa_alpaca_filing
{
	int64_t date;
	int64_t accepted; /* INT64_MIN when SEC gives none */
	char form[24];
	char name[64]; /* the form in plain words */
	char accession[24];
	char document[120]; /* empty when absent or too long: the filing's index opens instead */
} pa_alpaca_filing;

typedef struct pa_alpaca_point
{
	int64_t date;
	double value;
} pa_alpaca_point;

/* One weekly report's leveraged funds, in contracts. */
typedef struct pa_alpaca_report
{
	int64_t date;
	double bought, sold, open_interest;
} pa_alpaca_report;

typedef struct pa_alpaca_snapshot
{
	uint32_t version;
	uint32_t count;
	int64_t fetched;
	uint64_t cik; /* FILINGS' company */
	pa_alpaca_query query;
	union
	{
		pa_alpaca_candle candles[PA_ALPACA_CANDLES]; /* oldest first */
		pa_alpaca_filing filings[PA_ALPACA_ROWS];    /* newest first */
		pa_alpaca_point points[PA_ALPACA_POINTS];    /* oldest first */
		pa_alpaca_report reports[PA_ALPACA_REPORTS]; /* oldest first */
	} data;
} pa_alpaca_snapshot;

dd_status pa_alpaca_query_set(pa_alpaca_query* query, pa_alpaca_mode mode, pa_alpaca_frame frame, dd_string input,
                              dd_error* err);
bool pa_alpaca_query_same(const pa_alpaca_query* a, const pa_alpaca_query* b);
bool pa_alpaca_symbol_valid(dd_string symbol);
/* What SEC asks a client to send: a name and an email address. */
bool pa_alpaca_contact_valid(dd_string contact);
/* The filing's address on www.sec.gov; false when the record cannot name one. */
bool pa_alpaca_filing_url(uint64_t cik, const pa_alpaca_filing* filing, char* out, size_t capacity);
/* Each point's percentage change from the same date a year earlier, in place; a point without one is dropped. Returns
   the count left. */
uint32_t pa_alpaca_year_change(pa_alpaca_point* points, uint32_t count);
const char* pa_alpaca_account_host(bool live);
dd_status pa_alpaca_read_account(fg_client* client, pa_alpaca_credentials keys, bool live, dd_arena* arena,
                                 pa_alpaca_account* out, dd_error* err);
dd_status pa_alpaca_read_market(fg_client* client, pa_alpaca_credentials keys, const pa_alpaca_query* query,
                                int64_t now, dd_arena* arena, pa_alpaca_snapshot* out, dd_error* err);
dd_status pa_alpaca_read_research(fg_client* client, dd_string fred_key, const pa_alpaca_query* query, int64_t now,
                                  dd_arena* arena, pa_alpaca_snapshot* out, dd_error* err);
dd_status pa_alpaca_cache_read(dd_string path, const pa_alpaca_query* query, const dd_allocator* alloc,
                               pa_alpaca_snapshot* out, dd_error* err);
dd_status pa_alpaca_cache_write(dd_string path, const pa_alpaca_snapshot* snapshot, const dd_allocator* alloc,
                                dd_error* err);

#endif
