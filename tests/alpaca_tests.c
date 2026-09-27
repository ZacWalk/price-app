/* SPDX-License-Identifier: MIT */
#include "alpaca.h"
#include "candledb_os.h"
#include "common.h"
#include "dd_test.h"

#include <stdio.h>

typedef struct replay_page
{
	const char* url;
	const char* body;
	int32_t status;
} replay_page;

typedef struct replay
{
	dd_test* t;
	const replay_page* pages;
	size_t count, read;
	dd_string contact; /* a research source's: it is sent this and no Alpaca key */
	uint64_t clock_ms; /* a wait between requests moves it on */
} replay;

static dd_status respond(void* ctx, const fg_request* request, fg_response* response, dd_error* err)
{
	replay* r = ctx;
	if (!DD_EXPECT(r->t, r->read < r->count))
	{
		return DD_IO;
	}
	const replay_page* page = &r->pages[r->read++];
	if (!DD_EXPECT_STR(r->t, page->url, request->url))
	{
		return DD_IO;
	}
	bool key = false, secret = false, contact = false;
	for (size_t i = 0; i < request->headers.len; ++i)
	{
		const fg_header* header = &request->headers.p[i];
		if (pa_eq(header->name, "APCA-API-KEY-ID"))
		{
			key = pa_eq(header->value, "fixture-key");
		}
		if (pa_eq(header->name, "APCA-API-SECRET-KEY"))
		{
			secret = pa_eq(header->value, "fixture-secret");
		}
		if (pa_eq(header->name, "User-Agent") && r->contact.len != 0)
		{
			contact = header->value.len == r->contact.len && memcmp(header->value.p, r->contact.p, r->contact.len) == 0;
		}
	}
	DD_EXPECT(r->t, (r->contact.len != 0 ? contact && !key && !secret : key && secret) && request->body.len == 0);
	response->http_status = page->status;
	return fg_response_append(&response->body, dd_string_bytes(dd_string_cstr(page->body)), request->max_bytes, err);
}

static uint64_t clock_now(void* ctx)
{
	return ((const replay*)ctx)->clock_ms;
}

static void clock_sleep(void* ctx, uint32_t ms)
{
	((replay*)ctx)->clock_ms += ms;
}

static fg_client* client_for(replay* r, fg_transport* transport)
{
	*transport = (fg_transport){.get = respond, .ctx = r};
	const fg_client_config config = {.transport = transport,
	                                 .clock = {clock_now, clock_sleep, r},
	                                 .user_agent = r->contact};
	fg_client* client = NULL;
	DD_EXPECT_OK(r->t, fg_client_create(&config, r->t->alloc, &client, NULL));
	return client;
}

static const pa_alpaca_credentials keys = {DD_STR("fixture-key"), DD_STR("fixture-secret")};

#define HISTORY "/v2/account/portfolio/history?period=30D&timeframe=1D"
#define STOCKS "https://data.alpaca.markets/v2/stocks/snapshots?feed=iex&symbols="
#define CRYPTO "https://data.alpaca.markets/v1beta3/crypto/us/snapshots?symbols="

