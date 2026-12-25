/* SPDX-License-Identifier: MIT */
#include "alpaca.h"
#include "common.h"

#include "candledb.h"
#include "candledb_os.h"
#include "fg_os.h"
#include "fg_sec.h"
#include "fg_source_utils.h"
#include "fg_sources.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

enum
{
	SNAPSHOT_VERSION = 1,
	SECONDS_PER_DAY = 86400,
	QUOTE_BATCH = 32
};
_Static_assert(sizeof(pa_alpaca_snapshot) <= CDB_MAX_VALUE, "one complete cache entry must fit in one record");

static const fg_json* field(const fg_json* value, const char* name)
{
	return fg_json_get(value, dd_string_cstr(name));
}

static size_t copy_text(char* out, size_t cap, dd_string text)
{
	if (text.len >= cap)
	{
		text.len = cap - 1;
		while (text.len > 0 && ((uint8_t)text.p[text.len] & 0xc0u) == 0x80u)
		{
			--text.len;
		}
	}
	if (text.len != 0)
	{
		memcpy(out, text.p, text.len);
	}
	out[text.len] = 0;
	return text.len;
}

bool pa_alpaca_symbol_valid(dd_string symbol)
{
	if (symbol.len == 0 || symbol.len >= PA_ALPACA_SYMBOL)
	{
		return false;
	}
	bool has_slash = false;
	for (size_t i = 0; i < symbol.len; ++i)
	{
		const uint8_t c = symbol.p[i];
		if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
		      (i > 0 && i + 1 < symbol.len && (c == '.' || c == '-' || c == '/'))))
		{
			return false;
		}
		if (c == '/')
		{
			if (has_slash)
			{
				return false;
			}
			has_slash = true;
		}
	}
	return true;
}

dd_status pa_alpaca_query_set(pa_alpaca_query* query, pa_alpaca_mode mode, pa_alpaca_frame frame, dd_string input,
                              dd_error* err)
{
	if ((uint32_t)mode >= PA_ALPACA_ACCOUNT || (uint32_t)frame > PA_ALPACA_1DAY || input.len == 0 ||
	    input.len >= sizeof query->input || !fg_utf8_valid(input, true))
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "Enter a symbol, series ID or data source for this view.");
	}
	memset(query, 0, sizeof *query);
	query->mode = mode;
	query->frame = mode == PA_ALPACA_MARKET ? frame : PA_ALPACA_1DAY;
	copy_text(query->input, sizeof query->input, input);
	if (mode == PA_ALPACA_MARKET || mode == PA_ALPACA_SEC || mode == PA_ALPACA_FRED)
	{
		for (size_t i = 0; i < input.len; ++i)
		{
			if (query->input[i] >= 'a' && query->input[i] <= 'z')
			{
				query->input[i] = (char)(query->input[i] - 'a' + 'A');
			}
		}
	}
	if (mode == PA_ALPACA_MARKET && !pa_alpaca_symbol_valid(dd_string_cstr(query->input)))
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "Invalid Alpaca symbol (use BTC/USD for crypto, for example).");
	}
	return DD_OK;
}

static dd_status get_json(fg_client* client, dd_string url, pa_alpaca_credentials keys, const char* route,
                          dd_arena* arena, fg_json** out, dd_error* err)
{
	if (keys.key.len == 0 || keys.secret.len == 0)
	{
		return pa_fail(err, DD_NOT_FOUND, "Set ALPACA_API_KEY and ALPACA_API_SECRET in the local .env file.");
	}
	const fg_header headers[] = {
		{DD_STR("APCA-API-KEY-ID"), keys.key},
		{DD_STR("APCA-API-SECRET-KEY"), keys.secret},
		{DD_STR("Accept"), DD_STR("application/json")},
	};
	fg_response response = {0};
	const dd_status status = fg_get(client, url, (fg_header_list){headers, sizeof headers / sizeof headers[0]}, arena,
	                                &response, err);
	if (status != DD_OK)
	{
		const char* const request = route != NULL ? route : "market data";
		const int32_t http = response.http_status;
		char message[192];
		if (status == DD_REFUSED && http >= 100 && http <= 599)
		{
			const char* hint = "";
			if (http == 401 || http == 403)
			{
				hint = route != NULL
				           ? " Check that the keys match Paper or Live."
				           : (http == 403 ? " Check API keys and access to this data feed." : " Check the API keys.");
			}
			(void)snprintf(message, sizeof message, "Alpaca %s: HTTP %" PRId32 ".%s", request, http, hint);
		}
		else
		{
			const dd_string why = dd_status_name(status);
			(void)snprintf(message, sizeof message, "Alpaca %s: %.*s%s.", request, (int)why.len, (const char*)why.p,
			               status == DD_IO || status == DD_REFUSED ? " (check network or TLS)" : "");
		}
		return pa_fail(err, status, message);
	}
	return fg_json_parse(dd_string_make(response.body.p, response.body.len), arena, out, err);
}

