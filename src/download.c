/* download.c - cli download: each archive in the window fetched through libfindata's client, verified, its rows counted
   where the kind is typed, and published with pa_publish_download. */

#include "download.h"

#include "binance.h"
#include "publication.h"

#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"

#include <inttypes.h>
#include <stdio.h>

enum
{
	PA_DOWNLOAD_ARENA_CHUNK = 1 << 20,
	PA_DOWNLOAD_MAX_FILES = 3660
};

pa_download_config pa_download_config_default(void)
{
	pa_download_config c;
	c.symbol = "ETHUSDT";
	c.market = "um";
	c.kind = "trades";
	c.period = "auto";
	c.interval = "1m";
	c.from = "2024-07-22";
	c.to = "2024-07-26";
	c.output = "";
	c.fixtures = "";
	c.force = false;
	c.skip_missing = false;
	c.max_archive_bytes = (size_t)256 * 1024 * 1024;
	c.max_csv_bytes = (size_t)512 * 1024 * 1024;
	c.max_rows = 10000000;
	return c;
}

static void pa_cat(char* out, size_t cap, size_t* len, const char* s)
{
	while (*s != '\0' && *len + 1 < cap)
	{
		out[*len] = *s;
		*len += 1;
		s += 1;
	}
	out[*len] = '\0';
}

/* A failure as the CLI prints it: "error: ", then "download <status>: " for a library's failure. */
static int32_t pa_download_thrown(dd_error* err, dd_status status, bool library, const char* text)
{
	char message[512];
	size_t len = 0;
	message[0] = '\0';
	pa_cat(message, sizeof message, &len, "error: ");
	if (library)
	{
		const dd_string name = dd_status_name(status);
		char words[32];
		pa_copy(words, sizeof words, name);
		pa_cat(message, sizeof message, &len, "download ");
		pa_cat(message, sizeof message, &len, words);
		pa_cat(message, sizeof message, &len, ": ");
	}
	pa_cat(message, sizeof message, &len, text);
	pa_fail(err, status != DD_OK ? status : DD_INVALID_ARGUMENT, message);
	return 2;
}

static int32_t pa_download_refuse(dd_error* err, const char* text)
{
	return pa_download_thrown(err, DD_INVALID_ARGUMENT, false, text);
}

static int32_t pa_download_failed(dd_error* err, dd_status status)
{
	char text[sizeof err->text];
	memcpy(text, err->text, sizeof text);
	return pa_download_thrown(err, status, true, text);
}

static int32_t pa_download_raised(dd_error* err, dd_status status)
{
	char text[sizeof err->text];
	memcpy(text, err->text, sizeof text);
	return pa_download_thrown(err, status, false, text);
}

/* YYYY-MM-DD: 1 when it is not that shape, 2 when it is no date from 1970, else 0 and the date. */
static int32_t pa_parse_date(const char* value, int64_t* y, int32_t* m, int32_t* d)
{
	const size_t len = strlen(value);
	if (len != 10 || value[4] != '-' || value[7] != '-')
	{
		return 1;
	}
	for (size_t i = 0; i < len; ++i)
	{
		if (i != 4 && i != 7 && (value[i] < '0' || value[i] > '9'))
		{
			return 1;
		}
	}
	*y = (value[0] - '0') * 1000 + (value[1] - '0') * 100 + (value[2] - '0') * 10 + (value[3] - '0');
	*m = (value[5] - '0') * 10 + (value[6] - '0');
	*d = (value[8] - '0') * 10 + (value[9] - '0');
	if (*y < 1970 || *m < 1 || *m > 12 || *d < 1)
	{
		return 2;
	}
	static const int32_t days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	const bool leap = (*y % 4 == 0 && *y % 100 != 0) || *y % 400 == 0;
	const int32_t last = *m == 2 && leap ? 29 : days[*m - 1];
	return *d > last ? 2 : 0;
}

/* ---- The fixtures transport ------------------------------------------------------------------------------------ */

typedef struct pa_fixtures
{
	const char* root;
	const dd_allocator* alloc;
} pa_fixtures;