static void account(dd_test* t)
{
	static const replay_page pages[] = {
		{"https://paper-api.alpaca.markets/v2/account",
	     "{\"currency\":\"USD\",\"cash\":\"10\",\"equity\":\"90\",\"buying_power\":\"20\"}", 200},
		{"https://paper-api.alpaca.markets/v2/positions",
	     "[{\"symbol\":\"AAPL\",\"asset_class\":\"us_equity\",\"qty\":\"2.25\",\"market_value\":\"80\","
	     "\"unrealized_pl\":\"-1.5\"},"
	     "{\"symbol\":\"AAPL261218P00100000\",\"asset_class\":\"us_option\",\"qty\":\"1\",\"market_value\":\"1\","
	     "\"unrealized_pl\":\"0\"}]",
	     200},
		{"https://paper-api.alpaca.markets/v2/watchlists",
	     "[{\"id\":\"3174d6df-7726-44b4-a5bd-7fda5ae6e009\",\"name\":\"My favourites\"},"
	     "{\"id\":\"3174d6df-7726-44b4-a5bd-7fda5ae6e010\",\"name\":\"Ideas\",\"assets\":[]},"
	     "{\"id\":\"3174d6df-7726-44b4-a5bd-7fda5ae6e011\",\"name\":\"Large caps\",\"assets\":[{\"symbol\":\"AAPL\"}]}]",
	     200},
		{"https://paper-api.alpaca.markets/v2/watchlists/3174d6df-7726-44b4-a5bd-7fda5ae6e009",
	     "{\"assets\":[{\"symbol\":\"BTCUSD\",\"asset_class\":\"crypto\"},{\"symbol\":\"MSFT\"},{\"symbol\":\"AAPL\"}]}",
	     200},
		{"https://paper-api.alpaca.markets" HISTORY,
	     "{\"timestamp\":[1779080400,1779166800,1779253200],\"equity\":[0,null,89.25]}", 200},
		{STOCKS "AAPL,MSFT",
	     "{\"AAPL\":{\"latestQuote\":{\"ap\":42,\"bp\":40},\"latestTrade\":{\"p\":39},\"prevDailyBar\":{\"c\":40}},"
	     "\"MSFT\":{\"latestQuote\":{\"ap\":10,\"bp\":12},\"latestTrade\":{\"p\":11.25},\"prevDailyBar\":{\"c\":13}}}",
	     200},
		{CRYPTO "BTC%2FUSD", "{\"snapshots\":{\"BTC/USD\":{\"latestQuote\":{\"ap\":31002,\"bp\":31000}}}}", 200},
	};
	replay r = {.t = t, .pages = pages, .count = sizeof pages / sizeof pages[0]};
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 0);
	pa_alpaca_account* data = dd_arena_alloc(&arena, sizeof *data, 8);
	fg_transport transport;
	fg_client* client = client_for(&r, &transport);
	if (DD_EXPECT(t, client != NULL && data != NULL) &&
	    DD_EXPECT_OK(t, pa_alpaca_read_account(client, keys, false, &arena, data, NULL)))
	{
		DD_EXPECT_EQ_U64(t, sizeof pages / sizeof pages[0], r.read);
		DD_EXPECT_EQ_U64(t, 2, data->position_count);
		DD_EXPECT(t, data->positions[1].unsupported);
		DD_EXPECT_NEAR(t, 0.0, data->positions[1].price, 0.0);
		DD_EXPECT_EQ_U64(t, 4, data->favourite_count);
		DD_EXPECT_EQ_U64(t, 3, data->watchlist_count);
		DD_EXPECT_EQ_U64(t, 3, data->watchlists[0].count);
		DD_EXPECT_EQ_U64(t, 0, data->watchlists[1].count);
		DD_EXPECT_EQ_U64(t, 3, data->watchlists[2].first);
		DD_EXPECT_STR(t, "My favourites", dd_string_cstr(data->watchlists[0].name));
		DD_EXPECT_STR(t, "Ideas", dd_string_cstr(data->watchlists[1].name));
		DD_EXPECT_STR(t, "BTC/USD", dd_string_cstr(data->favourites[0].symbol));
		DD_EXPECT_NEAR(t, 2.25, data->positions[0].quantity, 0.0);
		DD_EXPECT_NEAR(t, 80.0, data->positions[0].value, 0.0);
		DD_EXPECT_NEAR(t, -1.5, data->positions[0].pnl, 0.0);
		DD_EXPECT_OK(t, data->quote_error.status);
		DD_EXPECT_NEAR(t, 41.0, data->positions[0].price, 0.0);
		DD_EXPECT_NEAR(t, 40.0, data->positions[0].previous_close, 0.0);
		DD_EXPECT_NEAR(t, 41.0, data->favourites[2].price, 0.0);
		DD_EXPECT_NEAR(t, 41.0, data->favourites[3].price, 0.0);
		DD_EXPECT_NEAR(t, 11.25, data->favourites[1].price, 0.0);
		DD_EXPECT_NEAR(t, 13.0, data->favourites[1].previous_close, 0.0);
		DD_EXPECT_NEAR(t, 31001.0, data->favourites[0].price, 0.0);
		DD_EXPECT_NEAR(t, 0.0, data->favourites[0].previous_close, 0.0);
		DD_EXPECT_OK(t, data->history_error.status);
		DD_EXPECT_EQ_U64(t, 2, data->equity_count);
		DD_EXPECT_NEAR(t, 0.0, data->equity[0].value, 0.0);
		DD_EXPECT_EQ_U64(t, UINT64_C(1779253200), (uint64_t)data->equity[1].time);
		DD_EXPECT_NEAR(t, 89.25, data->equity[1].value, 0.0);
	}
	fg_client_destroy(client, t->alloc);
	dd_arena_free(&arena);
}