const char* pa_alpaca_account_host(bool live)
{
	return live ? "api.alpaca.markets" : "paper-api.alpaca.markets";
}

static dd_status account_get(fg_client* client, pa_alpaca_credentials keys, bool live, const char* route,
                             dd_arena* arena, fg_json** out, dd_error* err)
{
	char url[160];
	const int n = snprintf(url, sizeof url, "https://%s/v2/%s", pa_alpaca_account_host(live), route);
	if (n < 0 || (size_t)n >= sizeof url)
	{
		return pa_fail(err, DD_LIMIT, "Alpaca account request is too long.");
	}
	return get_json(client, dd_string_cstr(url), keys,
	                strncmp(route, "watchlists/", sizeof "watchlists/" - 1) == 0 ? "watchlist details" : route, arena,
	                out, err);
}

static bool watch_id(dd_string id)
{
	if (id.len != 36)
	{
		return false;
	}
	for (size_t i = 0; i < id.len; ++i)
	{
		const uint8_t c = id.p[i];
		if (i == 8 || i == 13 || i == 18 || i == 23)
		{
			if (c != '-')
			{
				return false;
			}
		}
		else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
		{
			return false;
		}
	}
	return true;
}

static void asset_symbol(pa_alpaca_asset* item, const fg_json* row, dd_string symbol)
{
	copy_text(item->symbol, sizeof item->symbol, symbol);
	const dd_string kind = fg_json_string(field(row, "asset_class"));
	if (!fg_s_equal(kind, "crypto"))
	{
		item->unsupported = kind.len != 0 && !fg_s_equal(kind, "us_equity");
		return;
	}
	if (memchr(symbol.p, '/', symbol.len) != NULL)
	{
		return;
	}
	static const char* const quotes[] = {"USDC", "USDT", "USD", "BTC", "ETH"};
	for (size_t i = 0; symbol.len + 1 < sizeof item->symbol && i < sizeof quotes / sizeof quotes[0]; ++i)
	{
		const size_t len = strlen(quotes[i]);
		if (symbol.len > len && memcmp(symbol.p + symbol.len - len, quotes[i], len) == 0)
		{
			const size_t base = symbol.len - len;
			memmove(item->symbol + base + 1, item->symbol + base, len + 1);
			item->symbol[base] = '/';
			return;
		}
	}
	item->unsupported = true;
}

static dd_status account_assets(const fg_json* array, pa_alpaca_asset* assets, uint32_t* count, bool positions,
                                dd_error* err)
{
	if (fg_json_type(array) != FG_JSON_ARRAY)
	{
		return pa_fail(err, DD_MALFORMED, "Alpaca returned an invalid asset list.");
	}
	if (fg_json_size(array) > PA_ALPACA_ASSETS - *count)
	{
		return pa_fail(err, DD_LIMIT, "Alpaca asset list exceeds the viewer's limit.");
	}
	for (size_t i = 0; i < fg_json_size(array); ++i)
	{
		const fg_json* row = fg_json_at(array, i);
		const dd_string symbol = fg_json_string(field(row, "symbol"));
		if (!pa_alpaca_symbol_valid(symbol))
		{
			return pa_fail(err, DD_MALFORMED, "Alpaca returned an invalid asset symbol.");
		}
		pa_alpaca_asset* item = &assets[*count];
		asset_symbol(item, row, symbol);
		if (positions && (fg_s_decimal(fg_json_string(field(row, "qty")), &item->quantity, NULL) != DD_OK ||
		                  fg_s_decimal(fg_json_string(field(row, "market_value")), &item->value, NULL) != DD_OK ||
		                  fg_s_decimal(fg_json_string(field(row, "unrealized_pl")), &item->pnl, NULL) != DD_OK))
		{
			return pa_fail(err, DD_MALFORMED, "Alpaca returned an invalid position.");
		}
		++*count;
	}
	return DD_OK;
}

static double positive_price(const fg_json* object, const char* key)
{
	double price;
	return fg_s_double(field(object, key), &price, NULL) == DD_OK && price > 0.0 ? price : 0.0;
}

