/* storage_bench.c - the SPQB bar file against libcandledb: writes one series both ways, then scans either, streamed or
   materialised, fingerprinting every bar, so tests/storage.ps1 can check the two hold the same bytes. */

#include "bars.h"
#include "common.h"

#include "candledb.h"
#include "candledb_os.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/heap.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/time.h"

#include <inttypes.h>
#include <stdio.h>

enum
{
	BENCH_CHUNK = 1024,
	BENCH_BATCH = 32768,
	BENCH_VALUE = (int)sizeof(pa_bar) - 8
};

static const uint64_t BENCH_SYMBOL = 1;

/* A failure's words, for main to print. */
typedef struct bench
{
	const dd_allocator* alloc;
	cdb_os os;
	char error[512];
} bench;

static int fail(bench* b, const char* text)
{
	snprintf(b->error, sizeof b->error, "%s", text);
	return 2;
}

static int fail_status(bench* b, const dd_error* err)
{
	snprintf(b->error, sizeof b->error, "libcandledb: %s", err->text[0] != '\0' ? err->text : "failed");
	return 2;
}

static double elapsed_ms(uint64_t start)
{
	return (double)(sys_monotonic_ns() - start) / 1e6;
}

static uint64_t file_bytes(const char* path)
{
	sys_path_state state;
	memset(&state, 0, sizeof state);
	if (sys_path_state_get(dd_string_cstr(path), &state, NULL) != DD_OK)
	{
		return 0;
	}
	return state.size;
}

/* The decimal digits that are the whole of text, at most max. */
static bool parse_count(const char* text, uint64_t max, uint64_t* out)
{
	int64_t v = 0;
	if (!pa_parse_i64(dd_string_cstr(text), &v) || v < 0 || (uint64_t)v > max)
	{
		return false;
	}
	*out = (uint64_t)v;
	return true;
}

static dd_status open_store(bench* b, const char* path, uint32_t cache, bool readonly, cdb_db** out, dd_error* err)
{
	cdb_config config;
	memset(&config, 0, sizeof config);
	config.host = cdb_os_host(&b->os);
	config.path = dd_string_cstr(path);
	config.cache_pages = cache;
	config.readonly = readonly;
	return cdb_db_create(&config, b->alloc, out, err);
}

static void synthesize(pa_series* series, size_t count, bool* ok)
{
	for (size_t i = 0; i < count && *ok; ++i)
	{
		pa_bar bar;
		memset(&bar, 0, sizeof bar);
		bar.time = INT64_C(1577836800000) + (int64_t)i * 60000;
		bar.open = 1000 + 20 * sin((double)i * 0.017);
		bar.close = bar.open + sin((double)i * 0.31);
		bar.high = pa_max(bar.open, bar.close) + 0.5;
		bar.low = pa_min(bar.open, bar.close) - 0.5;
		bar.volume = (double)(100 + i % 37);
		bar.quote = bar.volume * bar.close;
		bar.buy_volume = (double)(40 + i % 31);
		bar.trades = (int32_t)(20 + i % 17);
		*ok = pa_series_push(series, &bar);
	}
}

static int write_store(bench* b, const pa_series* series, const char* path)
{
	cdb_db* db = NULL;
	cdb_batch* batch = NULL;
	cdb_batch_config config = {b->alloc, BENCH_BATCH, (uint32_t)BENCH_BATCH * (uint32_t)sizeof(pa_bar)};
	dd_error err = {DD_OK, {0}};
	int code = 0;
	if (open_store(b, path, 64, false, &db, &err) != DD_OK)
	{
		return fail_status(b, &err);
	}
	if (cdb_batch_create(&config, b->alloc, &batch) != DD_OK)
	{
		cdb_db_destroy(db, b->alloc);
		return fail(b, "out of memory");
	}
	{
		const dd_view_u8 symbol = pa_bytes(series->symbol, strlen(series->symbol));
		const dd_view_u8 interval = {(const uint8_t*)&series->interval_ms, sizeof series->interval_ms};
		if (cdb_batch_put_meta(batch, dd_string_cstr("symbol"), symbol) != DD_OK ||
		    cdb_batch_put_meta(batch, dd_string_cstr("interval_ms"), interval) != DD_OK)
		{
			code = fail(b, "libcandledb: the metadata was refused");
		}
	}
	for (size_t i = 0; code == 0 && i < series->count; ++i)
	{
		const pa_bar* bar = &series->bars[i];
		const dd_view_u8 value = {(const uint8_t*)bar + 8, (size_t)BENCH_VALUE};
		if (cdb_batch_put(batch, BENCH_SYMBOL, (uint64_t)bar->time, 0, value, 0) != DD_OK)
		{
			code = fail(b, "libcandledb: a bar was refused");
		}
		else if ((i + 1) % BENCH_BATCH == 0 || i + 1 == series->count)
		{
			if (cdb_write(db, batch, 0, &err) != DD_OK)
			{
				code = fail_status(b, &err);
			}
			cdb_batch_clear(batch);
		}
	}
	cdb_batch_destroy(batch, b->alloc);
	cdb_db_destroy(db, b->alloc);
	return code;
}