static void partial_portfolio(dd_test* t)
{
	static const replay_page pages[] = {
		{"https://api.alpaca.markets/v2/account",
	     "{\"currency\":\"USD\",\"cash\":\"10\",\"equity\":\"90\",\"buying_power\":\"20\"}", 200},
		{"https://api.alpaca.markets/v2/positions",
	     "[{\"symbol\":\"AAPL\",\"qty\":\"1\",\"market_value\":\"80\",\"unrealized_pl\":\"0\"},"
	     "{\"symbol\":\"AAPL261218P00100000\",\"asset_class\":\"us_option\",\"qty\":\"1\",\"market_value\":\"1\","
	     "\"unrealized_pl\":\"0\"}]",
	     200},
		{"https://api.alpaca.markets/v2/watchlists",
	     "[{\"id\":\"3174d6df-7726-44b4-a5bd-7fda5ae6e009\",\"name\":\"Crypto\","
	     "\"assets\":[{\"symbol\":\"BTC/USD\",\"asset_class\":\"crypto\"}]}]",
	     200},
		{"https://api.alpaca.markets" HISTORY, "{\"timestamp\":[1779080400,1779166800],\"equity\":[50]}", 200},
		{STOCKS "AAPL", "{\"message\":\"private response\"}", 403},
		{CRYPTO "BTC%2FUSD", "{\"snapshots\":{\"BTC/USD\":{\"latestTrade\":{\"p\":31000}}}}", 200},
	};
	replay r = {.t = t, .pages = pages, .count = sizeof pages / sizeof pages[0]};
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 0);
	pa_alpaca_account* data = dd_arena_alloc(&arena, sizeof *data, 8);
	fg_transport transport;
	fg_client* client = client_for(&r, &transport);
	if (DD_EXPECT(t, client != NULL && data != NULL) &&
	    DD_EXPECT_OK(t, pa_alpaca_read_account(client, keys, true, &arena, data, NULL)))
	{
		DD_EXPECT_EQ_U64(t, sizeof pages / sizeof pages[0], r.read);
		DD_EXPECT_EQ_U64(t, 2, data->position_count);
		DD_EXPECT_EQ_U64(t, 1, data->watchlist_count);
		DD_EXPECT_EQ_U64(t, 0, data->equity_count);
		DD_EXPECT_STATUS(t, DD_MALFORMED, data->history_error.status);
		DD_EXPECT_STATUS(t, DD_REFUSED, data->quote_error.status);
		DD_EXPECT(t, strstr(data->quote_error.text, "private response") == NULL);
		DD_EXPECT_NEAR(t, 0.0, data->positions[0].price, 0.0);
		DD_EXPECT(t, data->positions[1].unsupported);
		DD_EXPECT_NEAR(t, 31000.0, data->favourites[0].price, 0.0);
	}
	fg_client_destroy(client, t->alloc);
	dd_arena_free(&arena);
}

