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
	bool key = false, secret = false;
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
	}
	DD_EXPECT(r->t, key && secret && request->body.len == 0);
	response->http_status = page->status;
	return fg_response_append(&response->body, dd_string_bytes(dd_string_cstr(page->body)), request->max_bytes, err);
}

static uint64_t clock_now(void* ctx)
{
	(void)ctx;
	return 1000;
}

static void clock_sleep(void* ctx, uint32_t ms)
{
	(void)ctx;
	(void)ms;
}

static fg_client* client_for(replay* r, fg_transport* transport)
{
	*transport = (fg_transport){.get = respond, .ctx = r};
	const fg_client_config config = {.transport = transport, .clock = {clock_now, clock_sleep, NULL}};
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
	replay r = {t, pages, sizeof pages / sizeof pages[0], 0};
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
	replay r = {t, pages, sizeof pages / sizeof pages[0], 0};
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

#define BARS_URL                                                                                                       \
	"https://data.alpaca.markets/v2/stocks/bars?symbols=AAPL&timeframe=5Min&start=2026-05-18&limit=512&sort=desc&feed=iex&adjustment=raw"

static void refusal(dd_test* t)
{
	static const replay_page pages[] = {
		{"https://api.alpaca.markets/v2/account", "{\"message\":\"private response\"}", 401},
		{BARS_URL, "{\"message\":\"private response\"}", 403},
	};
	replay r = {t, pages, sizeof pages / sizeof pages[0], 0};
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
	replay r = {t, pages, sizeof pages / sizeof pages[0], 0};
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

static const dd_test_case cases[] = {
	{"account_and_saved_watchlists", account},
	{"partial_portfolio_retains_positions_and_other_feed", partial_portfolio},
	{"account_and_market_refusals_redact_body", refusal},
	{"paginated_candles_round_trip_offline", candles_and_cache},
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