static dd_status quote_batch(fg_client* client, pa_alpaca_credentials keys, bool crypto, pa_alpaca_asset** batch,
                             uint32_t count, dd_arena* arena, dd_error* err)
{
	uint8_t text[128 + QUOTE_BATCH * (PA_ALPACA_SYMBOL + 2)];
	const char* prefix = crypto ? "https://data.alpaca.markets/v1beta3/crypto/us/snapshots?symbols="
	                            : "https://data.alpaca.markets/v2/stocks/snapshots?feed=iex&symbols=";
	dd_memory_file url;
	dd_memory_file_fixed(&url, dd_slice_u8_make(text, sizeof text), strlen(prefix));
	memcpy(text, prefix, url.len);
	for (uint32_t i = 0; i < count; ++i)
	{
		if (i != 0)
		{
			text[url.len++] = ',';
		}
		if (fg_url_encode(dd_string_cstr(batch[i]->symbol), &url, NULL) != DD_OK)
		{
			return pa_fail(err, DD_LIMIT, "Cannot build the Alpaca snapshot query.");
		}
	}
	const dd_arena_mark mark = dd_arena_save(arena);
	fg_json* json = NULL;
	dd_status status = get_json(client, dd_string_make(text, url.len), keys, NULL, arena, &json, err);
	if (status == DD_OK)
	{
		const fg_json* snapshots = crypto ? field(json, "snapshots") : json;
		if (fg_json_type(snapshots) != FG_JSON_OBJECT)
		{
			status = pa_fail(err, DD_MALFORMED, "Alpaca returned invalid market snapshots.");
		}
		else
		{
			for (uint32_t i = 0; i < count; ++i)
			{
				pa_alpaca_asset* asset = batch[i];
				const fg_json* snapshot = field(snapshots, asset->symbol);
				const fg_json* quote = field(snapshot, "latestQuote");
				const double bid = positive_price(quote, "bp"), ask = positive_price(quote, "ap");
				asset->price = bid > 0.0 && ask >= bid ? bid + (ask - bid) * 0.5
				                                       : positive_price(field(snapshot, "latestTrade"), "p");
				asset->previous_close = positive_price(field(snapshot, "prevDailyBar"), "c");
			}
		}
	}
	dd_arena_restore(arena, mark);
	return status;
}

static void read_quotes(fg_client* client, pa_alpaca_credentials keys, dd_arena* arena, pa_alpaca_account* out)
{
	pa_alpaca_asset* assets[2 * PA_ALPACA_ASSETS];
	pa_alpaca_asset* unique[2 * PA_ALPACA_ASSETS];
	uint32_t slots[2 * PA_ALPACA_ASSETS], unique_count = 0;
	const uint32_t count = out->position_count + out->favourite_count;
	for (uint32_t i = 0; i < count; ++i)
	{
		pa_alpaca_asset* asset = i < out->position_count ? &out->positions[i]
		                                                 : &out->favourites[i - out->position_count];
		assets[i] = asset;
		slots[i] = UINT32_MAX;
		if (asset->unsupported)
		{
			continue;
		}
		uint32_t j = 0;
		while (j < unique_count && strcmp(unique[j]->symbol, asset->symbol) != 0)
		{
			++j;
		}
		if (j == unique_count)
		{
			unique[unique_count++] = asset;
		}
		slots[i] = j;
	}
	for (uint32_t feed = 0; feed < 2; ++feed)
	{
		const bool crypto = feed != 0;
		uint32_t i = 0;
		while (i < unique_count)
		{
			pa_alpaca_asset* batch[QUOTE_BATCH];
			uint32_t n = 0;
			for (; i < unique_count && n < QUOTE_BATCH; ++i)
			{
				if ((strchr(unique[i]->symbol, '/') != NULL) == crypto)
				{
					batch[n++] = unique[i];
				}
			}
			if (n != 0)
			{
				dd_error error = {0};
				const dd_status status = quote_batch(client, keys, crypto, batch, n, arena, &error);
				if (status != DD_OK && out->quote_error.status == DD_OK)
				{
					out->quote_error = error;
					out->quote_error.status = status;
				}
			}
		}
	}
	for (uint32_t i = 0; i < count; ++i)
	{
		if (slots[i] != UINT32_MAX)
		{
			assets[i]->price = unique[slots[i]]->price;
			assets[i]->previous_close = unique[slots[i]]->previous_close;
		}
		/* An unsupported asset is never quoted, by design: its dash is not a failed quote. */
		if (!assets[i]->unsupported && assets[i]->price == 0.0 && out->quote_error.status == DD_OK)
		{
			(void)pa_fail(&out->quote_error, DD_NOT_FOUND, "Some portfolio prices were not available from Alpaca.");
		}
	}
}