static void unpriced_position(dd_test* t)
{
#define ACCOUNT_PAGE                                                                                                   \
	{"https://paper-api.alpaca.markets/v2/account",                                                                    \
	 "{\"currency\":\"USD\",\"cash\":\"10\",\"equity\":\"90\",\"buying_power\":\"20\"}", 200}
	static const replay_page unpriced[] = {
		ACCOUNT_PAGE,
		{"https://paper-api.alpaca.markets/v2/positions",
	     "[{\"symbol\":\"HALT\",\"qty\":\"3\",\"market_value\":null},"
	     "{\"symbol\":\"AAPL\",\"qty\":\"1\",\"market_value\":\"80\",\"unrealized_pl\":\"-2\"}]",
	     200},
		{"https://paper-api.alpaca.markets/v2/watchlists", "[]", 200},
		{"https://paper-api.alpaca.markets" HISTORY, "{\"timestamp\":[1779080400,1779166800],\"equity\":[50,51]}", 200},
		{STOCKS "HALT,AAPL", "{\"AAPL\":{\"latestTrade\":{\"p\":80}}}", 200},
	};
	static const replay_page malformed[] = {
		ACCOUNT_PAGE,
		{"https://paper-api.alpaca.markets/v2/positions",
	     "[{\"symbol\":\"AAPL\",\"qty\":\"1\",\"market_value\":\"80x\",\"unrealized_pl\":null}]", 200},
	};
	static const replay_page unsized[] = {
		ACCOUNT_PAGE,
		{"https://paper-api.alpaca.markets/v2/positions",
	     "[{\"symbol\":\"AAPL\",\"qty\":null,\"market_value\":\"80\",\"unrealized_pl\":\"0\"}]", 200},
	};
#undef ACCOUNT_PAGE
	replay runs[] = {
		{.t = t, .pages = unpriced, .count = sizeof unpriced / sizeof unpriced[0]},
		{.t = t, .pages = malformed, .count = sizeof malformed / sizeof malformed[0]},
		{.t = t, .pages = unsized, .count = sizeof unsized / sizeof unsized[0]},
	};
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 0);
	pa_alpaca_account* data = dd_arena_alloc(&arena, sizeof *data, 8);
	for (size_t i = 0; DD_EXPECT(t, data != NULL) && i < sizeof runs / sizeof runs[0]; ++i)
	{
		fg_transport transport;
		fg_client* client = client_for(&runs[i], &transport);
		if (DD_EXPECT(t, client != NULL))
		{
			DD_EXPECT_STATUS(t, i == 0 ? DD_OK : DD_MALFORMED,
			                 pa_alpaca_read_account(client, keys, false, &arena, data, NULL));
			DD_EXPECT_EQ_U64(t, runs[i].count, runs[i].read);
		}
		if (i == 0 && DD_EXPECT_EQ_U64(t, 2, data->position_count))
		{
			DD_EXPECT_NEAR(t, 3.0, data->positions[0].quantity, 0.0);
			DD_EXPECT(t, isnan(data->positions[0].value) && isnan(data->positions[0].pnl));
			DD_EXPECT_NEAR(t, 80.0, data->positions[1].value, 0.0);
			DD_EXPECT_NEAR(t, -2.0, data->positions[1].pnl, 0.0);
			DD_EXPECT_STATUS(t, DD_NOT_FOUND, data->quote_error.status);
		}
		fg_client_destroy(client, t->alloc);
	}
	dd_arena_free(&arena);
}

#define BARS_URL                                                                                                       \
	"https://data.alpaca.markets/v2/stocks/bars?symbols=AAPL&timeframe=5Min&start=2026-05-18&limit=512&sort=desc&feed=iex&adjustment=raw"

static void refusal(dd_test* t)
{
	static const replay_page pages[] = {
		{"https://api.alpaca.markets/v2/account", "{\"message\":\"private response\"}", 401},
		{BARS_URL, "{\"message\":\"private response\"}", 403},
	};
	replay r = {.t = t, .pages = pages, .count = sizeof pages / sizeof pages[0]};
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 0);
	pa_alpaca_account* data = dd_arena_alloc(&arena, sizeof *data, 8);
	pa_alpaca_snapshot* snapshot = dd_arena_alloc(&arena, sizeof *snapshot, 8);
	fg_transport transport;
	fg_client* client = client_for(&r, &transport);
	dd_error err = {0};
	if (DD_EXPECT(t, client != NULL && data != NULL && snapshot != NULL))
	{
		DD_EXPECT_STATUS(t, DD_REFUSED, pa_alpaca_read_account(client, keys, true, &arena, data, &err));
		DD_EXPECT_EQ_U64(t, 1, r.read);
		DD_EXPECT(t, strstr(err.text, "account: HTTP 401") != NULL && strstr(err.text, "Paper or Live") != NULL &&
		                 strstr(err.text, "private response") == NULL && strstr(err.text, "fixture-key") == NULL);
		pa_alpaca_query query;
		if (DD_EXPECT_OK(t,
		                 pa_alpaca_query_set(&query, PA_ALPACA_MARKET, PA_ALPACA_5MIN, dd_string_cstr("AAPL"), &err)))
		{
			DD_EXPECT_STATUS(t, DD_REFUSED,
			                 pa_alpaca_read_market(client, keys, &query, INT64_C(1780315200), &arena, snapshot, &err));
			DD_EXPECT_EQ_U64(t, 2, r.read);
			DD_EXPECT(t, strstr(err.text, "market data: HTTP 403") != NULL && strstr(err.text, "data feed") != NULL &&
			                 strstr(err.text, "private response") == NULL &&
			                 strstr(err.text, "fixture-secret") == NULL);
		}
	}
	fg_client_destroy(client, t->alloc);
	dd_arena_free(&arena);
}