static int create(bench* b, int argc, char** argv, const char* spqb, const char* spike)
{
	pa_series series;
	dd_error err = {DD_OK, {0}};
	bool source_file = false;
	bool ok = true;
	uint64_t start = 0;
	double spqb_ms = 0.0;
	int code = 0;
	if (pa_path_exists(spqb) || pa_path_exists(spike))
	{
		return fail(b, "refusing to replace benchmark files");
	}
	if (pa_create_directories(argv[2], &err) != DD_OK)
	{
		return fail(b, err.text);
	}
	pa_series_init(&series, b->alloc);
	snprintf(series.symbol, sizeof series.symbol, "%s", "ETHUSDT");
	series.interval_ms = 60000;
	source_file = argc > 3 && pa_path_exists(argv[3]) && !pa_is_directory(argv[3]);
	if (source_file)
	{
		if (pa_read_bars(argv[3], &series, &err) != DD_OK)
		{
			code = fail(b, err.text);
		}
		else if (series.generic)
		{
			code = fail(b, "storage comparison supports SPQB v1 only; SPQB v2 market metadata must not be discarded");
		}
	}
	else
	{
		uint64_t count = 3461760;
		if (argc > 3 && !parse_count(argv[3], UINT64_MAX >> 1, &count))
		{
			code = fail(b, "benchmark count must be a number");
		}
		else if (count > 10000000 || count == 0)
		{
			code = fail(b, "benchmark count must be 1..10000000");
		}
		else
		{
			synthesize(&series, (size_t)count, &ok);
			if (!ok)
			{
				code = fail(b, "out of memory");
			}
		}
	}
	if (code == 0)
	{
		start = sys_monotonic_ns();
		if (pa_write_bars(spqb, &series, &err) != DD_OK)
		{
			code = fail(b, err.text);
		}
		spqb_ms = elapsed_ms(start);
	}
	if (code == 0)
	{
		start = sys_monotonic_ns();
		code = write_store(b, &series, spike);
	}
	if (code == 0)
	{
		const double spike_ms = elapsed_ms(start);
		pa_text line;
		pa_text_init(&line, b->alloc);
		pa_text_cstr(&line, "source=");
		pa_text_cstr(&line, source_file ? "market-file" : "synthetic");
		pa_text_cstr(&line, ",records=");
		pa_text_u64(&line, series.count);
		pa_text_cstr(&line, ",spqb_write_ms=");
		pa_text_g(&line, spqb_ms);
		pa_text_cstr(&line, ",spike_durable_write_ms=");
		pa_text_g(&line, spike_ms);
		pa_text_cstr(&line, ",spqb_bytes=");
		pa_text_u64(&line, file_bytes(spqb));
		pa_text_cstr(&line, ",spike_bytes=");
		pa_text_u64(&line, file_bytes(spike));
		pa_text_char(&line, '\n');
		pa_out(pa_text_c(&line));
		pa_text_free(&line);
	}
	pa_series_free(&series);
	return code;
}

/* What a scan gathers: every bar's fingerprint, and with materialize every bar first. */
typedef struct scan
{
	pa_hasher hash;
	size_t count;
	pa_bar* collected;
	size_t collected_count;
	size_t collected_cap;
	bool materialize;
	const dd_allocator* alloc;
} scan;

static void consume(scan* s, const pa_bar* bar)
{
	pa_hasher_feed(&s->hash, bar, sizeof *bar);
	s->count += 1;
}

static bool collect(scan* s, const pa_bar* bar)
{
	if (!pa_reserve(s->alloc, (void**)&s->collected, &s->collected_cap, s->collected_count + 1, sizeof(pa_bar)))
	{
		return false;
	}
	s->collected[s->collected_count] = *bar;
	s->collected_count += 1;
	return true;
}

