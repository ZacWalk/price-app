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
	PA_ALPACA_ROWS = 256
};

typedef enum pa_alpaca_mode
{
	PA_ALPACA_MARKET,
	PA_ALPACA_SEC,
	PA_ALPACA_FRED,
	PA_ALPACA_CFTC,
	PA_ALPACA_FINRA,
	PA_ALPACA_ACCOUNT
} pa_alpaca_mode;

typedef enum pa_alpaca_frame
{
	PA_ALPACA_5MIN,
	PA_ALPACA_1HOUR,
	PA_ALPACA_1DAY
} pa_alpaca_frame;

typedef struct pa_alpaca_query
{
	pa_alpaca_mode mode;
	pa_alpaca_frame frame;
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
	double quantity, value, pnl;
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

typedef struct pa_alpaca_row
{
	int64_t date;
	int64_t known;
	char item[64];
	char detail[96];
} pa_alpaca_row;

typedef struct pa_alpaca_snapshot
{
	uint32_t version;
	uint32_t count;
	int64_t fetched;
	pa_alpaca_query query;
	union
	{
		pa_alpaca_candle candles[PA_ALPACA_CANDLES];
		pa_alpaca_row rows[PA_ALPACA_ROWS];
	} data;
} pa_alpaca_snapshot;

dd_status pa_alpaca_query_set(pa_alpaca_query* query, pa_alpaca_mode mode, pa_alpaca_frame frame, dd_string input,
                              dd_error* err);
bool pa_alpaca_symbol_valid(dd_string symbol);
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