static void candles_and_cache(dd_test* t)
{
	static const replay_page pages[] = {
		{BARS_URL,
	     "{\"bars\":{\"AAPL\":[{\"t\":\"2026-05-31T16:05:00Z\",\"o\":12,\"h\":14,\"l\":11,\"c\":13,\"v\":200}]},\"next_page_token\":\"p=/+\"}",
	     200},
		{BARS_URL "&page_token=p%3D%2F%2B",
	     "{\"bars\":{\"AAPL\":[{\"t\":\"2026-05-31T16:00:00Z\",\"o\":11,\"h\":13,\"l\":10,\"c\":12,\"v\":100}]},\"next_page_token\":null}",
	     200},
	};
#undef BARS_URL
	replay r = {.t = t, .pages = pages, .count = sizeof pages / sizeof pages[0]};
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 0);
	pa_alpaca_snapshot* data = dd_arena_alloc(&arena, sizeof *data, 8);
	pa_alpaca_snapshot* restored = dd_arena_alloc(&arena, sizeof *restored, 8);
	fg_transport transport;
	fg_client* client = client_for(&r, &transport);
	pa_alpaca_query query;
	dd_error err = {0};
	char path[PA_PATH];
	if (DD_EXPECT(t, client != NULL && data != NULL && restored != NULL && t->out_dir != NULL &&
	                     pa_join(path, t->out_dir, "alpaca-fixture.cdb")) &&
	    DD_EXPECT_OK(t, pa_alpaca_query_set(&query, PA_ALPACA_MARKET, PA_ALPACA_5MIN, dd_string_cstr("aapl"), &err)) &&
	    DD_EXPECT_OK(t, pa_alpaca_read_market(client, keys, &query, INT64_C(1780315200), &arena, data, &err)))
	{
		DD_EXPECT_EQ_U64(t, 2, r.read);
		DD_EXPECT_EQ_U64(t, 2, data->count);
		DD_EXPECT_NEAR(t, 12.0, data->data.candles[0].close, 0.0);
		DD_EXPECT_NEAR(t, 13.0, data->data.candles[1].close, 0.0);
		const dd_string cache = dd_string_cstr(path);
		if (DD_EXPECT_OK(t, pa_alpaca_cache_write(cache, data, t->alloc, &err)) &&
		    DD_EXPECT_OK(t, pa_alpaca_cache_read(cache, &query, t->alloc, restored, &err)))
		{
			DD_EXPECT_BYTES(t, dd_view_of(data, sizeof *data), dd_view_of(restored, sizeof *restored));
			query.frame = PA_ALPACA_1DAY;
			DD_EXPECT_STATUS(t, DD_NOT_FOUND, pa_alpaca_cache_read(cache, &query, t->alloc, restored, &err));
		}
		cdb_os os = {t->alloc};
		if (pa_path_exists(path))
		{
			DD_EXPECT_OK(t, cdb_os_remove(&os, cache, &err));
		}
	}
	fg_client_destroy(client, t->alloc);
	dd_arena_free(&arena);
}

#define NOW INT64_C(1780315200) /* 2026-06-01 12:00 UTC */
#define TICKERS                                                                                                        \
	{"https://www.sec.gov/files/company_tickers.json",                                                                 \
	 "{\"0\":{\"cik_str\":42,\"ticker\":\"BRK-B\",\"title\":\"Fixture\"}}", 200}
#define SUBMISSIONS                                                                                                     \
	{"https://data.sec.gov/submissions/CIK0000000042.json",                                                             \
	 "{\"cik\":42,\"filings\":{\"files\":[],\"recent\":{"                                                               \
	 "\"accessionNumber\":[\"0000000042-26-000001\",\"0000000042-26-000003\",\"0000000042-26-000002\"],"                \
	 "\"form\":[\"10-K/A\",\"4\",\"10-Q\"],"                                                                            \
	 "\"filingDate\":[\"2026-02-02\",\"2026-05-29\",\"2026-05-05\"],"                                                   \
	 "\"reportDate\":[\"2025-12-31\",\"2026-05-27\",\"2026-03-31\"],"                                                   \
	 "\"acceptanceDateTime\":[\"2026-02-02T21:00:00.000Z\",\"2026-05-29T21:00:00.000Z\",\"2026-05-05T21:00:00.000Z\"]," \
	 "\"primaryDocument\":[\"k.htm\",\"xsl/form4.xml\",\"q.htm\"]}}}",                                                  \
	 200}