static dd_status read_equity(fg_client* client, pa_alpaca_credentials keys, bool live, dd_arena* arena,
                             pa_alpaca_account* out, dd_error* err)
{
	fg_json* json = NULL;
	const dd_status status = account_get(client, keys, live, "account/portfolio/history?period=30D&timeframe=1D", arena,
	                                     &json, err);
	if (status != DD_OK)
	{
		return status;
	}
	const fg_json* times = field(json, "timestamp");
	const fg_json* equity = field(json, "equity");
	const size_t n = fg_json_size(times);
	if (fg_json_type(times) != FG_JSON_ARRAY || fg_json_type(equity) != FG_JSON_ARRAY || n != fg_json_size(equity) ||
	    n > PA_ALPACA_EQUITY_POINTS)
	{
		return pa_fail(err, DD_MALFORMED, "Alpaca returned invalid equity history.");
	}
	uint32_t count = 0;
	int64_t previous = 0;
	for (size_t i = 0; i < n; ++i)
	{
		int64_t time;
		const fg_json* value = fg_json_at(equity, i);
		if (fg_json_i64(fg_json_at(times, i), &time, NULL) != DD_OK || time <= previous)
		{
			return pa_fail(err, DD_MALFORMED, "Alpaca returned invalid equity history dates.");
		}
		previous = time;
		if (fg_json_type(value) != FG_JSON_NULL)
		{
			double amount;
			if (fg_s_double(value, &amount, NULL) != DD_OK)
			{
				return pa_fail(err, DD_MALFORMED, "Alpaca returned an invalid equity value.");
			}
			out->equity[count++] = (pa_alpaca_equity){time, amount};
		}
	}
	out->equity_count = count;
	return count < 2 ? pa_fail(err, DD_NOT_FOUND, "Not enough daily equity history yet.") : DD_OK;
}

dd_status pa_alpaca_read_account(fg_client* client, pa_alpaca_credentials keys, bool live, dd_arena* arena,
                                 pa_alpaca_account* out, dd_error* err)
{
	const dd_arena_mark mark = dd_arena_save(arena);
	fg_json* json = NULL;
	memset(out, 0, sizeof *out);
	dd_status status = account_get(client, keys, live, "account", arena, &json, err);
	if (status == DD_OK)
	{
		char equity[32], currency[12], cash[32], buying[32];
		copy_text(equity, sizeof equity, fg_json_string(field(json, "equity")));
		copy_text(currency, sizeof currency, fg_json_string(field(json, "currency")));
		copy_text(cash, sizeof cash, fg_json_string(field(json, "cash")));
		copy_text(buying, sizeof buying, fg_json_string(field(json, "buying_power")));
		if (equity[0] == 0 || currency[0] == 0 || cash[0] == 0 || buying[0] == 0)
		{
			status = pa_fail(err, DD_MALFORMED, "Alpaca returned an incomplete account summary.");
		}
		else
		{
			(void)snprintf(out->summary, sizeof out->summary, "%s | Equity %s | Cash %s | Buying power %s", currency,
			               equity, cash, buying);
			status = account_get(client, keys, live, "positions", arena, &json, err);
		}
	}
	if (status == DD_OK)
	{
		status = account_assets(json, out->positions, &out->position_count, true, err);
	}
	dd_arena_restore(arena, mark);
	if (status == DD_OK)
	{
		status = account_get(client, keys, live, "watchlists", arena, &json, err);
	}
	if (status == DD_OK && fg_json_type(json) != FG_JSON_ARRAY)
	{
		status = pa_fail(err, DD_MALFORMED, "Alpaca returned an invalid watchlist index.");
	}
	if (status == DD_OK && fg_json_size(json) > PA_ALPACA_WATCHLISTS)
	{
		status = pa_fail(err, DD_LIMIT, "Alpaca returned more than 32 watchlists.");
	}
	for (size_t i = 0; status == DD_OK && i < fg_json_size(json); ++i)
	{
		const fg_json* list = fg_json_at(json, i);
		const dd_string id = fg_json_string(field(list, "id"));
		const dd_string name = fg_json_string(field(list, "name"));
		const fg_json* assets = field(list, "assets");
		if (!watch_id(id) || name.len == 0 || !fg_utf8_valid(name, true))
		{
			status = pa_fail(err, DD_MALFORMED, "Alpaca returned an invalid watchlist.");
			break;
		}
		const dd_arena_mark page = dd_arena_save(arena);
		if (assets == NULL || fg_json_type(assets) == FG_JSON_NULL)
		{
			char route[64];
			fg_json* detail = NULL;
			(void)snprintf(route, sizeof route, "watchlists/%.*s", (int)id.len, (const char*)id.p);
			status = account_get(client, keys, live, route, arena, &detail, err);
			assets = field(detail, "assets");
		}
		if (status == DD_OK)
		{
			pa_alpaca_watchlist* group = &out->watchlists[out->watchlist_count++];
			copy_text(group->name, sizeof group->name, name);
			group->first = out->favourite_count;
			status = account_assets(assets, out->favourites, &out->favourite_count, false, err);
			group->count = out->favourite_count - group->first;
		}
		dd_arena_restore(arena, page);
	}
	dd_arena_restore(arena, mark);
	if (status == DD_OK)
	{
		out->history_error.status = read_equity(client, keys, live, arena, out, &out->history_error);
		dd_arena_restore(arena, mark);
		read_quotes(client, keys, arena, out);
	}
	return status;
}