static int scan_spqb_stream(bench* b, scan* s, const char* path)
{
	sys_file file = {0};
	sys_open_mode mode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_READ, 0, true};
	dd_error err = {DD_OK, {0}};
	uint8_t word[4] = {0};
	size_t done = 0;
	uint32_t version = 0;
	uint32_t symbol_len = 0;
	uint64_t offset = 0;
	pa_bar* buffer = NULL;
	int code = 0;
	if (sys_file_open(dd_string_cstr(path), mode, &file, &err) != DD_OK)
	{
		return fail(b, "storage comparison supports SPQB v1 only");
	}
	if (sys_file_read_at(&file, 4, (dd_slice_u8){word, 4}, &done, &err) != DD_OK || done != 4)
	{
		code = fail(b, "storage comparison supports SPQB v1 only");
	}
	if (code == 0)
	{
		memcpy(&version, word, 4);
		if (version != 1)
		{
			code = fail(b, "storage comparison supports SPQB v1 only");
		}
	}
	if (code == 0)
	{
		if (sys_file_read_at(&file, 24, (dd_slice_u8){word, 4}, &done, &err) != DD_OK || done != 4)
		{
			code = fail(b, "invalid SPQB header");
		}
		else
		{
			memcpy(&symbol_len, word, 4);
			if (symbol_len > 64)
			{
				code = fail(b, "invalid SPQB header");
			}
		}
	}
	if (code == 0)
	{
		buffer = (pa_bar*)dd_alloc(b->alloc, sizeof(pa_bar) * BENCH_CHUNK);
		if (buffer == NULL)
		{
			code = fail(b, "out of memory");
		}
	}
	offset = 28 + (uint64_t)symbol_len;
	while (code == 0)
	{
		const dd_slice_u8 out = {(uint8_t*)buffer, sizeof(pa_bar) * BENCH_CHUNK};
		if (sys_file_read_at(&file, offset, out, &done, &err) != DD_OK)
		{
			code = fail(b, err.text);
		}
		else if (done == 0)
		{
			break;
		}
		else if (done % sizeof(pa_bar) != 0)
		{
			code = fail(b, "truncated SPQB record");
		}
		else
		{
			for (size_t i = 0; i < done / sizeof(pa_bar); ++i)
			{
				consume(s, &buffer[i]);
			}
			offset += done;
		}
	}
	dd_free(b->alloc, buffer, sizeof(pa_bar) * BENCH_CHUNK);
	sys_file_close(&file);
	return code;
}

static int scan_spike(bench* b, scan* s, const char* path, uint32_t cache)
{
	cdb_db* db = NULL;
	cdb_iter* it = NULL;
	cdb_record* records = NULL;
	dd_error err = {DD_OK, {0}};
	uint64_t expected = 0;
	size_t seen = 0;
	int code = 0;
	if (open_store(b, path, cache, true, &db, &err) != DD_OK)
	{
		return fail_status(b, &err);
	}
	if (cdb_count(db, BENCH_SYMBOL, &expected, &err) != DD_OK)
	{
		code = fail_status(b, &err);
	}
	if (code == 0 && s->materialize && expected != 0 &&
	    !pa_reserve(s->alloc, (void**)&s->collected, &s->collected_cap, (size_t)expected, sizeof(pa_bar)))
	{
		code = fail(b, "out of memory");
	}
	if (code == 0)
	{
		const cdb_scan request = {{&BENCH_SYMBOL, 1}, 0, UINT64_MAX, 0};
		if (cdb_iter_create(db, &request, b->alloc, &it, &err) != DD_OK)
		{
			code = fail(b, "spike scan failed");
		}
	}
	if (code == 0)
	{
		records = (cdb_record*)dd_alloc(b->alloc, sizeof(cdb_record) * BENCH_CHUNK);
		if (records == NULL)
		{
			code = fail(b, "out of memory");
		}
	}
	while (code == 0)
	{
		const size_t n = cdb_iter_next_batch(it, (cdb_record_slice){records, BENCH_CHUNK});
		if (n == 0)
		{
			break;
		}
		for (size_t i = 0; code == 0 && i < n; ++i)
		{
			pa_bar bar;
			if (records[i].value.len != (size_t)BENCH_VALUE || records[i].seq != 0)
			{
				code = fail(b, "invalid spike bar");
				break;
			}
			memset(&bar, 0, sizeof bar);
			bar.time = (int64_t)records[i].time;
			memcpy((uint8_t*)&bar + 8, records[i].value.p, (size_t)BENCH_VALUE);
			if (s->materialize)
			{
				if (!collect(s, &bar))
				{
					code = fail(b, "out of memory");
				}
			}
			else
			{
				consume(s, &bar);
			}
			seen += 1;
		}
	}
	if (code == 0 && (cdb_iter_status(it, NULL) != DD_OK || seen != expected))
	{
		code = fail(b, "incomplete spike scan");
	}
	dd_free(b->alloc, records, sizeof(cdb_record) * BENCH_CHUNK);
	cdb_iter_destroy(it, b->alloc);
	cdb_db_destroy(db, b->alloc);
	return code;
}