#define FRED_URL(id)                                                                                                   \
	"https://api.stlouisfed.org/fred/series/observations?file_type=json&limit=100000&sort_order=asc&series_id=" id     \
	"&api_key=fixture-fred&observation_start=2016-05-24&output_type=1&offset=0"
#define CFTC_URL                                                                                                       \
	"https://publicreporting.cftc.gov/resource/gpe5-46if.csv?$select=market_and_exchange_names,"                       \
	"report_date_as_yyyy_mm_dd,open_interest_all,dealer_positions_long_all,dealer_positions_short_all,"                \
	"asset_mgr_positions_long,asset_mgr_positions_short,lev_money_positions_long,lev_money_positions_short"            \
	"&$where=cftc_contract_market_code=%2713874A%27&$order=report_date_as_yyyy_mm_dd%20DESC&$limit=1500"

/* Ask a research source, and check that every page was read. */
static dd_status research(dd_test* t, const replay_page* pages, size_t count, const pa_alpaca_query* query,
                          dd_arena* arena, pa_alpaca_snapshot* data, dd_error* err)
{
	replay r = {.t = t, .pages = pages, .count = count, .contact = DD_STR("Fixture Person fixture@example.com")};
	fg_transport transport;
	fg_client* client = client_for(&r, &transport);
	dd_status status = DD_NO_MEMORY;
	if (DD_EXPECT(t, client != NULL && data != NULL))
	{
		status = pa_alpaca_read_research(client, dd_string_cstr("fixture-fred"), query, NOW, arena, data, err);
		DD_EXPECT_EQ_U64(t, count, r.read);
	}
	fg_client_destroy(client, t->alloc);
	return status;
}

static void query_for(dd_test* t, pa_alpaca_query* query, pa_alpaca_mode mode, const char* input)
{
	DD_EXPECT_OK(t, pa_alpaca_query_set(query, mode, PA_ALPACA_1DAY, dd_string_cstr(input), NULL));
}

static void round_trip(dd_test* t, const char* name, const pa_alpaca_snapshot* data, dd_arena* arena)
{
	pa_alpaca_snapshot* restored = dd_arena_alloc(arena, sizeof *restored, 8);
	char path[PA_PATH];
	if (DD_EXPECT(t, restored != NULL && t->out_dir != NULL && pa_join(path, t->out_dir, name)))
	{
		const dd_string cache = dd_string_cstr(path);
		if (DD_EXPECT_OK(t, pa_alpaca_cache_write(cache, data, t->alloc, NULL)) &&
		    DD_EXPECT_OK(t, pa_alpaca_cache_read(cache, &data->query, t->alloc, restored, NULL)))
		{
			DD_EXPECT_BYTES(t, dd_view_of(data, sizeof *data), dd_view_of(restored, sizeof *restored));
		}
		cdb_os os = {t->alloc};
		if (pa_path_exists(path))
		{
			DD_EXPECT_OK(t, cdb_os_remove(&os, cache, NULL));
		}
	}
}