static void snapshot_init(pa_alpaca_snapshot* out, const pa_alpaca_query* query, int64_t now)
{
	memset(out, 0, sizeof *out);
	out->version = SNAPSHOT_VERSION;
	out->query = *query;
	out->fetched = now;
}

static bool candle_valid(const pa_alpaca_candle* row)
{
	return row->time > 0 && isfinite(row->open) && isfinite(row->high) && isfinite(row->low) && isfinite(row->close) &&
	       isfinite(row->volume) && row->low > 0.0 && row->volume >= 0.0 && row->low <= row->open &&
	       row->open <= row->high && row->low <= row->close && row->close <= row->high;
}

static dd_status bars_page(const fg_json* bars, pa_alpaca_snapshot* out, dd_error* err)
{
	if (fg_json_type(bars) != FG_JSON_ARRAY)
	{
		return pa_fail(err, DD_MALFORMED, "Alpaca returned an invalid candle array.");
	}
	for (size_t i = 0; i < fg_json_size(bars) && out->count < PA_ALPACA_CANDLES; ++i)
	{
		const fg_json* obj = fg_json_at(bars, i);
		pa_alpaca_candle* row = &out->data.candles[out->count];
		uint32_t nanos = 0;
		if (fg_s_timestamp(fg_json_string(field(obj, "t")), &row->time, &nanos, NULL) != DD_OK || nanos != 0 ||
		    fg_json_double(field(obj, "o"), &row->open, NULL) != DD_OK ||
		    fg_json_double(field(obj, "h"), &row->high, NULL) != DD_OK ||
		    fg_json_double(field(obj, "l"), &row->low, NULL) != DD_OK ||
		    fg_json_double(field(obj, "c"), &row->close, NULL) != DD_OK ||
		    fg_json_double(field(obj, "v"), &row->volume, NULL) != DD_OK || !candle_valid(row) ||
		    (out->count > 0 && row->time >= out->data.candles[out->count - 1].time))
		{
			return pa_fail(err, DD_MALFORMED, "Alpaca returned an invalid or unordered candle.");
		}
		++out->count;
	}
	return DD_OK;
}

static dd_status read_market_page(fg_client* client, pa_alpaca_credentials keys, const char* base, char token[256],
                                  dd_arena* arena, pa_alpaca_snapshot* out, dd_error* err)
{
	const dd_arena_mark mark = dd_arena_save(arena);
	dd_memory_file url;
	dd_memory_file_growable(&url, arena);
	dd_status status = fg_response_append(&url, dd_string_bytes(dd_string_cstr(base)), 2048, err);
	if (status == DD_OK && token[0] != 0)
	{
		status = fg_response_append(&url, dd_string_bytes(dd_string_cstr("&page_token=")), 2048, err);
		if (status == DD_OK)
		{
			status = fg_url_encode(dd_string_cstr(token), &url, err);
		}
	}
	fg_json* json = NULL;
	if (status == DD_OK)
	{
		status = get_json(client, dd_string_make(url.p, url.len), keys, NULL, arena, &json, err);
	}
	if (status == DD_OK)
	{
		const fg_json* mapping = field(json, "bars");
		const fg_json* bars = field(mapping, out->query.input);
		if (fg_json_type(json) != FG_JSON_OBJECT ||
		    (fg_json_type(mapping) != FG_JSON_OBJECT && fg_json_type(mapping) != FG_JSON_NULL) || mapping == NULL)
		{
			status = pa_fail(err, DD_MALFORMED, "Alpaca returned an invalid candle response.");
		}
		else if (bars != NULL)
		{
			status = bars_page(bars, out, err);
		}
		const fg_json* next = field(json, "next_page_token");
		const dd_string text = fg_json_string(next);
		if (status == DD_OK && next != NULL && fg_json_type(next) != FG_JSON_NULL &&
		    (fg_json_type(next) != FG_JSON_STRING || text.len == 0 || text.len >= 256 || fg_s_equal(text, token) ||
		     !fg_utf8_valid(text, true)))
		{
			status = pa_fail(err, DD_MALFORMED, "Alpaca returned an invalid candle page token.");
		}
		copy_text(token, 256, text);
	}
	dd_arena_restore(arena, mark);
	return status;
}