static dd_status pa_fixture_get(void* context, const fg_request* request, fg_response* response, dd_error* err)
{
	const pa_fixtures* fixtures = (const pa_fixtures*)context;
	size_t start = 0;
	for (size_t i = 0; i < request->url.len; ++i)
	{
		if (request->url.p[i] == '/')
		{
			start = i + 1;
		}
	}
	const dd_string filename = dd_string_make(request->url.p + start, request->url.len - start);
	bool unsafe = filename.len == 0;
	for (size_t i = 0; i < filename.len; ++i)
	{
		if (filename.p[i] == '\\' || (i + 1 < filename.len && filename.p[i] == '.' && filename.p[i + 1] == '.'))
		{
			unsafe = true;
		}
	}
	char name[PA_PATH];
	char path[PA_PATH];
	if (unsafe || !pa_copy(name, sizeof name, filename))
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "unsafe fixture filename");
	}
	if (!pa_join(path, fixtures->root, name))
	{
		return pa_fail(err, DD_IO, "fixture path too long");
	}
	if (!pa_path_exists(path))
	{
		response->http_status = 404;
		return DD_OK;
	}
	response->http_status = 200;
	uint8_t* bytes = NULL;
	size_t size = 0;
	dd_status s = pa_read_file(path, fixtures->alloc, &bytes, &size, err);
	if (s != DD_OK)
	{
		return s;
	}
	s = fg_response_append(&response->body, dd_view_u8_make(bytes, size), request->max_bytes, err);
	if (bytes != NULL)
	{
		dd_free(fixtures->alloc, bytes, size + 1);
	}
	return s;
}

/* ---- The clock, from sys ---------------------------------------------------------------------------------------- */

static uint64_t pa_clock_now_ms(void* context)
{
	(void)context;
	return sys_monotonic_ns() / 1000000;
}

static void pa_clock_sleep_ms(void* context, uint32_t ms)
{
	(void)context;
	sys_sleep_ms(ms);
}

static dd_status pa_count_row(void* user, const pa_binance_file* file, const pa_binance_record* record, dd_error* err)
{
	(void)file;
	(void)record;
	(void)err;
	*(uint64_t*)user += 1;
	return DD_OK;
}

/* ---- The window --------------------------------------------------------------------------------------------- */

typedef struct pa_download
{
	const pa_download_config* config;
	const dd_allocator* alloc;
	fg_client* client;
	pa_binance_file spec;
	pa_binance_limits limits;
	bool typed;
	char output[PA_PATH];
	int64_t downloaded;
	int64_t skipped;
	int64_t missing;
} pa_download;

/* One archive: 0 to go on, else 2 with err. */
static int32_t pa_download_one(pa_download* dl, const char* stamp, dd_error* err)
{
	const pa_download_config* config = dl->config;
	dl->spec.date = dd_string_cstr(stamp);
	pa_binance_names names;
	dd_status s = pa_binance_build_names(&dl->spec, &names, err);
	if (s != DD_OK)
	{
		return pa_download_failed(err, s);
	}
	char destination[PA_PATH];
	if (!pa_join(destination, dl->output, names.csv_name))
	{
		return pa_download_refuse(err, "output path too long");
	}
	char line[512];
	/* A directory where the CSV belongs is not a download, present or forced. */
	if (pa_is_directory(destination))
	{
		snprintf(line, sizeof line, "%.400s is a directory, not a downloaded CSV", destination);
		return pa_download_refuse(err, line);
	}
	if (pa_path_exists(destination) && !config->force)
	{
		snprintf(line, sizeof line, "%s already present\n", names.csv_name);
		pa_out(line);
		dl->skipped += 1;
		return 0;
	}
	dd_arena arena;
	dd_arena scratch;
	dd_arena_init_growable(&arena, dl->alloc, PA_DOWNLOAD_ARENA_CHUNK);
	dd_arena_init_growable(&scratch, dl->alloc, PA_DOWNLOAD_ARENA_CHUNK);
	dd_string csv = dd_string_make(NULL, 0);
	int32_t result = 0;
	s = pa_binance_download(dl->client, &dl->spec, &dl->limits, &arena, &scratch, &csv, err);
	if (s == DD_NOT_FOUND && config->skip_missing)
	{
		snprintf(line, sizeof line, "%s unavailable (404)\n", names.zip_name);
		pa_out(line);
		dl->missing += 1;
	}
	else if (s != DD_OK)
	{
		result = pa_download_failed(err, s);
	}
	else
	{
		uint64_t rows = 0;
		if (dl->typed)
		{
			s = pa_binance_parse_csv(&dl->spec, csv, &dl->limits, &scratch, pa_count_row, &rows, err);
		}
		if (s != DD_OK)
		{
			result = pa_download_failed(err, s);
		}
		else if ((s = pa_create_directories(dl->output, err)) != DD_OK ||
		         (s = pa_publish_download(destination, dd_string_bytes(csv), config->force, NULL, NULL, err)) != DD_OK)
		{
			result = pa_download_raised(err, s);
		}
		else
		{
			if (dl->typed)
			{
				snprintf(line, sizeof line, "%s %" PRIu64 " rows, SHA256 verified\n", names.csv_name, rows);
			}
			else
			{
				snprintf(line, sizeof line, "%s %" PRIu64 " raw CSV bytes (schema unchanged), SHA256 verified\n",
				         names.csv_name, (uint64_t)csv.len);
			}
			pa_out(line);
			dl->downloaded += 1;
		}
	}
	dd_arena_free(&scratch);
	dd_arena_free(&arena);
	return result;
}