static void filings(dd_test* t)
{
	static const replay_page all[] = {TICKERS, SUBMISSIONS};
	static const replay_page by_cik[] = {SUBMISSIONS};
	static const replay_page unlisted[] = {TICKERS};
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 0);
	pa_alpaca_snapshot* data = dd_arena_alloc(&arena, sizeof *data, 8);
	dd_error err = {0};
	pa_alpaca_query query;
	query_for(t, &query, PA_ALPACA_FILINGS, "brk.b"); /* Alpaca's spelling of SEC's BRK-B */
	if (DD_EXPECT_OK(t, research(t, all, 2, &query, &arena, data, &err)) && DD_EXPECT_EQ_U64(t, 3, data->count))
	{
		const pa_alpaca_filing* rows = data->data.filings;
		DD_EXPECT_STR(t, "4", dd_string_cstr(rows[0].form));
		DD_EXPECT_STR(t, "Insider trade", dd_string_cstr(rows[0].name));
		DD_EXPECT_STR(t, "10-Q", dd_string_cstr(rows[1].form));
		DD_EXPECT_STR(t, "Annual report (amended)", dd_string_cstr(rows[2].name));
		char url[256];
		DD_EXPECT(t, pa_alpaca_filing_url(data->cik, &rows[0], url, sizeof url));
		DD_EXPECT_STR(t, "https://www.sec.gov/Archives/edgar/data/42/000000004226000003/xsl/form4.xml",
		              dd_string_cstr(url));
		pa_alpaca_filing odd = rows[0];
		(void)snprintf(odd.document, sizeof odd.document, "a.htm?x=1");
		DD_EXPECT(t, !pa_alpaca_filing_url(data->cik, &odd, url, sizeof url));
		round_trip(t, "alpaca-filings.cdb", data, &arena);
	}
	query_for(t, &query, PA_ALPACA_FILINGS, "42");
	query.forms = PA_ALPACA_REPORTS_ONLY;
	if (DD_EXPECT_OK(t, research(t, by_cik, 1, &query, &arena, data, &err)))
	{
		DD_EXPECT_EQ_U64(t, 2, data->count);
	}
	query.forms = PA_ALPACA_NEWS_ONLY;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, research(t, by_cik, 1, &query, &arena, data, &err));
	query_for(t, &query, PA_ALPACA_FILINGS, "SPY");
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, research(t, unlisted, 1, &query, &arena, data, &err));
	DD_EXPECT(t, strstr(err.text, "SPY") != NULL && strstr(err.text, "CIK") != NULL);
	dd_arena_free(&arena);
}

static void economy(dd_test* t)
{
	static const replay_page pages[] = {
		{FRED_URL("DGS10"),
	     "{\"output_type\":1,\"count\":3,\"offset\":0,\"limit\":100000,\"observations\":["
	     "{\"realtime_start\":\"2026-06-01\",\"realtime_end\":\"2026-06-01\",\"date\":\"2026-05-27\",\"value\":\"4.40\"},"
	     "{\"realtime_start\":\"2026-06-01\",\"realtime_end\":\"2026-06-01\",\"date\":\"2026-05-28\",\"value\":\".\"},"
	     "{\"realtime_start\":\"2026-06-01\",\"realtime_end\":\"2026-06-01\",\"date\":\"2026-05-29\",\"value\":\"4.36\"}]}",
	     200},
	};
	static const replay_page unknown[] = {
		{FRED_URL("NOPE"), "{\"error_code\":400,\"error_message\":\"private response\"}", 400}};
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 0);
	pa_alpaca_snapshot* data = dd_arena_alloc(&arena, sizeof *data, 8);
	dd_error err = {0};
	pa_alpaca_query query;
	query_for(t, &query, PA_ALPACA_ECONOMY, "dgs10");
	if (DD_EXPECT_OK(t, research(t, pages, 1, &query, &arena, data, &err)) && DD_EXPECT_EQ_U64(t, 2, data->count))
	{
		DD_EXPECT_NEAR(t, 4.40, data->data.points[0].value, 0.0);
		DD_EXPECT_EQ_U64(t, UINT64_C(1780012800), (uint64_t)data->data.points[1].date);
		round_trip(t, "alpaca-economy.cdb", data, &arena);
	}
	query_for(t, &query, PA_ALPACA_ECONOMY, "NOPE");
	DD_EXPECT_STATUS(t, DD_REFUSED, research(t, unknown, 1, &query, &arena, data, &err));
	DD_EXPECT(t, strstr(err.text, "\"NOPE\"") != NULL && strstr(err.text, "private response") == NULL &&
	                 strstr(err.text, "fixture-fred") == NULL);
	dd_arena_free(&arena);
}