dd_status pa_alpaca_read_market(fg_client* client, pa_alpaca_credentials keys, const pa_alpaca_query* query,
                                int64_t now, dd_arena* arena, pa_alpaca_snapshot* out, dd_error* err)
{
	static const char* const frames[] = {"5Min", "1Hour", "1Day"};
	static const int64_t days[] = {14, 120, 1096};
	if (query->mode != PA_ALPACA_MARKET || (uint32_t)query->frame > PA_ALPACA_1DAY ||
	    !pa_alpaca_symbol_valid(dd_string_cstr(query->input)) || now < days[query->frame] * SECONDS_PER_DAY)
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "Invalid Alpaca candle request.");
	}
	const char* slash = strchr(query->input, '/');
	char symbol[PA_ALPACA_SYMBOL + 2];
	if (slash != NULL)
	{
		(void)snprintf(symbol, sizeof symbol, "%.*s%%2F%s", (int)(slash - query->input), query->input, slash + 1);
	}
	else
	{
		copy_text(symbol, sizeof symbol, dd_string_cstr(query->input));
	}
	char start[FG_S_TIME_TEXT] = "";
	dd_status status = fg_s_format_time(now - days[query->frame] * SECONDS_PER_DAY,
	                                    dd_slice_u8_make((uint8_t*)start, sizeof start), true, err);
	char url[320], token[256] = "";
	const char* route = slash == NULL ? "v2/stocks/bars" : "v1beta3/crypto/us/bars";
	const int n = snprintf(url, sizeof url,
	                       "https://data.alpaca.markets/%s?symbols=%s&timeframe=%s&start=%s&limit=%d&sort=desc%s",
	                       route, symbol, frames[query->frame], start, PA_ALPACA_CANDLES,
	                       slash == NULL ? "&feed=iex&adjustment=raw" : "");
	if (status != DD_OK || n < 0 || (size_t)n >= sizeof url)
	{
		return pa_fail(err, DD_LIMIT, "Cannot build the Alpaca candle query.");
	}
	snapshot_init(out, query, now);
	for (uint32_t page = 0; status == DD_OK && page < 8; ++page)
	{
		status = read_market_page(client, keys, url, token, arena, out, err);
		if (token[0] == 0 || out->count == PA_ALPACA_CANDLES)
		{
			break;
		}
	}
	if (status != DD_OK)
	{
		return status;
	}
	if (token[0] != 0 && out->count < PA_ALPACA_CANDLES)
	{
		return pa_fail(err, DD_LIMIT, "Alpaca candle pagination exceeded the viewer's limit.");
	}
	if (out->count == 0)
	{
		return pa_fail(err, DD_NOT_FOUND, "No candles returned. Check the symbol, asset type or data subscription.");
	}
	for (uint32_t i = 0; i < out->count / 2; ++i)
	{
		const uint32_t j = out->count - i - 1;
		const pa_alpaca_candle swap = out->data.candles[i];
		out->data.candles[i] = out->data.candles[j];
		out->data.candles[j] = swap;
	}
	for (uint32_t i = 0; i < out->count; ++i)
	{
		if (i < 19)
		{
			out->data.candles[i].sma20 = (double)NAN;
			continue;
		}
		double average = 0;
		for (uint32_t j = i - 19; j <= i; ++j)
		{
			average += out->data.candles[j].close / 20.0;
		}
		out->data.candles[i].sma20 = average;
	}
	return DD_OK;
}

/* Keep the most recent rows even when the source delivers them oldest-first or interleaves markets. */
static pa_alpaca_row* research_row(pa_alpaca_snapshot* out, int64_t date, int64_t known)
{
	uint32_t at = 0;
	while (at < out->count && out->data.rows[at].date >= date)
	{
		++at;
	}
	if (at == PA_ALPACA_ROWS)
	{
		return NULL;
	}
	if (out->count < PA_ALPACA_ROWS)
	{
		++out->count;
	}
	memmove(&out->data.rows[at + 1], &out->data.rows[at], (out->count - at - 1) * sizeof out->data.rows[0]);
	pa_alpaca_row* row = &out->data.rows[at];
	memset(row, 0, sizeof *row);
	row->date = date;
	row->known = known;
	return row;
}

static dd_status on_filing(void* user, const fg_sec_filing* record, dd_error* err)
{
	int64_t date = 0, known = INT64_MIN;
	dd_status status = fg_s_date(record->filing_date, &date, err);
	if (status != DD_OK)
	{
		return status;
	}
	if (record->acceptance_datetime.len != 0)
	{
		uint32_t nanos = 0;
		status = fg_s_timestamp(record->acceptance_datetime, &known, &nanos, err);
		if (status != DD_OK)
		{
			return status;
		}
	}
	pa_alpaca_row* row = research_row(user, date, known);
	if (row != NULL)
	{
		copy_text(row->item, sizeof row->item, record->form);
		copy_text(row->detail, sizeof row->detail, record->accession);
	}
	return DD_OK;
}

static dd_status on_fred(void* user, const fg_fred_observation* record, dd_error* err)
{
	(void)err;
	pa_alpaca_row* row = research_row(user, record->observation_date,
	                                  record->has_knowledge_time ? record->knowledge_time : INT64_MIN);
	if (row != NULL)
	{
		copy_text(row->item, sizeof row->item, record->series_id);
		copy_text(row->detail, sizeof row->detail, record->has_value ? record->value_text : dd_string_cstr("Missing"));
	}
	return DD_OK;
}

