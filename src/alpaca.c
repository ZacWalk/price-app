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
	SNAPSHOT_VERSION = 2,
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

bool pa_alpaca_query_same(const pa_alpaca_query* a, const pa_alpaca_query* b)
{
	return a->mode == b->mode && a->frame == b->frame && a->forms == b->forms && strcmp(a->input, b->input) == 0;
}

bool pa_alpaca_contact_valid(dd_string contact)
{
	if (contact.len >= PA_ALPACA_CONTACT)
	{
		return false;
	}
	bool space = false, at = false, name = false, dot = false;
	for (size_t i = 0; i < contact.len; ++i)
	{
		const uint8_t c = contact.p[i];
		if (c < ' ' || c > '~')
		{
			return false;
		}
		name = name || (!at && !space && c != ' ' && c != '@');
		space = space || (name && c == ' ');
		dot = dot || (at && c == '.' && i + 1 < contact.len);
		at = at || (c == '@' && i > 0 && contact.p[i - 1] != ' ');
	}
	return name && space && at && dot;
}

dd_status pa_alpaca_query_set(pa_alpaca_query* query, pa_alpaca_mode mode, pa_alpaca_frame frame, dd_string input,
                              dd_error* err)
{
	if ((uint32_t)mode >= PA_ALPACA_ACCOUNT || (uint32_t)frame > PA_ALPACA_1DAY || input.len == 0 ||
	    input.len >= sizeof query->input || !fg_utf8_valid(input, true))
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "Enter a symbol, ticker or series ID.");
	}
	if (mode == PA_ALPACA_POSITIONING && input.len > 12)
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "Invalid CFTC contract code.");
	}
	memset(query, 0, sizeof *query);
	query->mode = mode;
	query->frame = mode == PA_ALPACA_MARKET ? frame : PA_ALPACA_1DAY;
	copy_text(query->input, sizeof query->input, input);
	for (size_t i = 0; i < input.len; ++i)
	{
		const char c = query->input[i];
		if (c >= 'a' && c <= 'z')
		{
			query->input[i] = (char)(c - 'a' + 'A');
		}
		else if (mode == PA_ALPACA_FILINGS && c == '.')
		{
			query->input[i] = '-'; /* a share class: Alpaca's BRK.B is SEC's BRK-B */
		}
		else if (mode == PA_ALPACA_POSITIONING && !((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')))
		{
			return pa_fail(err, DD_INVALID_ARGUMENT, "Invalid CFTC contract code.");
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

/* Alpaca sends null for a position it cannot price: NaN, which the viewer shows as a dash, never as zero. */
static bool position_money(const fg_json* value, double* out)
{
	if (value == NULL || fg_json_type(value) == FG_JSON_NULL)
	{
		*out = (double)NAN;
		return true;
	}
	return fg_s_decimal(fg_json_string(value), out, NULL) == DD_OK;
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
		                  !position_money(field(row, "market_value"), &item->value) ||
		                  !position_money(field(row, "unrealized_pl"), &item->pnl)))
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

/* What a form is, in plain words; an amendment ends in /A. */
static const char* form_name(dd_string form)
{
	static const struct
	{
		const char* prefix;
		const char* name;
	} names[] = {
		{"10-KT", "Annual report (transition period)"},
		{"10-K", "Annual report"},
		{"10-Q", "Quarterly report"},
		{"20-F", "Annual report (foreign company)"},
		{"40-F", "Annual report (Canadian company)"},
		{"8-K", "News: a material event"},
		{"6-K", "News (foreign company)"},
		{"NT ", "Notice of a late report"},
		{"144", "Planned insider sale"},
		{"13F", "Fund holdings"},
		{"SC 13", "Large shareholder"},
		{"SCHEDULE 13", "Large shareholder"},
		{"DEF", "Proxy statement: votes and pay"},
		{"PRE", "Preliminary proxy statement"},
		{"ARS", "Annual report to shareholders"},
		{"11-K", "Employee savings plan report"},
		{"S-1", "Share offering registration"},
		{"S-3", "Share offering registration"},
		{"S-4", "Merger or exchange registration"},
		{"S-8", "Employee share plan registration"},
		{"424B", "Prospectus"},
		{"FWP", "Offering terms"},
		{"SD", "Conflict minerals report"},
	};
	if (form.len > 0 && (form.len == 1 || form.p[1] == '/'))
	{
		switch (form.p[0])
		{
		case '3': return "Insider's first holdings";
		case '4': return "Insider trade";
		case '5': return "Insider's annual statement";
		default: break;
		}
	}
	for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i)
	{
		const size_t len = strlen(names[i].prefix);
		if (form.len >= len && memcmp(form.p, names[i].prefix, len) == 0)
		{
			return names[i].name;
		}
	}
	return "Other filing";
}

/* Keep the most recent filings, newest first. */
static dd_status on_filing(void* user, const fg_sec_filing* record, dd_error* err)
{
	pa_alpaca_snapshot* out = user;
	int64_t date = 0, accepted = INT64_MIN;
	dd_status status = fg_s_date(record->filing_date, &date, err);
	if (status == DD_OK && record->acceptance_datetime.len != 0)
	{
		uint32_t nanos = 0;
		status = fg_s_timestamp(record->acceptance_datetime, &accepted, &nanos, err);
	}
	if (status != DD_OK)
	{
		return status;
	}
	uint32_t at = 0;
	while (at < out->count && out->data.filings[at].date >= date)
	{
		++at;
	}
	if (at == PA_ALPACA_ROWS)
	{
		return DD_OK;
	}
	if (out->count < PA_ALPACA_ROWS)
	{
		++out->count;
	}
	pa_alpaca_filing* row = &out->data.filings[at];
	memmove(row + 1, row, (out->count - at - 1) * sizeof *row);
	memset(row, 0, sizeof *row);
	row->date = date;
	row->accepted = accepted;
	copy_text(row->form, sizeof row->form, record->form);
	const bool amended = record->form.len > 2 && memcmp(record->form.p + record->form.len - 2, "/A", 2) == 0;
	(void)snprintf(row->name, sizeof row->name, "%s%s", form_name(record->form), amended ? " (amended)" : "");
	copy_text(row->accession, sizeof row->accession, record->accession);
	if (record->primary_document.len < sizeof row->document)
	{
		copy_text(row->document, sizeof row->document, record->primary_document);
	}
	return DD_OK;
}

static bool path_safe(const char* text)
{
	for (; *text != 0; ++text)
	{
		const char c = *text;
		if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' ||
		      c == '_' || c == '/'))
		{
			return false;
		}
	}
	return true;
}

bool pa_alpaca_filing_url(uint64_t cik, const pa_alpaca_filing* filing, char* out, size_t capacity)
{
	char folder[sizeof filing->accession];
	size_t len = 0;
	for (const char* c = filing->accession; *c != 0; ++c)
	{
		if (*c >= '0' && *c <= '9')
		{
			folder[len++] = *c;
		}
		else if (*c != '-')
		{
			return false;
		}
	}
	folder[len] = 0;
	if (cik == 0 || len != 18 || !path_safe(filing->document))
	{
		return false;
	}
	const int n = snprintf(out, capacity, "https://www.sec.gov/Archives/edgar/data/%" PRIu64 "/%s/%s", cik, folder,
	                       filing->document);
	return n > 0 && (size_t)n < capacity;
}

static dd_status on_fred(void* user, const fg_fred_observation* record, dd_error* err)
{
	pa_alpaca_snapshot* out = user;
	if (!record->has_value)
	{
		return DD_OK;
	}
	if (out->count == PA_ALPACA_POINTS)
	{
		return pa_fail(err, DD_LIMIT, "This series has more observations than the viewer holds.");
	}
	out->data.points[out->count++] = (pa_alpaca_point){record->observation_date, record->value};
	return DD_OK;
}

static dd_status on_cftc(void* user, const fg_cftc_record* record, dd_error* err)
{
	pa_alpaca_snapshot* out = user;
	const uint32_t needed = FG_CFTC_LEV_MONEY_LONG | FG_CFTC_LEV_MONEY_SHORT;
	if ((record->present & needed) != needed)
	{
		return DD_OK;
	}
	if (out->count == PA_ALPACA_REPORTS)
	{
		return pa_fail(err, DD_LIMIT, "This market has more reports than the viewer holds.");
	}
	out->data.reports[out->count++] = (pa_alpaca_report){record->report_date, (double)record->lev_money_long,
	                                                     (double)record->lev_money_short,
	                                                     (double)record->open_interest};
	return DD_OK;
}

uint32_t pa_alpaca_year_change(pa_alpaca_point* points, uint32_t count)
{
	/* From the newest back, so each year-earlier value is read before it is replaced; kept changes gather at the end. */
	uint32_t from = count, base = count;
	for (uint32_t i = count; i-- > 0;)
	{
		const pa_alpaca_point point = points[i];
		while (base > 0 && points[base - 1].date > point.date - INT64_C(365) * SECONDS_PER_DAY)
		{
			--base;
		}
		if (base == 0)
		{
			break;
		}
		const pa_alpaca_point* const old = &points[base - 1];
		if (old->date >= point.date - INT64_C(366) * SECONDS_PER_DAY && old->value > 0.0)
		{
			points[--from] = (pa_alpaca_point){point.date, (point.value / old->value - 1.0) * 100.0};
		}
	}
	memmove(points, points + from, (count - from) * sizeof *points);
	return count - from;
}

static bool snapshot_valid(const pa_alpaca_snapshot* data, const pa_alpaca_query* query);

/* libfindata keeps a provider's words and the request out of an error; say what the status means here instead. */
static dd_status research_failed(const fg_client* client, const pa_alpaca_query* query, dd_status status, dd_error* err)
{
	const char* const source = query->mode == PA_ALPACA_FILINGS   ? "SEC"
	                           : query->mode == PA_ALPACA_ECONOMY ? "FRED"
	                                                              : "The CFTC";
	const int32_t http = fg_client_http_status(client);
	char message[200];
	if (status == DD_REFUSED && http == 429)
	{
		(void)snprintf(message, sizeof message, "%s is limiting requests. Wait a minute, then retry.", source);
	}
	else if (status == DD_REFUSED && http == 403 && query->mode == PA_ALPACA_FILINGS)
	{
		(void)snprintf(message, sizeof message, "SEC refused the request. Check the name and contact email.");
	}
	else if (status == DD_REFUSED && http == 400 && query->mode == PA_ALPACA_ECONOMY)
	{
		(void)snprintf(message, sizeof message,
		               "FRED has no series \"%.40s\", or it refused the API key. Check the ID on fred.stlouisfed.org.",
		               query->input);
	}
	else if (status == DD_REFUSED)
	{
		(void)snprintf(message, sizeof message, "%s answered HTTP %" PRId32 ". Try again later.", source, http);
	}
	else if (status == DD_IO)
	{
		(void)snprintf(message, sizeof message, "Could not reach %s. Check the network connection.",
		               query->mode == PA_ALPACA_POSITIONING ? "the CFTC" : source);
	}
	else if (status == DD_NOT_FOUND && query->mode == PA_ALPACA_FILINGS)
	{
		(void)snprintf(message, sizeof message,
		               "SEC lists no company with the ticker %.40s. Many funds have none; a CIK number works too.",
		               query->input);
	}
	else
	{
		return status;
	}
	return pa_fail(err, status, message);
}

static dd_status read_filings(fg_client* client, const pa_alpaca_query* query, dd_arena* arena, pa_alpaca_snapshot* out,
                              dd_error* err)
{
	static const dd_string reports[] = {DD_STR("10-K"),   DD_STR("10-K/A"), DD_STR("10-KT"),
	                                    DD_STR("10-Q"),   DD_STR("10-Q/A"), DD_STR("20-F"),
	                                    DD_STR("20-F/A"), DD_STR("40-F"),   DD_STR("40-F/A")};
	static const dd_string news[] = {DD_STR("8-K"), DD_STR("8-K/A"), DD_STR("6-K"), DD_STR("6-K/A")};
	static const dd_string insiders[] = {DD_STR("3"),   DD_STR("3/A"), DD_STR("4"),
	                                     DD_STR("4/A"), DD_STR("5"),   DD_STR("5/A")};
	fg_sec_filings_options options = {.forms = reports, .recent_only = true};
	switch (query->forms)
	{
	case PA_ALPACA_ALL_FORMS: break;
	case PA_ALPACA_REPORTS_ONLY: options.form_count = sizeof reports / sizeof reports[0]; break;
	case PA_ALPACA_NEWS_ONLY:
		options.forms = news;
		options.form_count = sizeof news / sizeof news[0];
		break;
	case PA_ALPACA_INSIDERS_ONLY:
		options.forms = insiders;
		options.form_count = sizeof insiders / sizeof insiders[0];
		break;
	}
	const dd_string input = dd_string_cstr(query->input);
	int64_t parsed = 0;
	dd_status status = DD_OK;
	if (pa_parse_i64(input, &parsed) && parsed > 0)
	{
		out->cik = (uint64_t)parsed;
	}
	else
	{
		dd_arena ticker_data;
		dd_arena_init_growable(&ticker_data, arena->alloc, 0);
		fg_json* tickers = NULL;
		status = fg_sec_tickers(client, &ticker_data, arena, &tickers, err);
		if (status == DD_OK)
		{
			status = fg_sec_ticker_cik(tickers, input, &out->cik, err);
		}
		dd_arena_free(&ticker_data);
	}
	return status == DD_OK ? fg_sec_filings(client, out->cik, &options, arena, on_filing, out, err) : status;
}

dd_status pa_alpaca_read_research(fg_client* client, dd_string fred_key, const pa_alpaca_query* query, int64_t now,
                                  dd_arena* arena, pa_alpaca_snapshot* out, dd_error* err)
{
	snapshot_init(out, query, now);
	const dd_arena_mark mark = dd_arena_save(arena);
	dd_status status = DD_OK;
	switch (query->mode)
	{
	case PA_ALPACA_FILINGS: status = read_filings(client, query, arena, out, err); break;
	case PA_ALPACA_ECONOMY:
	{
		char start[FG_S_TIME_TEXT];
		status = fg_s_format_time(now - INT64_C(3660) * SECONDS_PER_DAY,
		                          dd_slice_u8_make((uint8_t*)start, sizeof start), true, err);
		if (status == DD_OK)
		{
			const fg_fred_options options = {.series_id = dd_string_cstr(query->input),
			                                 .api_key = fred_key,
			                                 .observation_start = dd_string_cstr(start),
			                                 .vintage = FG_FRED_LATEST};
			status = fg_fred_observations(client, &options, arena, on_fred, out, err);
		}
		break;
	}
	case PA_ALPACA_POSITIONING:
	{
		/* Newest first, so a history longer than the limit loses its oldest reports. The code, not the market's name,
		   picks the contract: the names change over the years. */
		char url[640];
		const int n =
			snprintf(url, sizeof url,
		             "https://publicreporting.cftc.gov/resource/gpe5-46if.csv?$select=market_and_exchange_names,"
		             "report_date_as_yyyy_mm_dd,open_interest_all,dealer_positions_long_all,dealer_positions_short_all,"
		             "asset_mgr_positions_long,asset_mgr_positions_short,lev_money_positions_long,"
		             "lev_money_positions_short&$where=cftc_contract_market_code=%%27%.16s%%27"
		             "&$order=report_date_as_yyyy_mm_dd%%20DESC&$limit=%d",
		             query->input, PA_ALPACA_REPORTS);
		if (n < 0 || (size_t)n >= sizeof url)
		{
			return pa_fail(err, DD_LIMIT, "Cannot build the CFTC query.");
		}
		const fg_positioning_options options = {.delimiter = FG_DELIMITER_COMMA};
		status = fg_cftc_fetch(client, dd_string_cstr(url), &options, arena, on_cftc, out, err);
		for (uint32_t i = 0; i < out->count / 2; ++i)
		{
			const pa_alpaca_report swap = out->data.reports[i];
			out->data.reports[i] = out->data.reports[out->count - i - 1];
			out->data.reports[out->count - i - 1] = swap;
		}
		break;
	}
	case PA_ALPACA_MARKET:
	case PA_ALPACA_ACCOUNT: return pa_fail(err, DD_INVALID_ARGUMENT, "This is not a research query.");
	}
	dd_arena_restore(arena, mark);
	if (status != DD_OK)
	{
		return research_failed(client, query, status, err);
	}
	if (out->count == 0)
	{
		return pa_fail(err, DD_NOT_FOUND,
		               query->mode == PA_ALPACA_FILINGS ? "No recent filings of this kind."
		                                                : "No data for this choice.");
	}
	return snapshot_valid(out, query) ? DD_OK : pa_fail(err, DD_MALFORMED, "The source's data failed validation.");
}

static uint64_t cache_key(const pa_alpaca_query* query)
{
	uint64_t hash = UINT64_C(14695981039346656037) ^ (uint64_t)query->mode;
	hash = hash * UINT64_C(1099511628211) ^ (uint64_t)query->frame;
	hash = hash * UINT64_C(1099511628211) ^ (uint64_t)query->forms;
	for (size_t i = 0; query->input[i] != 0; ++i)
	{
		hash = (hash ^ (uint8_t)query->input[i]) * UINT64_C(1099511628211);
	}
	return hash == 0 ? 1 : hash;
}

static bool snapshot_valid(const pa_alpaca_snapshot* data, const pa_alpaca_query* query)
{
	if (data->version != SNAPSHOT_VERSION || data->fetched <= 0 ||
	    memchr(data->query.input, 0, sizeof data->query.input) == NULL || !pa_alpaca_query_same(&data->query, query) ||
	    data->count == 0)
	{
		return false;
	}
	static const uint32_t limits[] = {PA_ALPACA_CANDLES, PA_ALPACA_ROWS, PA_ALPACA_POINTS, PA_ALPACA_REPORTS};
	if ((uint32_t)query->mode >= sizeof limits / sizeof limits[0] || data->count > limits[query->mode])
	{
		return false;
	}
	for (uint32_t i = 0; i < data->count; ++i)
	{
		bool ok = false;
		switch (query->mode)
		{
		case PA_ALPACA_MARKET:
		{
			const pa_alpaca_candle* row = &data->data.candles[i];
			ok = candle_valid(row) && (i < 19 ? isnan(row->sma20) : isfinite(row->sma20)) &&
			     (i == 0 || row->time > data->data.candles[i - 1].time);
			break;
		}
		case PA_ALPACA_FILINGS:
		{
			const pa_alpaca_filing* row = &data->data.filings[i];
			ok = memchr(row->form, 0, sizeof row->form) != NULL && memchr(row->name, 0, sizeof row->name) != NULL &&
			     memchr(row->accession, 0, sizeof row->accession) != NULL &&
			     memchr(row->document, 0, sizeof row->document) != NULL &&
			     fg_utf8_valid(dd_string_cstr(row->form), true) && fg_utf8_valid(dd_string_cstr(row->name), true) &&
			     (i == 0 || row->date <= data->data.filings[i - 1].date);
			break;
		}
		case PA_ALPACA_ECONOMY:
		{
			const pa_alpaca_point* row = &data->data.points[i];
			ok = isfinite(row->value) && (i == 0 || row->date > data->data.points[i - 1].date);
			break;
		}
		case PA_ALPACA_POSITIONING:
		{
			const pa_alpaca_report* row = &data->data.reports[i];
			ok = isfinite(row->bought) && isfinite(row->sold) && isfinite(row->open_interest) &&
			     (i == 0 || row->date > data->data.reports[i - 1].date);
			break;
		}
		case PA_ALPACA_ACCOUNT: break;
		}
		if (!ok)
		{
			return false;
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