static void positioning(dd_test* t)
{
#define CFTC_HEADER                                                                                                    \
	"\"market_and_exchange_names\",\"report_date_as_yyyy_mm_dd\",\"open_interest_all\",\"dealer_positions_long_all\"," \
	"\"dealer_positions_short_all\",\"asset_mgr_positions_long\",\"asset_mgr_positions_short\","                       \
	"\"lev_money_positions_long\",\"lev_money_positions_short\"\n"
	static const replay_page pages[] = {
		{CFTC_URL,
	     CFTC_HEADER "\"FIXTURE\",\"2026-05-26T00:00:00.000\",\"2000\",\"1\",\"2\",\"3\",\"4\",\"300\",\"250\"\n"
	                 "\"FIXTURE\",\"2026-05-19T00:00:00.000\",\"1000\",\"1\",\"2\",\"3\",\"4\",\"100\",\"150\"\n",
	     200},
	};
	static const replay_page down[] = {{CFTC_URL, "private response", 404}};
#undef CFTC_HEADER
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 0);
	pa_alpaca_snapshot* data = dd_arena_alloc(&arena, sizeof *data, 8);
	dd_error err = {0};
	pa_alpaca_query query;
	query_for(t, &query, PA_ALPACA_POSITIONING, "13874A");
	if (DD_EXPECT_OK(t, research(t, pages, 1, &query, &arena, data, &err)) && DD_EXPECT_EQ_U64(t, 2, data->count))
	{
		DD_EXPECT_NEAR(t, 100.0, data->data.reports[0].bought, 0.0);
		DD_EXPECT_NEAR(t, 250.0, data->data.reports[1].sold, 0.0);
		DD_EXPECT_NEAR(t, 2000.0, data->data.reports[1].open_interest, 0.0);
		round_trip(t, "alpaca-positioning.cdb", data, &arena);
	}
	DD_EXPECT(t, research(t, down, 1, &query, &arena, data, &err) != DD_OK);
	DD_EXPECT(t, strstr(err.text, "CFTC") != NULL && strstr(err.text, "private response") == NULL);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 pa_alpaca_query_set(&query, PA_ALPACA_POSITIONING, PA_ALPACA_1DAY, dd_string_cstr("1' OR 1"),
	                                     NULL));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 pa_alpaca_query_set(&query, PA_ALPACA_POSITIONING, PA_ALPACA_1DAY, dd_string_cstr("1234567890123"),
	                                     NULL));
	dd_arena_free(&arena);
}

static void contacts(dd_test* t)
{
	static const char* const good[] = {"Ada Lovelace ada@example.com", "Ada ada@example.co.uk"};
	static const char* const bad[] =
		{"", "ada@example.com", "Ada Lovelace", "Ada ada@example", "Ada @example.com", "Ada\r\nX: ada@example.com"};
	for (size_t i = 0; i < sizeof good / sizeof good[0]; ++i)
	{
		DD_EXPECT(t, pa_alpaca_contact_valid(dd_string_cstr(good[i])));
	}
	for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i)
	{
		DD_EXPECT(t, !pa_alpaca_contact_valid(dd_string_cstr(bad[i])));
	}
}

static void year_change(dd_test* t)
{
#define DAY(n) (INT64_C(86400) * (n))
	/* 2024 is a leap year; the second month has no value a year earlier. */
	pa_alpaca_point points[] = {
		{DAY(19723), 100.0},                                           /* 2024-01-01 */
		{DAY(19783), 200.0},                                           /* 2024-03-01 */
		{DAY(20089), 110.0}, {DAY(20120), 120.0}, {DAY(20148), 150.0}, /* 2025-01-01, 02-01 and 03-01 */
	};
#undef DAY
	if (DD_EXPECT_EQ_U64(t, 2, pa_alpaca_year_change(points, 5)))
	{
		DD_EXPECT_NEAR(t, 10.0, points[0].value, 1e-9);
		DD_EXPECT_NEAR(t, -25.0, points[1].value, 1e-9);
	}
	DD_EXPECT_EQ_U64(t, 0, pa_alpaca_year_change(points, 0));
}

static const dd_test_case cases[] = {
	{"account_and_saved_watchlists", account},
	{"partial_portfolio_retains_positions_and_other_feed", partial_portfolio},
	{"unpriced_position_keeps_the_account", unpriced_position},
	{"account_and_market_refusals_redact_body", refusal},
	{"paginated_candles_round_trip_offline", candles_and_cache},
	{"filings_filter_order_links_and_round_trip", filings},
	{"economy_skips_gaps_and_redacts_the_key", economy},
	{"positioning_is_oldest_first_and_refuses_an_unsafe_code", positioning},
	{"contact_needs_a_name_and_an_email", contacts},
	{"year_change_drops_a_month_without_a_year_earlier", year_change},
};

int main(int argc, char** argv)
{
	static const dd_test_suite suite = {"alpaca", cases, sizeof cases / sizeof cases[0]};
	static const dd_test_suite* const suites[] = {&suite};
	return dd_test_main(argc, argv, suites, sizeof suites / sizeof suites[0]);
}

/* The crash handlers, which need the system's headers. */
#define DD_TEST_MAIN 1
#include "dd_test.h"