static dd_status on_cftc(void* user, const fg_cftc_record* record, dd_error* err)
{
	(void)err;
	pa_alpaca_row* row = research_row(user, record->report_date,
	                                  record->has_knowledge_time ? record->knowledge_time : INT64_MIN);
	if (row != NULL)
	{
		copy_text(row->item, sizeof row->item, record->market);
		if ((record->present & (FG_CFTC_LEV_MONEY_LONG | FG_CFTC_LEV_MONEY_SHORT)) ==
		    (FG_CFTC_LEV_MONEY_LONG | FG_CFTC_LEV_MONEY_SHORT))
		{
			(void)snprintf(row->detail, sizeof row->detail, "OI %" PRIu64 " | Lev long %" PRIu64 " / short %" PRIu64,
			               record->open_interest, record->lev_money_long, record->lev_money_short);
		}
		else
		{
			(void)snprintf(row->detail, sizeof row->detail, "Open interest %" PRIu64, record->open_interest);
		}
	}
	return DD_OK;
}

static dd_status on_finra(void* user, const fg_finra_record* record, dd_error* err)
{
	(void)err;
	pa_alpaca_row* row = research_row(user, record->month_date,
	                                  record->has_knowledge_time ? record->knowledge_time : INT64_MIN);
	if (row != NULL)
	{
		copy_text(row->item, sizeof row->item, dd_string_cstr("Debit balances (USD millions)"));
		copy_text(row->detail, sizeof row->detail,
		          record->has_debit_balances ? record->debit_text : dd_string_cstr("Missing"));
	}
	return DD_OK;
}

dd_status pa_alpaca_read_research(fg_client* client, dd_string fred_key, const pa_alpaca_query* query, int64_t now,
                                  dd_arena* arena, pa_alpaca_snapshot* out, dd_error* err)
{
	snapshot_init(out, query, now);
	const dd_string input = dd_string_cstr(query->input);
	const dd_arena_mark mark = dd_arena_save(arena);
	dd_status status = DD_OK;
	switch (query->mode)
	{
	case PA_ALPACA_SEC:
	{
		uint64_t cik = 0;
		int64_t parsed = 0;
		if (pa_parse_i64(input, &parsed) && parsed > 0)
		{
			cik = (uint64_t)parsed;
		}
		else
		{
			dd_arena ticker_data;
			dd_arena_init_growable(&ticker_data, arena->alloc, 0);
			fg_json* tickers = NULL;
			status = fg_sec_tickers(client, &ticker_data, arena, &tickers, err);
			if (status == DD_OK)
			{
				status = fg_sec_ticker_cik(tickers, input, &cik, err);
			}
			dd_arena_free(&ticker_data);
		}
		if (status == DD_OK)
		{
			const dd_string all_forms = DD_STR("");
			const fg_sec_filings_options options = {.forms = &all_forms, .recent_only = true};
			status = fg_sec_filings(client, cik, &options, arena, on_filing, out, err);
		}
		break;
	}
	case PA_ALPACA_FRED:
	{
		if (fred_key.len == 0)
		{
			return pa_fail(err, DD_NOT_FOUND, "Set FRED_API_KEY in .env to fetch first-release observations.");
		}
		char start[FG_S_TIME_TEXT];
		status = fg_s_format_time(now - INT64_C(3660) * SECONDS_PER_DAY,
		                          dd_slice_u8_make((uint8_t*)start, sizeof start), true, err);
		if (status == DD_OK)
		{
			const fg_fred_options options = {.series_id = input,
			                                 .api_key = fred_key,
			                                 .observation_start = dd_string_cstr(start),
			                                 .vintage = FG_FRED_FIRST_RELEASE};
			status = fg_fred_observations(client, &options, arena, on_fred, out, err);
		}
		break;
	}
	case PA_ALPACA_CFTC:
	case PA_ALPACA_FINRA:
	{
		const bool cftc = query->mode == PA_ALPACA_CFTC;
		const bool tsv = input.len >= 4 && fg_ascii_iequal(dd_string_make(input.p + input.len - 4, 4), ".tsv");
		const fg_positioning_options options = {.delimiter = tsv ? FG_DELIMITER_TAB : FG_DELIMITER_COMMA};
		dd_string text;
		status = fg_os_read_file(input, 32 * 1024 * 1024, arena, &text, err);
		if (status == DD_OK)
		{
			status = cftc ? fg_cftc_parse(text, &options, arena, on_cftc, out, err)
			              : fg_finra_parse(text, &options, arena, on_finra, out, err);
		}
		break;
	}
	case PA_ALPACA_MARKET:
	case PA_ALPACA_ACCOUNT: status = pa_fail(err, DD_INVALID_ARGUMENT, "This is not a research query."); break;
	}
	dd_arena_restore(arena, mark);
	if (status == DD_OK && out->count == 0)
	{
		return pa_fail(err, DD_NOT_FOUND, "No observations for this query.");
	}
	return status;
}