static int32_t pa_download_window(pa_download* dl, bool monthly, int64_t first, int64_t last, dd_error* err)
{
	int64_t y = 0;
	int32_t m = 0;
	int32_t d = 0;
	pa_civil_from_days(first, &y, &m, &d);
	int64_t current = monthly ? pa_days_from_civil(y, m, 1) : first;
	int32_t files = 0;
	while (current <= last)
	{
		if (++files > PA_DOWNLOAD_MAX_FILES)
		{
			return pa_download_refuse(err, "archive window exceeds 3660 files");
		}
		pa_civil_from_days(current, &y, &m, &d);
		char stamp[16];
		if (monthly)
		{
			snprintf(stamp, sizeof stamp, "%04" PRId64 "-%02" PRId32, y, m);
		}
		else
		{
			snprintf(stamp, sizeof stamp, "%04" PRId64 "-%02" PRId32 "-%02" PRId32, y, m, d);
		}
		const int32_t result = pa_download_one(dl, stamp, err);
		if (result != 0)
		{
			return result;
		}
		if (monthly)
		{
			current = m == 12 ? pa_days_from_civil(y + 1, 1, 1) : pa_days_from_civil(y, m + 1, 1);
		}
		else
		{
			current += 1;
		}
	}
	return 0;
}

int32_t pa_download_binance(const pa_download_config* config, const dd_allocator* alloc, dd_error* err)
{
	pa_fail(err, DD_OK, "");
	const bool klines = strcmp(config->kind, "klines") == 0;
	pa_binance_kind kind = PA_BINANCE_KLINES;
	if (klines)
	{
		kind = PA_BINANCE_KLINES;
	}
	else if (strcmp(config->kind, "trades") == 0)
	{
		kind = PA_BINANCE_TRADES;
	}
	else if (strcmp(config->kind, "aggTrades") == 0)
	{
		kind = PA_BINANCE_AGG_TRADES;
	}
	else if (strcmp(config->kind, "fundingRate") == 0)
	{
		kind = PA_BINANCE_FUNDING_RATE;
	}
	else if (strcmp(config->kind, "metrics") == 0)
	{
		kind = PA_BINANCE_METRICS;
	}
	else
	{
		return pa_download_refuse(err, "unsupported Binance archive kind");
	}
	const bool typed = klines || strcmp(config->kind, "trades") == 0;
	const bool automatic = strcmp(config->period, "auto") == 0;
	const bool monthly = strcmp(config->period, "monthly") == 0 ||
	                     (automatic && (klines || strcmp(config->kind, "fundingRate") == 0));
	if (!automatic && strcmp(config->period, "monthly") != 0 && strcmp(config->period, "daily") != 0)
	{
		return pa_download_refuse(err, "period must be auto, daily or monthly");
	}
	pa_binance_market market = PA_BINANCE_SPOT;
	if (strcmp(config->market, "um") == 0)
	{
		market = PA_BINANCE_UM;
	}
	else if (strcmp(config->market, "cm") == 0)
	{
		market = PA_BINANCE_CM;
	}
	else if (strcmp(config->market, "spot") != 0)
	{
		return pa_download_refuse(err, "market must be um, cm or spot");
	}
	if (config->max_archive_bytes == 0 || config->max_csv_bytes == 0 || config->max_rows == 0)
	{
		return pa_download_refuse(err, "download limits must be positive");
	}
	int64_t fy = 0;
	int32_t fm = 0;
	int32_t fd = 0;
	int64_t ly = 0;
	int32_t lm = 0;
	int32_t ld = 0;
	const int32_t from = pa_parse_date(config->from, &fy, &fm, &fd);
	if (from != 0)
	{
		return pa_download_refuse(err, from == 1 ? "dates must be YYYY-MM-DD" : "invalid archive date");
	}
	const int32_t to = pa_parse_date(config->to, &ly, &lm, &ld);
	if (to != 0)
	{
		return pa_download_refuse(err, to == 1 ? "dates must be YYYY-MM-DD" : "invalid archive date");
	}
	const int64_t first = pa_days_from_civil(fy, fm, fd);
	const int64_t last = pa_days_from_civil(ly, lm, ld);
	if (last < first)
	{
		return pa_download_refuse(err, "--to precedes --from");
	}
	const int64_t archive_count = monthly ? (ly - fy) * 12 + lm - fm + 1 : last - first + 1;
	if (archive_count > PA_DOWNLOAD_MAX_FILES)
	{
		return pa_download_refuse(err, "archive window exceeds 3660 files");
	}

	pa_download* dl = (pa_download*)dd_alloc(alloc, sizeof *dl);
	if (dl == NULL)
	{
		return pa_download_refuse(err, "out of memory");
	}
	memset(dl, 0, sizeof *dl);
	dl->config = config;
	dl->alloc = alloc;
	dl->typed = typed;
	bool fits = true;
	if (config->output[0] != '\0')
	{
		fits = pa_copy(dl->output, sizeof dl->output, dd_string_cstr(config->output));
	}
	else
	{
		char base[PA_PATH];
		char folder[PA_PATH];
		if (klines)
		{
			fits = pa_join(base, "data", "klines") && pa_join(folder, base, config->symbol) &&
			       pa_join(dl->output, folder, config->interval);
		}
		else if (strcmp(config->kind, "trades") == 0)
		{
			fits = pa_join(dl->output, "data", "raw");
		}
		else
		{
			fits = pa_join(base, "data", config->kind) && pa_join(dl->output, base, config->symbol);
		}
	}
	dl->spec.market = market;
	dl->spec.kind = kind;
	dl->spec.period = monthly ? PA_BINANCE_MONTHLY : PA_BINANCE_DAILY;
	dl->spec.symbol = dd_string_cstr(config->symbol);
	dl->spec.interval = dd_string_cstr(klines ? config->interval : "");
	dl->limits.max_archive_bytes = config->max_archive_bytes;
	dl->limits.max_csv_bytes = config->max_csv_bytes;
	dl->limits.max_rows = config->max_rows;

	int32_t result = 0;
	pa_fixtures fixtures = {config->fixtures, alloc};
	fg_transport transport;
	memset(&transport, 0, sizeof transport);
	bool network = false;
	if (!fits)
	{
		result = pa_download_refuse(err, "output path too long");
	}
	else if (config->fixtures[0] != '\0')
	{
		transport.get = pa_fixture_get;
		transport.ctx = &fixtures;
	}
	else
	{
		const dd_status s = pa_transport_open(alloc, &transport, err);
		if (s != DD_OK)
		{
			result = pa_download_failed(err, s);
		}
		network = s == DD_OK;
	}
	if (result == 0)
	{
		fg_client_config client_config;
		memset(&client_config, 0, sizeof client_config);
		client_config.transport = &transport;
		client_config.clock.now_ms = pa_clock_now_ms;
		client_config.clock.sleep_ms = pa_clock_sleep_ms;
		client_config.user_agent = dd_string_cstr("price-app/1.0");
		client_config.max_response_bytes = config->max_archive_bytes;
		client_config.timeout_ms = 600000;
		const dd_status s = fg_client_create(&client_config, alloc, &dl->client, err);
		if (s != DD_OK)
		{
			result = pa_download_failed(err, s);
		}
	}
	if (result == 0)
	{
		result = pa_download_window(dl, monthly, first, last, err);
	}
	if (result == 0)
	{
		char line[160];
		snprintf(line, sizeof line, "downloaded %" PRId64 ", already had %" PRId64 ", unavailable %" PRId64 "\n",
		         dl->downloaded, dl->skipped, dl->missing);
		pa_out(line);
		pa_fail(err, DD_OK, "");
		result = dl->downloaded > 0 || dl->skipped > 0 ? 0 : 2;
	}
	fg_client_destroy(dl->client, alloc);
	if (network)
	{
		pa_transport_close(&transport, alloc);
	}
	dd_free(alloc, dl, sizeof *dl);
	return result;
}