static int scan_files(bench* b, char** argv, const char* spqb, const char* spike)
{
	const char* format = argv[3];
	const char* mode = argv[5];
	uint64_t cache = 0;
	scan s;
	uint64_t start = 0;
	int code = 0;
	memset(&s, 0, sizeof s);
	s.hash = pa_hasher_make();
	s.alloc = b->alloc;
	if (!parse_count(argv[4], UINT32_MAX, &cache))
	{
		return fail(b, "cache pages must be a number");
	}
	s.materialize = strcmp(mode, "materialize") == 0;
	if (cache < 16 || cache > 16384)
	{
		return fail(b, "cache pages must be 16..16384");
	}
	if (!s.materialize && strcmp(mode, "stream") != 0)
	{
		return fail(b, "invalid scan mode");
	}
	start = sys_monotonic_ns();
	if (strcmp(format, "spqb") == 0)
	{
		if (s.materialize)
		{
			pa_series series;
			dd_error err = {DD_OK, {0}};
			pa_series_init(&series, b->alloc);
			if (pa_read_bars(spqb, &series, &err) != DD_OK)
			{
				code = fail(b, err.text);
			}
			else if (series.generic)
			{
				code = fail(b, "storage comparison supports SPQB v1 only");
			}
			else
			{
				s.collected = series.bars;
				s.collected_count = series.count;
				s.collected_cap = series.cap;
				series.bars = NULL;
				series.count = 0;
				series.cap = 0;
			}
			pa_series_free(&series);
		}
		else
		{
			code = scan_spqb_stream(b, &s, spqb);
		}
	}
	else if (strcmp(format, "spike") == 0)
	{
		code = scan_spike(b, &s, spike, (uint32_t)cache);
	}
	else
	{
		code = fail(b, "format must be spqb or spike");
	}
	for (size_t i = 0; code == 0 && i < s.collected_count; ++i)
	{
		consume(&s, &s.collected[i]);
	}
	dd_free(b->alloc, s.collected, s.collected_cap * sizeof(pa_bar));
	if (code == 0)
	{
		const double ms = elapsed_ms(start);
		sys_memory_usage usage;
		char hex[17];
		pa_text line;
		memset(&usage, 0, sizeof usage);
		if (!sys_memory_usage_now(&usage))
		{
			return fail(b, "process memory query failed");
		}
		pa_hex64(s.hash.h, hex);
		pa_text_init(&line, b->alloc);
		pa_text_cstr(&line, "format=");
		pa_text_cstr(&line, format);
		pa_text_cstr(&line, ",mode=");
		pa_text_cstr(&line, mode);
		pa_text_cstr(&line, ",cache_pages=");
		pa_text_u64(&line, cache);
		pa_text_cstr(&line, ",records=");
		pa_text_u64(&line, s.count);
		pa_text_cstr(&line, ",hash=");
		pa_text_cstr(&line, hex);
		pa_text_cstr(&line, ",ms=");
		pa_text_g(&line, ms);
		pa_text_cstr(&line, ",peak_rss_bytes=");
		pa_text_i64(&line, usage.peak_working_set);
		pa_text_cstr(&line, ",file_bytes=");
		pa_text_u64(&line, file_bytes(strcmp(format, "spqb") == 0 ? spqb : spike));
		pa_text_char(&line, '\n');
		pa_out(pa_text_c(&line));
		pa_text_free(&line);
	}
	return code;
}

int main(int argc, char** argv)
{
	bench b;
	char spqb[PA_PATH];
	char spike[PA_PATH];
	int code = 0;
	memset(&b, 0, sizeof b);
	b.alloc = sys_heap_allocator();
	b.os.alloc = b.alloc;
	if (argc < 3)
	{
		code = fail(
			&b, "storage_bench create ROOT [COUNT|SPQB_FILE] | scan ROOT spqb|spike CACHE_PAGES materialize|stream");
	}
	else if (!pa_join(spqb, argv[2], "bars.bin") || !pa_join(spike, argv[2], "bars.spike"))
	{
		code = fail(&b, "ROOT is too long");
	}
	else if (strcmp(argv[1], "create") == 0)
	{
		code = create(&b, argc, argv, spqb, spike);
	}
	else if (strcmp(argv[1], "scan") != 0 || argc != 6)
	{
		code = fail(&b, "invalid scan arguments");
	}
	else
	{
		code = scan_files(&b, argv, spqb, spike);
	}
	if (code != 0)
	{
		pa_err(b.error);
		pa_err("\n");
	}
	return code;
}