static uint64_t cache_key(const pa_alpaca_query* query)
{
	uint64_t hash = UINT64_C(14695981039346656037) ^ (uint64_t)query->mode;
	hash = hash * UINT64_C(1099511628211) ^ (uint64_t)query->frame;
	for (size_t i = 0; query->input[i] != 0; ++i)
	{
		hash = (hash ^ (uint8_t)query->input[i]) * UINT64_C(1099511628211);
	}
	return hash == 0 ? 1 : hash;
}

static bool snapshot_valid(const pa_alpaca_snapshot* data, const pa_alpaca_query* query)
{
	if (data->version != SNAPSHOT_VERSION || data->fetched <= 0 || data->query.mode != query->mode ||
	    data->query.frame != query->frame || memchr(data->query.input, 0, sizeof data->query.input) == NULL ||
	    strcmp(data->query.input, query->input) != 0 || data->count == 0 || query->mode == PA_ALPACA_ACCOUNT)
	{
		return false;
	}
	if (query->mode == PA_ALPACA_MARKET)
	{
		if (data->count > PA_ALPACA_CANDLES)
		{
			return false;
		}
		for (uint32_t i = 0; i < data->count; ++i)
		{
			const pa_alpaca_candle* row = &data->data.candles[i];
			if (!candle_valid(row) || (i < 19 ? !isnan(row->sma20) : !isfinite(row->sma20)) ||
			    (i > 0 && row->time <= data->data.candles[i - 1].time))
			{
				return false;
			}
		}
	}
	else
	{
		if (data->count > PA_ALPACA_ROWS)
		{
			return false;
		}
		for (uint32_t i = 0; i < data->count; ++i)
		{
			const pa_alpaca_row* row = &data->data.rows[i];
			if (memchr(row->item, 0, sizeof row->item) == NULL || memchr(row->detail, 0, sizeof row->detail) == NULL ||
			    !fg_utf8_valid(dd_string_cstr(row->item), true) || !fg_utf8_valid(dd_string_cstr(row->detail), true))
			{
				return false;
			}
		}
	}
	return true;
}

dd_status pa_alpaca_cache_read(dd_string path, const pa_alpaca_query* query, const dd_allocator* alloc,
                               pa_alpaca_snapshot* out, dd_error* err)
{
	cdb_os os = {alloc};
	const cdb_config config = {.host = cdb_os_host(&os), .path = path, .cache_pages = 16, .readonly = true};
	cdb_db* db = NULL;
	dd_status status = cdb_db_create(&config, alloc, &db, err);
	if (status == DD_OK)
	{
		cdb_found found;
		status = cdb_get(db, cache_key(query), 0, 0, dd_slice_u8_make((uint8_t*)out, sizeof *out), &found, err);
		if (status == DD_OK && (found.len != sizeof *out || !snapshot_valid(out, query)))
		{
			status = pa_fail(err, DD_MALFORMED, "Cached data failed validation.");
		}
	}
	cdb_db_destroy(db, alloc);
	return status == DD_NOT_FOUND ? pa_fail(err, status, "No offline cache entry for this query.") : status;
}

dd_status pa_alpaca_cache_write(dd_string path, const pa_alpaca_snapshot* snapshot, const dd_allocator* alloc,
                                dd_error* err)
{
	if (!snapshot_valid(snapshot, &snapshot->query))
	{
		return pa_fail(err, DD_MALFORMED, "Cannot cache an invalid snapshot.");
	}
	cdb_os os = {alloc};
	const cdb_config config = {.host = cdb_os_host(&os), .path = path, .cache_pages = 16};
	const cdb_batch_config batch_config = {alloc, 1, sizeof *snapshot};
	cdb_db* db = NULL;
	cdb_batch* batch = NULL;
	dd_status status = cdb_db_create(&config, alloc, &db, err);
	if (status == DD_OK)
	{
		status = cdb_batch_create(&batch_config, alloc, &batch);
		if (status == DD_OK)
		{
			status = cdb_batch_put(batch, cache_key(&snapshot->query), 0, 0, dd_view_of(snapshot, sizeof *snapshot),
			                       CDB_PUT_OVERWRITE);
		}
		if (status != DD_OK)
		{
			pa_fail(err, status, "Cannot stage the cache entry.");
		}
		else
		{
			status = cdb_write(db, batch, 0, err);
		}
	}
	cdb_batch_destroy(batch, alloc);
	cdb_db_destroy(db, alloc);
	return status;
}
