/* binance_tests.c - Binance's archives offline: names, SHA-256, the ZIP reader over stored, deflated and ZIP64
   archives, the typed CSV records, HTTP outcomes and date windows, through a transport that replays fixed responses.
   The CSV fixtures are in the folder --data names. */

#include "binance.h"

#include "dd_test.h"

#include <stdio.h>
#include <string.h>
#include <zlib.h>

/* The Unix types a test archive's members are written as. */
#define MEMBER_REGULAR 0100000u
#define MEMBER_DIRECTORY 0040000u
#define MEMBER_SYMLINK 0120000u

/* What a test builds its archives in: one arena for them all, and scratch for the parser. */
typedef struct kit
{
	dd_test* t;
	dd_arena arena;
	dd_arena scratch;
} kit;

static void kit_open(kit* k, dd_test* t)
{
	k->t = t;
	dd_arena_init_growable(&k->arena, t->alloc, (size_t)1 << 20);
	dd_arena_init_growable(&k->scratch, t->alloc, (size_t)1 << 16);
}

static void kit_close(kit* k)
{
	DD_EXPECT(k->t, !k->arena.failed);
	dd_arena_free(&k->scratch);
	dd_arena_free(&k->arena);
}

static dd_view_u8 bytes_of(const char* s)
{
	return dd_view_u8_make((const uint8_t*)s, strlen(s));
}

static dd_view_u8 bytes_view(const dd_memory_file* m)
{
	return dd_memory_file_bytes(m);
}

static dd_string as_text(dd_view_u8 v)
{
	return dd_string_make(v.p, v.len);
}

static bool same_bytes(dd_view_u8 a, dd_view_u8 b)
{
	return a.len == b.len && (a.len == 0 || memcmp(a.p, b.p, a.len) == 0);
}

static void flip(uint8_t* p, size_t at, uint32_t mask)
{
	if (p == NULL)
	{
		return;
	}
	p[at] = (uint8_t)(p[at] ^ mask);
}

static dd_view_u8 fixture(kit* k, const char* name)
{
	return dd_test_fixture(k->t, name);
}

static pa_binance_file file_spec(pa_binance_market market, pa_binance_kind kind, pa_binance_period period,
                                 const char* date)
{
	pa_binance_file f;
	memset(&f, 0, sizeof f);
	f.market = market;
	f.kind = kind;
	f.period = period;
	f.symbol = dd_string_cstr(market == PA_BINANCE_CM ? "BTCUSD_PERP" : "ETHUSDT");
	f.interval = dd_string_cstr(kind == PA_BINANCE_KLINES ? "1m" : "");
	f.date = dd_string_cstr(date);
	return f;
}

static bool names_of(kit* k, const pa_binance_file* f, pa_binance_names* out)
{
	dd_error err = {DD_OK, {0}};
	return DD_EXPECT_OK(k->t, pa_binance_build_names(f, out, &err));
}

/* ---- Building archives --------------------------------------------------------------------------------------- */

typedef struct member
{
	const char* name;
	dd_view_u8 data;
	uint32_t type;
} member;

static dd_memory_file buffer(kit* k)
{
	dd_memory_file m;
	dd_memory_file_growable(&m, &k->arena);
	return m;
}

static void put(kit* k, dd_memory_file* b, const void* data, size_t len)
{
	if (len != 0 && dd_memory_file_write_at(b, b->len, dd_view_u8_make((const uint8_t*)data, len)) != DD_OK)
	{
		(void)DD_EXPECT(k->t, false);
	}
}

static void put16(kit* k, dd_memory_file* b, uint64_t value)
{
	uint8_t bytes[2];
	bytes[0] = (uint8_t)(value & 0xffu);
	bytes[1] = (uint8_t)((value >> 8) & 0xffu);
	put(k, b, bytes, sizeof bytes);
}

static void put32(kit* k, dd_memory_file* b, uint64_t value)
{
	put16(k, b, value & 0xffffu);
	put16(k, b, (value >> 16) & 0xffffu);
}

static void put64(kit* k, dd_memory_file* b, uint64_t value)
{
	put32(k, b, value & 0xffffffffu);
	put32(k, b, value >> 32);
}

/* Raw deflate, as a ZIP member holds it. */
static dd_memory_file deflated(kit* k, dd_view_u8 data)
{
	dd_memory_file out = buffer(k);
	uint8_t block[8192];
	z_stream z;
	int rc = Z_OK;
	memset(&z, 0, sizeof z);
	if (!DD_EXPECT(k->t,
	               deflateInit2(&z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) == Z_OK))
	{
		return out;
	}
	z.next_in = (Bytef*)(uintptr_t)data.p;
	z.avail_in = (uInt)data.len;
	do
	{
		z.next_out = block;
		z.avail_out = (uInt)sizeof block;
		rc = deflate(&z, Z_FINISH);
		if (rc != Z_OK && rc != Z_STREAM_END)
		{
			(void)DD_EXPECT(k->t, false);
			break;
		}
		put(k, &out, block, sizeof block - z.avail_out);
	} while (rc != Z_STREAM_END);
	(void)deflateEnd(&z);
	return out;
}

/* A ustar archive: no ZIP at all. */
static dd_memory_file make_tar(kit* k, const member* members, size_t count)
{
	static const uint8_t zeros[1024] = {0};
	dd_memory_file out = buffer(k);
	for (size_t i = 0; i < count; ++i)
	{
		char header[512];
		uint32_t sum = 0;
		memset(header, 0, sizeof header);
		(void)snprintf(header, 100, "%.99s", members[i].name);
		(void)snprintf(header + 100, 8, "%07o", 0644u);
		(void)snprintf(header + 108, 8, "%07o", 0u);
		(void)snprintf(header + 116, 8, "%07o", 0u);
		(void)snprintf(header + 124, 12, "%011lo", (unsigned long)members[i].data.len);
		(void)snprintf(header + 136, 12, "%011o", 0u);
		memset(header + 148, ' ', 8);
		header[156] = '0';
		memcpy(header + 257, "ustar", 6);
		header[263] = '0';
		header[264] = '0';
		for (size_t j = 0; j < sizeof header; ++j)
		{
			sum += (uint8_t)header[j];
		}
		(void)snprintf(header + 148, 8, "%06o", sum);
		header[155] = ' ';
		put(k, &out, header, sizeof header);
		put(k, &out, members[i].data.p, members[i].data.len);
		put(k, &out, zeros, (512 - members[i].data.len % 512) % 512);
	}
	put(k, &out, zeros, sizeof zeros);
	return out;
}

/* A ZIP of the members, stored or deflated, and with ZIP64 records throughout where deflate is 2. Each member is
   written as a stream, as streaming writers write them - a local header without its CRC or sizes, the data, then a
   data descriptor holding them - or, without descriptor, with them in the local header. */
static dd_memory_file make_zip(kit* k, const member* members, size_t count, int deflate, bool descriptor)
{
	dd_memory_file out = buffer(k);
	dd_memory_file directory = buffer(k);
	const bool zip64 = deflate == 2;
	size_t start = 0;
	for (size_t i = 0; i < count; ++i)
	{
		const member* m = &members[i];
		const dd_view_u8 data = m->type == MEMBER_REGULAR   ? m->data
		                        : m->type == MEMBER_SYMLINK ? bytes_of("elsewhere.csv")
		                                                    : dd_view_u8_make(NULL, 0);
		const uint32_t method = deflate != 0 && m->type == MEMBER_REGULAR ? 8u : 0u;
		const uint32_t version = zip64 ? 45u : method != 0 ? 20u : 10u;
		const uint32_t flags = descriptor ? 0x0008u : 0u;
		const uint32_t crc = (uint32_t)crc32_z(0, data.p, data.len);
		const uint32_t permissions = m->type == MEMBER_DIRECTORY ? 0755u : m->type == MEMBER_SYMLINK ? 0777u : 0644u;
		const size_t offset = out.len;
		char name[300];
		const int name_len = snprintf(name, sizeof name, "%s%s", m->name, m->type == MEMBER_DIRECTORY ? "/" : "");
		const size_t name_bytes = name_len > 0 ? (size_t)name_len : 0;
		dd_memory_file packed = buffer(k);
		dd_view_u8 bytes = data;
		if (method != 0)
		{
			packed = deflated(k, data);
			bytes = bytes_view(&packed);
		}

		put(k, &out, "PK\003\004", 4);
		put16(k, &out, version);
		put16(k, &out, flags);
		put16(k, &out, method);
		put16(k, &out, 0);
		put16(k, &out, 0x21); /* 1980-01-01 */
		put32(k, &out, descriptor ? 0 : crc);
		put32(k, &out, zip64 ? UINT32_MAX : descriptor ? 0 : bytes.len);
		put32(k, &out, zip64 ? UINT32_MAX : descriptor ? 0 : data.len);
		put16(k, &out, name_bytes);
		put16(k, &out, zip64 ? 20 : 0);
		put(k, &out, name, name_bytes);
		if (zip64)
		{
			put16(k, &out, 1);
			put16(k, &out, 16);
			put64(k, &out, descriptor ? 0 : data.len);
			put64(k, &out, descriptor ? 0 : bytes.len);
		}
		put(k, &out, bytes.p, bytes.len);
		if (descriptor)
		{
			put(k, &out, "PK\007\010", 4);
			put32(k, &out, crc);
			if (zip64)
			{
				put64(k, &out, bytes.len);
				put64(k, &out, data.len);
			}
			else
			{
				put32(k, &out, bytes.len);
				put32(k, &out, data.len);
			}
		}

		put(k, &directory, "PK\001\002", 4);
		put16(k, &directory, 3u << 8 | version); /* made by Unix */
		put16(k, &directory, version);
		put16(k, &directory, flags);
		put16(k, &directory, method);
		put16(k, &directory, 0);
		put16(k, &directory, 0x21);
		put32(k, &directory, crc);
		put32(k, &directory, zip64 ? UINT32_MAX : bytes.len);
		put32(k, &directory, zip64 ? UINT32_MAX : data.len);
		put16(k, &directory, name_bytes);
		put16(k, &directory, zip64 ? 20 : 0);
		put16(k, &directory, 0); /* comment */
		put16(k, &directory, 0); /* disk */
		put16(k, &directory, 0); /* internal attributes */
		put32(k, &directory, (uint64_t)(m->type | permissions) << 16 | (m->type == MEMBER_DIRECTORY ? 0x10u : 0u));
		put32(k, &directory, offset);
		put(k, &directory, name, name_bytes);
		if (zip64)
		{
			put16(k, &directory, 1);
			put16(k, &directory, 16);
			put64(k, &directory, data.len);
			put64(k, &directory, bytes.len);
		}
	}
	start = out.len;
	put(k, &out, directory.p, directory.len);
	if (zip64)
	{
		const size_t record = out.len;
		put(k, &out, "PK\006\006", 4);
		put64(k, &out, 44);
		put16(k, &out, 3u << 8 | 45u);
		put16(k, &out, 45);
		put32(k, &out, 0);
		put32(k, &out, 0);
		put64(k, &out, count);
		put64(k, &out, count);
		put64(k, &out, directory.len);
		put64(k, &out, start);
		put(k, &out, "PK\006\007", 4);
		put32(k, &out, 0);
		put64(k, &out, record);
		put32(k, &out, 1);
	}
	put(k, &out, "PK\005\006", 4);
	put16(k, &out, 0);
	put16(k, &out, 0);
	put16(k, &out, count);
	put16(k, &out, count);
	put32(k, &out, directory.len);
	put32(k, &out, start);
	put16(k, &out, 0);
	return out;
}

static dd_memory_file make_archive(kit* k, const member* members, size_t count, int deflate, bool tar)
{
	return tar ? make_tar(k, members, count) : make_zip(k, members, count, deflate, true);
}

static dd_memory_file zip_csv_as(kit* k, const pa_binance_file* f, dd_view_u8 csv, int deflate, bool descriptor)
{
	pa_binance_names names;
	member m;
	if (!names_of(k, f, &names))
	{
		return buffer(k);
	}
	m.name = names.csv_name;
	m.data = csv;
	m.type = MEMBER_REGULAR;
	return make_zip(k, &m, 1, deflate, descriptor);
}

static dd_memory_file zip_csv(kit* k, const pa_binance_file* f, dd_view_u8 csv, int deflate)
{
	return zip_csv_as(k, f, csv, deflate, true);
}

/* A .CHECKSUM sidecar for zip: its SHA-256 in lowercase hex, two spaces, the name and a newline. */
static dd_memory_file digest(kit* k, dd_view_u8 zip, const char* name)
{
	uint8_t bytes[32];
	char text[256];
	dd_memory_file out = buffer(k);
	dd_error err = {DD_OK, {0}};
	if (!DD_EXPECT_OK(k->t, pa_sha256(zip, bytes, &err)))
	{
		return out;
	}
	for (size_t i = 0; i < sizeof bytes; ++i)
	{
		(void)snprintf(text + 2 * i, 3, "%02x", bytes[i]);
	}
	(void)snprintf(text + 64, sizeof text - 64, "  %s\n", name);
	put(k, &out, text, strlen(text));
	return out;
}

/* ---- A transport that replays ------------------------------------------------------------------------------ */

typedef struct step
{
	const char* url;
	dd_view_u8 body;
	int32_t http;
	dd_status status;
} step;

typedef struct mock
{
	dd_test* t;
	step* steps;
	size_t count;
	size_t next;
	size_t max_bytes;
} mock;

static dd_status replay(void* ctx, const fg_request* r, fg_response* out, dd_error* e)
{
	mock* m = (mock*)ctx;
	const step* s = NULL;
	dd_status st;
	if (!DD_EXPECT(m->t, m->next < m->count))
	{
		return dd_fail(e, DD_IO, dd_string_cstr("unexpected request"));
	}
	s = &m->steps[m->next++];
	DD_EXPECT(m->t, dd_string_eq(r->url, dd_string_cstr(s->url)));
	DD_EXPECT(m->t, r->body.len == 0);
	DD_EXPECT_EQ_U64(m->t, m->max_bytes, r->max_bytes);
	for (size_t i = 0; i < r->headers.len; ++i)
	{
		DD_EXPECT(m->t, !fg_ascii_iequal(r->headers.p[i].name, "Cookie"));
		DD_EXPECT(m->t, !fg_ascii_iequal(r->headers.p[i].name, "Authorization"));
	}
	out->http_status = s->http;
	st = fg_response_append(&out->body, s->body, r->max_bytes, e);
	if (st != DD_OK)
	{
		return st;
	}
	return s->status != DD_OK ? dd_fail(e, s->status, dd_string_cstr("mock transport failed")) : DD_OK;
}

static uint64_t clock_now(void* ctx)
{
	(void)ctx;
	return 0;
}

static void clock_sleep(void* ctx, uint32_t ms)
{
	(void)ctx;
	(void)ms;
}

typedef struct replayer
{
	mock m;
	fg_transport transport;
	fg_client* client;
} replayer;

static bool replayer_open(dd_test* t, replayer* r, step* steps, size_t count, size_t max_bytes)
{
	fg_client_config config;
	dd_error err = {DD_OK, {0}};
	r->m.t = t;
	r->m.steps = steps;
	r->m.count = count;
	r->m.next = 0;
	r->m.max_bytes = max_bytes != 0 ? max_bytes : (size_t)FG_DEFAULT_MAX_RESPONSE;
	r->transport.get = replay;
	r->transport.post = NULL;
	r->transport.ctx = &r->m;
	r->client = NULL;
	memset(&config, 0, sizeof config);
	config.transport = &r->transport;
	config.clock.now_ms = clock_now;
	config.clock.sleep_ms = clock_sleep;
	config.user_agent = dd_string_cstr("binance-offline-tests");
	config.max_response_bytes = max_bytes;
	return DD_EXPECT_OK(t, fg_client_create(&config, t->alloc, &r->client, &err));
}

static void replayer_close(dd_test* t, replayer* r)
{
	fg_client_destroy(r->client, t->alloc);
	r->client = NULL;
}

/* ---- Records ------------------------------------------------------------------------------------------------- */

typedef struct result
{
	dd_test* t;
	size_t count;
	pa_binance_record last; /* its views are gone once the callback returns: the scalars alone are read */
	char decimal[300];
	char asset[300];
	char date[11];
	dd_status failure;
} result;

static void result_init(result* r, dd_test* t)
{
	memset(r, 0, sizeof *r);
	r->t = t;
}

static void copy_text(char* out, size_t size, dd_string s)
{
	const size_t n = s.len < size - 1 ? s.len : size - 1;
	if (n != 0)
	{
		memcpy(out, s.p, n);
	}
	out[n] = '\0';
}

static dd_status on_record(void* user, const pa_binance_file* f, const pa_binance_record* r, dd_error* e)
{
	result* out = (result*)user;
	const size_t columns = f->kind == PA_BINANCE_KLINES ? 12u : f->market == PA_BINANCE_SPOT ? 7u : 6u;
	DD_EXPECT(out->t, r->kind == f->kind);
	DD_EXPECT(out->t, r->fields.p != NULL);
	DD_EXPECT_EQ_U64(out->t, columns, r->fields.len);
	DD_EXPECT(out->t, f->date.len < sizeof out->date);
	copy_text(out->date, sizeof out->date, f->date);
	++out->count;
	out->last = *r;
	copy_text(out->decimal, sizeof out->decimal,
	          f->kind == PA_BINANCE_KLINES ? r->value.kline.open : r->value.trade.price);
	copy_text(out->asset, sizeof out->asset,
	          f->kind == PA_BINANCE_KLINES ? r->value.kline.asset_volume : r->value.trade.asset_quantity);
	return out->failure != DD_OK ? dd_fail(e, out->failure, dd_string_cstr("consumer stopped")) : DD_OK;
}

/* The archive and its sidecar, or checksum in place of a correct one, fetched and parsed. */
static void fetch_case(kit* k, const pa_binance_file* f, dd_view_u8 zip, const dd_view_u8* checksum,
                       const pa_binance_limits* limits, dd_status expected, size_t rows)
{
	pa_binance_names names;
	dd_memory_file signed_sidecar;
	step steps[2];
	replayer r;
	result out;
	dd_error err = {DD_OK, {0}};
	dd_status actual;
	const bool too_large = limits != NULL && limits->max_archive_bytes != 0 && zip.len > limits->max_archive_bytes;
	if (!names_of(k, f, &names))
	{
		return;
	}
	signed_sidecar = digest(k, zip, names.zip_name);
	steps[0] = (step){names.zip_url, zip, 200, DD_OK};
	steps[1] = (step){names.checksum_url, checksum != NULL ? *checksum : bytes_view(&signed_sidecar), 200, DD_OK};
	if (!replayer_open(k->t, &r, steps, 2, 0))
	{
		return;
	}
	result_init(&out, k->t);
	actual = pa_binance_fetch(r.client, f, limits, k->t->alloc, on_record, &out, &err);
	if (!DD_EXPECT_STATUS(k->t, expected, actual))
	{
		dd_test_note(k->t, err.text);
	}
	if (actual != DD_OK)
	{
		DD_EXPECT_STATUS(k->t, expected, err.status);
	}
	DD_EXPECT_EQ_U64(k->t, rows, out.count);
	DD_EXPECT_EQ_U64(k->t, too_large ? 1u : 2u, r.m.next);
	replayer_close(k->t, &r);
}

/* The archive alone, correctly signed: what pa_binance_download makes of it, before any CSV schema is read. */
static void download_case(kit* k, const pa_binance_file* f, dd_view_u8 zip, dd_status expected)
{
	pa_binance_names names;
	dd_memory_file checksum;
	step steps[2];
	replayer r;
	dd_string csv = dd_string_cstr("preserve me");
	dd_error err = {DD_OK, {0}};
	if (!names_of(k, f, &names))
	{
		return;
	}
	checksum = digest(k, zip, names.zip_name);
	steps[0] = (step){names.zip_url, zip, 200, DD_OK};
	steps[1] = (step){names.checksum_url, bytes_view(&checksum), 200, DD_OK};
	if (replayer_open(k->t, &r, steps, 2, 0))
	{
		DD_EXPECT_STATUS(k->t, expected, pa_binance_download(r.client, f, NULL, &k->arena, &k->scratch, &csv, &err));
		if (expected != DD_OK)
		{
			DD_EXPECT(k->t, err.status == expected && dd_string_eq(csv, dd_string_cstr("preserve me")));
		}
		replayer_close(k->t, &r);
	}
}

static void parse_case(kit* k, const pa_binance_file* f, dd_string csv, dd_status expected, size_t rows)
{
	result r;
	dd_error err = {DD_OK, {0}};
	dd_status actual;
	result_init(&r, k->t);
	actual = pa_binance_parse_csv(f, csv, NULL, &k->scratch, on_record, &r, &err);
	if (!DD_EXPECT_STATUS(k->t, expected, actual))
	{
		dd_test_note(k->t, err.text);
	}
	DD_EXPECT_EQ_U64(k->t, rows, r.count);
}

static void parse_text(kit* k, const pa_binance_file* f, const char* csv, dd_status expected, size_t rows)
{
	parse_case(k, f, dd_string_cstr(csv), expected, rows);
}

/* ---- The tests --------------------------------------------------------------------------------------------------- */

static bool name_refused(dd_test* t, const pa_binance_file* f)
{
	pa_binance_names n;
	dd_error err = {DD_OK, {0}};
	return DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pa_binance_build_names(f, &n, &err));
}

static bool name_accepted(dd_test* t, const pa_binance_file* f)
{
	pa_binance_names n;
	dd_error err = {DD_OK, {0}};
	return DD_EXPECT_OK(t, pa_binance_build_names(f, &n, &err));
}

static void binance_names(dd_test* t)
{
	pa_binance_file f = file_spec(PA_BINANCE_UM, PA_BINANCE_TRADES, PA_BINANCE_DAILY, "2024-07-22");
	pa_binance_names n;
	static const char* const invalid_symbols[] = {"",     "../A", "/A", "A/B", "A\\B", "A?b",
	                                              "A%2f", "a",    "_A", "A:B", "A\n"};
	static const char* const invalid_dates[] = {"2024-7-22",  "2024-07",       "2024-02-30", "2023-02-29",
	                                            "0000-01-01", "1969-12-31",    "2024-00-01", "2024-13-01",
	                                            "2024-01-00", "2024-01-01/../"};
	static const char* const valid_intervals[] = {"1s", "1m", "3m",  "5m", "15m", "30m", "1h",  "2h", "4h",
	                                              "6h", "8h", "12h", "1d", "3d",  "1w",  "1mo", "1M"};
	dd_error err = {DD_OK, {0}};
	if (DD_EXPECT_OK(t, pa_binance_build_names(&f, &n, &err)))
	{
		DD_EXPECT_STR(t,
		              "https://data.binance.vision/data/futures/um/daily/trades/ETHUSDT/ETHUSDT-trades-2024-07-22.zip",
		              dd_string_cstr(n.zip_url));
		DD_EXPECT_STR(t, "ETHUSDT-trades-2024-07-22.csv", dd_string_cstr(n.csv_name));
		DD_EXPECT_STR(
			t,
			"https://data.binance.vision/data/futures/um/daily/trades/ETHUSDT/ETHUSDT-trades-2024-07-22.zip.CHECKSUM",
			dd_string_cstr(n.checksum_url));
	}
	f = file_spec(PA_BINANCE_SPOT, PA_BINANCE_KLINES, PA_BINANCE_MONTHLY, "2024-07");
	if (DD_EXPECT_OK(t, pa_binance_build_names(&f, &n, &err)))
	{
		DD_EXPECT_STR(t, "https://data.binance.vision/data/spot/monthly/klines/ETHUSDT/1m/ETHUSDT-1m-2024-07.zip",
		              dd_string_cstr(n.zip_url));
	}
	f = file_spec(PA_BINANCE_CM, PA_BINANCE_KLINES, PA_BINANCE_DAILY, "2024-02-29");
	if (DD_EXPECT_OK(t, pa_binance_build_names(&f, &n, &err)))
	{
		DD_EXPECT_STR(
			t, "https://data.binance.vision/data/futures/cm/daily/klines/BTCUSD_PERP/1m/BTCUSD_PERP-1m-2024-02-29.zip",
			dd_string_cstr(n.zip_url));
	}
	for (size_t i = 0; i < sizeof invalid_symbols / sizeof *invalid_symbols; ++i)
	{
		f.symbol = dd_string_cstr(invalid_symbols[i]);
		name_refused(t, &f);
	}
	f.symbol = dd_string_cstr("BTCUSD_250328");
	for (size_t i = 0; i < sizeof invalid_dates / sizeof *invalid_dates; ++i)
	{
		f.date = dd_string_cstr(invalid_dates[i]);
		name_refused(t, &f);
	}
	f.date = dd_string_cstr("2024-02-29");
	f.symbol = dd_string_make((const uint8_t*)"ABC\0DEF", 7);
	name_refused(t, &f);
	f.symbol = dd_string_cstr("BTCUSD_250328");
	f.interval = dd_string_cstr("../1m");
	name_refused(t, &f);
	f.interval = dd_string_cstr("1s");
	name_refused(t, &f);
	f.market = PA_BINANCE_SPOT;
	for (size_t i = 0; i < sizeof valid_intervals / sizeof *valid_intervals; ++i)
	{
		f.interval = dd_string_cstr(valid_intervals[i]);
		name_accepted(t, &f);
	}
	f.kind = PA_BINANCE_TRADES;
	name_refused(t, &f);
	f.interval = dd_string_make(NULL, 0);
	name_accepted(t, &f);
	f.market = (pa_binance_market)3;
	name_refused(t, &f);
	f.market = PA_BINANCE_SPOT;
	f.kind = (pa_binance_kind)5;
	name_refused(t, &f);
	f.kind = PA_BINANCE_TRADES;
	f.period = (pa_binance_period)2;
	name_refused(t, &f);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pa_binance_build_names(NULL, &n, &err));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pa_binance_build_names(&f, NULL, &err));
}

typedef struct fixture_case
{
	const char* name;
	const char* date;
	pa_binance_market market;
	pa_binance_kind kind;
	int64_t timestamp;
} fixture_case;

static const fixture_case fixture_cases[] = {
	{"spot-trades-2024.csv", "2024-07-22", PA_BINANCE_SPOT, PA_BINANCE_TRADES, INT64_C(1721606400123000)},
	{"spot-trades-2025.csv", "2025-01-01", PA_BINANCE_SPOT, PA_BINANCE_TRADES, INT64_C(1735689600123456)},
	{"um-trades-2025.csv", "2025-01-01", PA_BINANCE_UM, PA_BINANCE_TRADES, INT64_C(1735689600123000)},
	{"cm-trades-2025.csv", "2025-01-01", PA_BINANCE_CM, PA_BINANCE_TRADES, INT64_C(1735689600123000)},
	{"spot-klines-2025.csv", "2025-01-01", PA_BINANCE_SPOT, PA_BINANCE_KLINES, INT64_C(1735689600000123)},
	{"um-klines-2025.csv", "2025-01-01", PA_BINANCE_UM, PA_BINANCE_KLINES, INT64_C(1735689600000000)},
	{"cm-klines-2025.csv", "2025-01-01", PA_BINANCE_CM, PA_BINANCE_KLINES, INT64_C(1735689600000000)},
	/* Header as Binance publishes CM klines: quote_* names, base-asset values. */
	{"cm-klines-published-2025.csv", "2025-01-01", PA_BINANCE_CM, PA_BINANCE_KLINES, INT64_C(1735689600000000)},
};

static void check_fixture_record(dd_test* t, size_t i, const pa_binance_file* f, const result* r)
{
	DD_EXPECT(t, r->count == 1 && r->last.row_index == 0);
	if (f->kind == PA_BINANCE_TRADES)
	{
		const pa_binance_trade* trade = &r->last.value.trade;
		DD_EXPECT_EQ_I64(t, fixture_cases[i].timestamp, trade->time_us);
		DD_EXPECT(t, trade->has_best_match == (f->market == PA_BINANCE_SPOT));
		DD_EXPECT_EQ_U64(t, i == 0 ? UINT64_MAX : UINT64_C(9007199254740993), trade->id);
		DD_EXPECT(t, trade->buyer_maker == (i == 0 || i == 2));
		if (f->market == PA_BINANCE_SPOT)
		{
			DD_EXPECT(t, trade->best_match == (i == 1));
		}
		DD_EXPECT_STR(t, i == 3 ? "9635.0" : "0.123456789012345678901234567890", dd_string_cstr(r->decimal));
		if (i == 3)
		{
			DD_EXPECT_STR(t, "0.01037883", dd_string_cstr(r->asset));
		}
	}
	else
	{
		const pa_binance_kline* kline = &r->last.value.kline;
		DD_EXPECT_EQ_I64(t, fixture_cases[i].timestamp, kline->open_time_us);
		DD_EXPECT_EQ_I64(t, i == 4 ? INT64_C(1735689659999999) : INT64_C(1735689659999000), kline->close_time_us);
		DD_EXPECT_EQ_U64(t, i >= 6 ? 48u : UINT64_MAX, kline->trade_count);
		DD_EXPECT_STR(t, i >= 6 ? "9635.0" : "4.15070000000000000000000001", dd_string_cstr(r->decimal));
		if (i >= 6)
		{
			DD_EXPECT_STR(t, "2.13660389", dd_string_cstr(r->asset));
		}
	}
}

static void binance_fixtures(dd_test* t)
{
	kit k;
	kit_open(&k, t);
	for (size_t i = 0; i < sizeof fixture_cases / sizeof *fixture_cases; ++i)
	{
		const dd_view_u8 csv = fixture(&k, fixture_cases[i].name);
		if (csv.p == NULL)
		{
			continue;
		}
		for (int period = 0; period <= 1; ++period)
		{
			for (int compression = 0; compression <= 2; ++compression)
			{
				for (int streamed = 0; streamed <= 1; ++streamed)
				{
					pa_binance_file f = file_spec(fixture_cases[i].market, fixture_cases[i].kind,
					                              (pa_binance_period)period, fixture_cases[i].date);
					pa_binance_names names;
					dd_memory_file zip;
					dd_memory_file checksum;
					dd_string downloaded = dd_string_make(NULL, 0);
					step steps[2];
					replayer r;
					result out;
					dd_error err = {DD_OK, {0}};
					if (period != 0)
					{
						f.date.len = 7;
					}
					if (!names_of(&k, &f, &names))
					{
						continue;
					}
					zip = zip_csv_as(&k, &f, csv, compression, streamed != 0);
					checksum = digest(&k, bytes_view(&zip), names.zip_name);
					if (compression != 0 && checksum.len > 65)
					{
						/* The binary-mode marker, and the digest in capitals. */
						checksum.p[65] = '*';
						for (size_t j = 0; j < 64; ++j)
						{
							if (checksum.p[j] >= 'a' && checksum.p[j] <= 'f')
							{
								checksum.p[j] = (uint8_t)(checksum.p[j] - ('a' - 'A'));
							}
						}
					}
					steps[0] = (step){names.zip_url, bytes_view(&zip), 200, DD_OK};
					steps[1] = (step){names.checksum_url, bytes_view(&checksum), 200, DD_OK};
					if (!replayer_open(t, &r, steps, 2, 0))
					{
						continue;
					}
					result_init(&out, t);
					if (DD_EXPECT_OK(t,
					                 pa_binance_download(r.client, &f, NULL, &k.arena, &k.scratch, &downloaded, &err)))
					{
						DD_EXPECT(t, r.m.next == 2 && same_bytes(dd_string_bytes(downloaded), csv));
						if (DD_EXPECT_OK(t,
						                 pa_binance_parse_csv(&f, downloaded, NULL, &k.scratch, on_record, &out, &err)))
						{
							check_fixture_record(t, i, &f, &out);
						}
					}
					replayer_close(t, &r);
				}
			}
		}
	}
	kit_close(&k);
}

static size_t signature(kit* k, dd_view_u8 bytes, const char* sig)
{
	for (size_t i = 0; i + 4 <= bytes.len; ++i)
	{
		if (memcmp(bytes.p + i, sig, 4) == 0)
		{
			return i;
		}
	}
	(void)DD_EXPECT(k->t, false);
	return 0;
}

static uint32_t little16(const uint8_t* p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

/* The sidecar checks, the envelope's agreements and the limits, over one archive stored or deflated. */
static void archive_envelope(kit* k, const pa_binance_file* f, const pa_binance_names* names, dd_view_u8 csv,
                             int compression)
{
	static const char* const bad[] = {"", "deadbeef", "SHA256 (ETHUSDT.zip) = bad", "0\n",
	                                  "000000000000000000000000000000000000000000000000000000000000000"};
	dd_memory_file zip = zip_csv(k, f, csv, compression);
	dd_memory_file checksum = digest(k, bytes_view(&zip), names->zip_name);
	dd_view_u8 sidecar = bytes_view(&checksum);
	if (zip.len < 32 || checksum.len < 2)
	{
		(void)DD_EXPECT(k->t, false);
		return;
	}
	fetch_case(k, f, bytes_view(&zip), &sidecar, NULL, DD_OK, 1);
	/* An incorrect checksum wins over invalid ZIP magic. */
	flip(zip.p, 0, 1);
	fetch_case(k, f, bytes_view(&zip), &sidecar, NULL, DD_CHANGED, 0);
	flip(zip.p, 0, 1);
	/* Without its newline, and with CRLF. */
	--checksum.len;
	sidecar = bytes_view(&checksum);
	fetch_case(k, f, bytes_view(&zip), &sidecar, NULL, DD_OK, 1);
	put(k, &checksum, "\r\n", 2);
	sidecar = bytes_view(&checksum);
	fetch_case(k, f, bytes_view(&zip), &sidecar, NULL, DD_OK, 1);
	checksum.p[0] = 'g';
	fetch_case(k, f, bytes_view(&zip), &sidecar, NULL, DD_CHANGED, 0);
	checksum = digest(k, bytes_view(&zip), "OTHER.zip");
	sidecar = bytes_view(&checksum);
	fetch_case(k, f, bytes_view(&zip), &sidecar, NULL, DD_CHANGED, 0);
	checksum = digest(k, bytes_view(&zip), names->zip_name);
	put(k, &checksum, "\nextra", 6);
	sidecar = bytes_view(&checksum);
	fetch_case(k, f, bytes_view(&zip), &sidecar, NULL, DD_CHANGED, 0);
	for (size_t i = 0; i < sizeof bad / sizeof *bad; ++i)
	{
		sidecar = bytes_of(bad[i]);
		fetch_case(k, f, bytes_view(&zip), &sidecar, NULL, DD_CHANGED, 0);
	}
	{
		/* A signed archive with a bad central CRC. */
		const size_t central = signature(k, bytes_view(&zip), "PK\001\002");
		flip(zip.p, central + 16, 1);
		fetch_case(k, f, bytes_view(&zip), NULL, NULL, DD_MALFORMED, 0);
		flip(zip.p, central + 16, 1);
	}
	{
		/* A corrupt stored payload or deflate stream, refused for its CRC or its stream, not merely for the CSV it
		   would make. */
		const size_t local = signature(k, bytes_view(&zip), "PK\003\004");
		const size_t offset = local + 30 + little16(zip.p + local + 26) + little16(zip.p + local + 28);
		flip(zip.p, offset, 64);
		fetch_case(k, f, bytes_view(&zip), NULL, NULL, DD_MALFORMED, 0);
		download_case(k, f, bytes_view(&zip), DD_MALFORMED);
		flip(zip.p, offset, 64);
	}
	{
		const size_t descriptor = signature(k, bytes_view(&zip), "PK\007\010");
		flip(zip.p, descriptor + 4, 1);
		fetch_case(k, f, bytes_view(&zip), NULL, NULL, DD_MALFORMED, 0);
		flip(zip.p, descriptor + 4, 1);
		/* A descriptor's length says whether it is signed, so one whose signature is spoilt is neither. */
		flip(zip.p, descriptor + 3, 1);
		fetch_case(k, f, bytes_view(&zip), NULL, NULL, DD_MALFORMED, 0);
		flip(zip.p, descriptor + 3, 1);
	}
	{
		/* Without a descriptor, the local header's CRC and sizes must be the central directory's. */
		dd_memory_file sized = zip_csv_as(k, f, csv, compression, false);
		fetch_case(k, f, bytes_view(&sized), NULL, NULL, DD_OK, 1);
		flip(sized.p, 14, 1);
		fetch_case(k, f, bytes_view(&sized), NULL, NULL, DD_MALFORMED, 0);
		flip(sized.p, 14, 1);
		flip(sized.p, 22, 1);
		fetch_case(k, f, bytes_view(&sized), NULL, NULL, DD_MALFORMED, 0);
	}
	{
		pa_binance_limits l;
		memset(&l, 0, sizeof l);
		l.max_archive_bytes = zip.len - 1;
		fetch_case(k, f, bytes_view(&zip), NULL, &l, DD_LIMIT, 0);
		l.max_archive_bytes = zip.len;
		l.max_csv_bytes = csv.len - 1;
		fetch_case(k, f, bytes_view(&zip), NULL, &l, DD_LIMIT, 0);
		l.max_csv_bytes = csv.len;
		fetch_case(k, f, bytes_view(&zip), NULL, &l, DD_OK, 1);
	}
	for (size_t i = 1; i <= 24; ++i)
	{
		fetch_case(k, f, dd_view_u8_make(zip.p, zip.len - i), NULL, NULL, DD_MALFORMED, 0);
	}
	put(k, &zip, "junk", 4);
	fetch_case(k, f, bytes_view(&zip), NULL, NULL, DD_MALFORMED, 0);
}

static void binance_archives(dd_test* t)
{
	static const char* const paths[] = {"../ETHUSDT-trades-2025-01-01.csv",
	                                    "/ETHUSDT-trades-2025-01-01.csv",
	                                    "C:\\ETHUSDT-trades-2025-01-01.csv",
	                                    "\\\\host\\share\\ETHUSDT-trades-2025-01-01.csv",
	                                    "sub/ETHUSDT-trades-2025-01-01.csv",
	                                    "./ETHUSDT-trades-2025-01-01.csv",
	                                    "sub\\..\\ETHUSDT-trades-2025-01-01.csv",
	                                    "wrong.csv",
	                                    "ETHUSDT-trades-2025-01-01.csv.exe"};
	const pa_binance_file f = file_spec(PA_BINANCE_SPOT, PA_BINANCE_TRADES, PA_BINANCE_DAILY, "2025-01-01");
	pa_binance_names names;
	member members[2];
	dd_memory_file zip;
	kit k;
	kit_open(&k, t);
	const dd_view_u8 csv = fixture(&k, "spot-trades-2025.csv");
	if (csv.p == NULL || !names_of(&k, &f, &names))
	{
		kit_close(&k);
		return;
	}
	for (int compression = 0; compression <= 1; ++compression)
	{
		archive_envelope(&k, &f, &names, csv, compression);
	}
	/* Unsafe, nested and mismatched member names. */
	for (size_t i = 0; i < sizeof paths / sizeof *paths; ++i)
	{
		members[0] = (member){paths[i], csv, MEMBER_REGULAR};
		zip = make_archive(&k, members, 1, 0, false);
		fetch_case(&k, &f, bytes_view(&zip), NULL, NULL, DD_MALFORMED, 0);
	}
	/* A duplicate member, and a second one. */
	for (size_t i = 0; i < 2; ++i)
	{
		members[0] = (member){names.csv_name, csv, MEMBER_REGULAR};
		members[1] = (member){i != 0 ? "other.csv" : names.csv_name, csv, MEMBER_REGULAR};
		zip = make_archive(&k, members, 2, 1, false);
		fetch_case(&k, &f, bytes_view(&zip), NULL, NULL, DD_MALFORMED, 0);
	}
	/* A symbolic link and a folder. */
	for (size_t i = 0; i < 2; ++i)
	{
		members[0] = (member){names.csv_name, dd_view_u8_make(NULL, 0), i != 0 ? MEMBER_DIRECTORY : MEMBER_SYMLINK};
		zip = make_archive(&k, members, 1, 0, false);
		fetch_case(&k, &f, bytes_view(&zip), NULL, NULL, DD_MALFORMED, 0);
	}
	/* A tar, and an empty ZIP. */
	members[0] = (member){names.csv_name, csv, MEMBER_REGULAR};
	zip = make_archive(&k, members, 1, 0, true);
	fetch_case(&k, &f, bytes_view(&zip), NULL, NULL, DD_MALFORMED, 0);
	zip = make_archive(&k, NULL, 0, 0, false);
	fetch_case(&k, &f, bytes_view(&zip), NULL, NULL, DD_MALFORMED, 0);
	/* Encrypted, unsupported compression, a nonregular mode, mismatched names. */
	for (int i = 0; i < 4; ++i)
	{
		size_t central;
		zip = zip_csv(&k, &f, csv, 0);
		central = signature(&k, bytes_view(&zip), "PK\001\002");
		if (i == 0)
		{
			zip.p[6] = (uint8_t)(zip.p[6] | 1u);
			zip.p[central + 8] = (uint8_t)(zip.p[central + 8] | 1u);
		}
		if (i == 1)
		{
			zip.p[8] = 99;
			zip.p[central + 10] = 99;
		}
		if (i == 2)
		{
			zip.p[central + 5] = 3;
			zip.p[central + 41] = 0x10;
		}
		if (i == 3)
		{
			zip.p[30] = 'X';
		}
		fetch_case(&k, &f, bytes_view(&zip), NULL, NULL, DD_MALFORMED, 0);
	}
	/* Raw NUL-bearing member names must not match by what precedes the NUL. */
	zip = zip_csv(&k, &f, csv, 0);
	{
		const size_t central = signature(&k, bytes_view(&zip), "PK\001\002");
		zip.p[31] = 0;
		zip.p[central + 47] = 0;
		fetch_case(&k, &f, bytes_view(&zip), NULL, NULL, DD_MALFORMED, 0);
	}
	{
		/* A deflate bomb stops at the CSV limit. */
		dd_memory_file bomb = buffer(&k);
		pa_binance_limits l;
		uint8_t block[4096];
		memset(&l, 0, sizeof l);
		memset(block, 'x', sizeof block);
		for (size_t i = 0; i < 128; ++i)
		{
			put(&k, &bomb, block, sizeof block);
		}
		zip = zip_csv(&k, &f, bytes_view(&bomb), 1);
		DD_EXPECT(t, zip.len < 4096);
		l.max_csv_bytes = 4096;
		fetch_case(&k, &f, bytes_view(&zip), NULL, &l, DD_LIMIT, 0);
	}
	kit_close(&k);
}

static void binance_csv(dd_test* t)
{
	static const char* const invalid[] = {"",
	                                      "\n\n",
	                                      "id,price,qty,quoteQty,time,isBuyerMaker,isBestMatch\n",
	                                      "id,qty,price,quoteQty,time,isBuyerMaker,isBestMatch\n",
	                                      "id,price,qty,baseQty,time,isBuyerMaker,isBestMatch\n",
	                                      "1,1,1,1,1735689600000000,true\n",
	                                      "1,1,1,1,1735689600000000,true,true,extra\n",
	                                      "1,1,1,1,1735689600000000,true,true,\n",
	                                      "1,1,1,1,1735689600000000,true,true\r",
	                                      "1,\"1,1,1,1735689600000000,true,true\n",
	                                      "1,NaN,1,1,1735689600000000,true,true\n",
	                                      "1,Infinity,1,1,1735689600000000,true,true\n",
	                                      "1,1x,1,1,1735689600000000,true,true\n",
	                                      "1,01,1,1,1735689600000000,true,true\n",
	                                      "1,+1,1,1,1735689600000000,true,true\n",
	                                      "1,-1,1,1,1735689600000000,true,true\n",
	                                      "1,1,1,1,1735689600000000,1,true\n",
	                                      "1,1,1,1,1735689600000000,true,0\n",
	                                      "1,1,1,1,1735689600000000,true,\n",
	                                      "-1,1,1,1,1735689600000000,true,true\n",
	                                      "1.0,1,1,1,1735689600000000,true,true\n",
	                                      "1e2,1,1,1,1735689600000000,true,true\n",
	                                      "1,1,1,1,1735689600000000.1,true,true\n",
	                                      "1,1,1,1,1735689600000000e0,true,true\n",
	                                      "1,1,1,1,1735689600000,true,true\n",
	                                      "1,1,1,1,1735776000000000,true,true\n",
	                                      "1,1,1,1,1735689599999999,true,true\n",
	                                      "1,\"1\"garbage,1,1,1735689600000000,true,true\n"};
	static const char good[] = "1,1,1,1,1735689600000000,true,true\n";
	static const char nul[] = "1,1,1,1,1735689600000000,true,true\0\n";
	static const char utf8[] = "1,\xff,1,1,1735689600000000,true,true\n";
	pa_binance_file f = file_spec(PA_BINANCE_SPOT, PA_BINANCE_TRADES, PA_BINANCE_DAILY, "2025-01-01");
	kit k;
	kit_open(&k, t);
	for (size_t i = 0; i < sizeof invalid / sizeof *invalid; ++i)
	{
		parse_text(&k, &f, invalid[i], DD_MALFORMED, 0);
	}
	parse_text(&k, &f, "18446744073709551616,1,1,1,1735689600000000,true,true", DD_LIMIT, 0);
	parse_text(&k, &f, "1,1,1,1,9223372036854775808,true,true", DD_LIMIT, 0);
	parse_text(&k, &f, "1,1,1,1,18446744073709551616,true,true", DD_LIMIT, 0);
	parse_text(&k, &f, "\xef\xbb\xbf\"1\",\"1.00000000000000000001\",1,1,1735689600000001,TRUE,FALSE\r\n", DD_OK, 1);
	parse_text(&k, &f, "1,1e-1000,1e+1000,0.000000000000000000000000000001,1735689600000001,false,true", DD_OK, 1);
	parse_case(&k, &f, dd_string_make((const uint8_t*)nul, sizeof nul - 1), DD_MALFORMED, 0);
	parse_case(&k, &f, dd_string_make((const uint8_t*)utf8, sizeof utf8 - 1), DD_MALFORMED, 0);
	{
		dd_memory_file csv = buffer(&k);
		dd_memory_file zip;
		pa_binance_limits l;
		result r;
		dd_error err = {DD_OK, {0}};
		memset(&l, 0, sizeof l);
		/* A bad trailing record stops the parse after the good one, parsed or fetched. */
		put(&k, &csv, good, strlen(good));
		put(&k, &csv, "bad trailing record\n", 20);
		parse_case(&k, &f, as_text(bytes_view(&csv)), DD_MALFORMED, 1);
		zip = zip_csv(&k, &f, bytes_view(&csv), 1);
		fetch_case(&k, &f, bytes_view(&zip), NULL, NULL, DD_MALFORMED, 1);
		csv = buffer(&k);
		put(&k, &csv, good, strlen(good));
		put(&k, &csv, good, strlen(good));
		/* The row limit. */
		l.max_rows = 1;
		result_init(&r, t);
		DD_EXPECT_STATUS(t, DD_LIMIT,
		                 pa_binance_parse_csv(&f, as_text(bytes_view(&csv)), &l, &k.scratch, on_record, &r, &err));
		DD_EXPECT_EQ_U64(t, 1, r.count);
		/* The consumer's status and words propagate unchanged. */
		result_init(&r, t);
		r.failure = DD_IO;
		DD_EXPECT_STATUS(t, DD_IO,
		                 pa_binance_parse_csv(&f, as_text(bytes_view(&csv)), NULL, &k.scratch, on_record, &r, &err));
		DD_EXPECT(t, r.count == 1);
		DD_EXPECT_STR(t, "consumer stopped", dd_string_cstr(err.text));
		/* The byte limit, a missing callback and a null text with a length. */
		result_init(&r, t);
		l.max_csv_bytes = csv.len - 1;
		DD_EXPECT_STATUS(t, DD_LIMIT,
		                 pa_binance_parse_csv(&f, as_text(bytes_view(&csv)), &l, &k.scratch, on_record, &r, &err));
		DD_EXPECT_EQ_U64(t, 0, r.count);
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
		                 pa_binance_parse_csv(&f, as_text(bytes_view(&csv)), NULL, &k.scratch, NULL, &r, &err));
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
		                 pa_binance_parse_csv(&f, (dd_string){NULL, 1}, NULL, &k.scratch, on_record, &r, &err));
	}
	{
		/* A decimal past 256 bytes. */
		dd_memory_file csv = buffer(&k);
		char long_number[257];
		memset(long_number, '1', sizeof long_number);
		put(&k, &csv, "1,", 2);
		put(&k, &csv, long_number, sizeof long_number);
		put(&k, &csv, ",1,1,1735689600000000,true,true", strlen(",1,1,1735689600000000,true,true"));
		parse_case(&k, &f, as_text(bytes_view(&csv)), DD_LIMIT, 0);
	}
	{
		/* Past 2^53: a microsecond that cannot survive a double is kept. */
		result r;
		dd_error err = {DD_OK, {0}};
		result_init(&r, t);
		f.date = dd_string_cstr("2255-06-05");
		if (DD_EXPECT_OK(t, pa_binance_parse_csv(&f, dd_string_cstr("1,1,1,1,9007199254740993,true,true"), NULL,
		                                         &k.scratch, on_record, &r, &err)))
		{
			DD_EXPECT_EQ_I64(t, INT64_C(9007199254740993), r.last.value.trade.time_us);
		}
	}
	f = file_spec(PA_BINANCE_UM, PA_BINANCE_TRADES, PA_BINANCE_DAILY, "2025-01-01");
	parse_text(&k, &f, "1,1,1,1,1735689600000,true", DD_OK, 1);
	parse_text(&k, &f, "1,1,1,1,1735689600000000,true", DD_MALFORMED, 0);
	parse_text(&k, &f, "1,1,1,1,9223372036854776,true", DD_LIMIT, 0);
	parse_text(&k, &f, "1,1,1,1,1735689600000,true,true", DD_MALFORMED, 0);
	f.market = PA_BINANCE_CM;
	parse_text(&k, &f, "id,price,qty,quote_qty,time,is_buyer_maker\n1,1,1,1,1735689600000,true", DD_MALFORMED, 0);
	f = file_spec(PA_BINANCE_SPOT, PA_BINANCE_KLINES, PA_BINANCE_DAILY, "2024-12-31");
	parse_text(&k, &f, "1735603200000,1,1,1,1,1,1735689599999,1,1,1,1,0", DD_OK, 1);
	f.date = dd_string_cstr("2025-01-01");
	parse_text(&k, &f, "1735689600000001,1,1,1,1,1,1735689600000000,1,1,1,1,0", DD_MALFORMED, 0);
	parse_text(&k, &f, "1735689600000000,1,1,1,1,1,1735689600000001,1,18446744073709551616,1,1,0", DD_LIMIT, 0);
	parse_text(&k, &f, "1735689600000000,1,1,1,1,1,1735689600000001,1,1,1,1,NaN", DD_MALFORMED, 0);
	parse_text(&k, &f, "1735689600000000,1,1,1,1,1,1735689600000001,1,1.1,1,1,0", DD_MALFORMED, 0);
	kit_close(&k);
}

typedef struct http_case
{
	int32_t http;
	dd_status transport;
	dd_status expected;
} http_case;

static void binance_http(dd_test* t)
{
	static const http_case cases[] = {{404, DD_OK, DD_NOT_FOUND}, {500, DD_OK, DD_REFUSED}, {403, DD_OK, DD_REFUSED},
	                                  {429, DD_OK, DD_REFUSED},   {302, DD_OK, DD_REFUSED}, {204, DD_OK, DD_REFUSED},
	                                  {206, DD_OK, DD_REFUSED},   {0, DD_IO, DD_IO},        {404, DD_IO, DD_IO},
	                                  {200, DD_LIMIT, DD_LIMIT}};
	const pa_binance_file f = file_spec(PA_BINANCE_SPOT, PA_BINANCE_TRADES, PA_BINANCE_DAILY, "2025-01-01");
	pa_binance_names names;
	dd_memory_file zip;
	dd_memory_file checksum;
	kit k;
	kit_open(&k, t);
	const dd_view_u8 csv = fixture(&k, "spot-trades-2025.csv");
	if (csv.p == NULL || !names_of(&k, &f, &names))
	{
		kit_close(&k);
		return;
	}
	zip = zip_csv(&k, &f, csv, 0);
	checksum = digest(&k, bytes_view(&zip), names.zip_name);
	for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i)
	{
		for (size_t which = 0; which < 2; ++which)
		{
			step steps[2] = {{names.zip_url, {NULL, 0}, 200, DD_OK}, {names.checksum_url, {NULL, 0}, 200, DD_OK}};
			const dd_status expected = which == 1 && cases[i].expected == DD_NOT_FOUND ? DD_CHANGED : cases[i].expected;
			replayer r;
			result out;
			dd_error err = {DD_OK, {0}};
			steps[0].body = bytes_view(&zip);
			steps[1].body = bytes_view(&checksum);
			steps[which].http = cases[i].http;
			steps[which].status = cases[i].transport;
			if (!replayer_open(t, &r, steps, 2, 0))
			{
				continue;
			}
			result_init(&out, t);
			DD_EXPECT_STATUS(t, expected, pa_binance_fetch(r.client, &f, NULL, t->alloc, on_record, &out, &err));
			DD_EXPECT(t, err.status == expected && out.count == 0);
			DD_EXPECT_EQ_I64(t, cases[i].http, fg_client_http_status(r.client));
			DD_EXPECT_EQ_U64(t, which + 1, r.m.next);
			replayer_close(t, &r);
		}
	}
	{
		/* A missing sidecar cannot bypass the check, and the output is untouched. */
		step steps[2] = {{names.zip_url, {NULL, 0}, 200, DD_OK}, {names.checksum_url, {NULL, 0}, 404, DD_OK}};
		replayer r;
		dd_string out = dd_string_cstr("preserve me");
		dd_error err = {DD_OK, {0}};
		steps[0].body = bytes_view(&zip);
		if (replayer_open(t, &r, steps, 2, 0))
		{
			DD_EXPECT_STATUS(t, DD_CHANGED, pa_binance_download(r.client, &f, NULL, &k.arena, &k.scratch, &out, &err));
			DD_EXPECT(t, r.m.next == 2 && fg_client_http_status(r.client) == 404 && err.status == DD_CHANGED);
			DD_EXPECT_STR(t, "preserve me", out);
			replayer_close(t, &r);
		}
	}
	{
		/* The client's response limit. */
		step steps[2] = {{names.zip_url, {NULL, 0}, 200, DD_OK}, {names.checksum_url, {NULL, 0}, 200, DD_OK}};
		replayer r;
		dd_string out = dd_string_cstr("preserve me");
		dd_error err = {DD_OK, {0}};
		steps[0].body = bytes_view(&zip);
		steps[1].body = bytes_view(&checksum);
		if (replayer_open(t, &r, steps, 2, zip.len - 1))
		{
			DD_EXPECT_STATUS(t, DD_LIMIT, pa_binance_download(r.client, &f, NULL, &k.arena, &k.scratch, &out, &err));
			DD_EXPECT(t, r.m.next == 1);
			DD_EXPECT_STR(t, "preserve me", out);
			replayer_close(t, &r);
		}
	}
	{
		/* The sidecar's own limit. */
		step steps[2] = {{names.zip_url, {NULL, 0}, 200, DD_OK}, {names.checksum_url, {NULL, 0}, 200, DD_OK}};
		replayer r;
		dd_string out = dd_string_cstr("preserve me");
		dd_error err = {DD_OK, {0}};
		uint8_t large[4097];
		memset(large, 'a', sizeof large);
		steps[0].body = bytes_view(&zip);
		steps[1].body = dd_view_u8_make(large, sizeof large);
		if (replayer_open(t, &r, steps, 2, 0))
		{
			DD_EXPECT_STATUS(t, DD_LIMIT, pa_binance_download(r.client, &f, NULL, &k.arena, &k.scratch, &out, &err));
			DD_EXPECT(t, r.m.next == 2);
			DD_EXPECT_STR(t, "preserve me", out);
			replayer_close(t, &r);
		}
	}
	kit_close(&k);
}

static void binance_windows(dd_test* t)
{
	kit k;
	kit_open(&k, t);
	for (int monthly = 0; monthly <= 1; ++monthly)
	{
		const pa_binance_period period = (pa_binance_period)monthly;
		const pa_binance_file files[2] = {file_spec(PA_BINANCE_UM, PA_BINANCE_TRADES, period,
		                                            monthly != 0 ? "2024-12" : "2024-12-31"),
		                                  file_spec(PA_BINANCE_UM, PA_BINANCE_TRADES, period,
		                                            monthly != 0 ? "2025-01" : "2025-01-01")};
		const char* const rows[2] = {monthly != 0 ? "1,1,1,1,1733011200001,true\n" : "1,1,1,1,1735603200001,true\n",
		                             monthly != 0 ? "1,1,1,1,1738281600001,true\n" : "1,1,1,1,1735689600001,true\n"};
		pa_binance_window w;
		pa_binance_names names[2];
		step steps[4];
		replayer r;
		result out;
		pa_binance_limits l;
		bool named = true;
		memset(&w, 0, sizeof w);
		memset(&l, 0, sizeof l);
		w.market = PA_BINANCE_UM;
		w.kind = PA_BINANCE_TRADES;
		w.period = period;
		w.symbol = dd_string_cstr("ETHUSDT");
		w.start_date = dd_string_cstr("2024-12-31");
		w.end_date = dd_string_cstr("2025-01-01");
		for (size_t i = 0; i < 2; ++i)
		{
			dd_memory_file zip;
			dd_memory_file checksum;
			named = named && names_of(&k, &files[i], &names[i]);
			if (!named)
			{
				break;
			}
			zip = zip_csv(&k, &files[i], bytes_of(rows[i]), 1);
			checksum = digest(&k, bytes_view(&zip), names[i].zip_name);
			steps[2 * i] = (step){names[i].zip_url, bytes_view(&zip), 200, DD_OK};
			steps[2 * i + 1] = (step){names[i].checksum_url, bytes_view(&checksum), 200, DD_OK};
		}
		if (!named || !replayer_open(t, &r, steps, 4, 0))
		{
			continue;
		}
		/* The archive limit is checked before any request. */
		result_init(&out, t);
		l.max_archives = 1;
		DD_EXPECT_STATUS(t, DD_LIMIT, pa_binance_fetch_window(r.client, &w, &l, t->alloc, on_record, &out, NULL));
		DD_EXPECT_EQ_U64(t, 0, r.m.next);
		l.max_archives = 2;
		if (DD_EXPECT_OK(t, pa_binance_fetch_window(r.client, &w, &l, t->alloc, on_record, &out, NULL)))
		{
			DD_EXPECT(t, r.m.next == 4 && out.count == 2);
			DD_EXPECT_STR(t, monthly != 0 ? "2025-01" : "2025-01-01", dd_string_cstr(out.date));
		}
		/* A 404 stops the window. */
		result_init(&out, t);
		r.m.next = 0;
		steps[2].http = 404;
		DD_EXPECT_STATUS(t, DD_NOT_FOUND, pa_binance_fetch_window(r.client, &w, &l, t->alloc, on_record, &out, NULL));
		DD_EXPECT(t, r.m.next == 3 && out.count == 1);
		/* So does the consumer. */
		result_init(&out, t);
		r.m.next = 0;
		out.failure = DD_IO;
		DD_EXPECT_STATUS(t, DD_IO, pa_binance_fetch_window(r.client, &w, &l, t->alloc, on_record, &out, NULL));
		DD_EXPECT(t, r.m.next == 2 && out.count == 1);
		/* Disordered, empty and impossible dates make no request. */
		result_init(&out, t);
		r.m.next = 0;
		w.start_date = dd_string_cstr("2025-01-02");
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
		                 pa_binance_fetch_window(r.client, &w, NULL, t->alloc, on_record, &out, NULL));
		w.start_date = dd_string_cstr("");
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
		                 pa_binance_fetch_window(r.client, &w, NULL, t->alloc, on_record, &out, NULL));
		w.start_date = dd_string_cstr("2024-02-30");
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
		                 pa_binance_fetch_window(r.client, &w, NULL, t->alloc, on_record, &out, NULL));
		DD_EXPECT_EQ_U64(t, 0, r.m.next);
		replayer_close(t, &r);
	}
	kit_close(&k);
}

static void binance_download_only_kinds(dd_test* t)
{
	static const pa_binance_kind kinds[] = {PA_BINANCE_AGG_TRADES, PA_BINANCE_FUNDING_RATE, PA_BINANCE_METRICS};
	static const char* const spellings[] = {"aggTrades", "fundingRate", "metrics"};
	static const char provider_csv[] = "provider,column\nexact,1.234567890123456789\n";
	const dd_view_u8 csv = bytes_of(provider_csv);
	kit k;
	kit_open(&k, t);
	for (size_t i = 0; i < sizeof kinds / sizeof *kinds; ++i)
	{
		for (int monthly = 0; monthly < 2; ++monthly)
		{
			const char* const date = monthly != 0 ? "2024-07" : "2024-07-22";
			pa_binance_file f = file_spec(PA_BINANCE_UM, kinds[i], (pa_binance_period)monthly, date);
			pa_binance_names n;
			char expected[512];
			dd_memory_file zip;
			dd_memory_file checksum;
			dd_string output = dd_string_make(NULL, 0);
			step steps[2];
			replayer r;
			result records;
			pa_binance_window window;
			dd_error err = {DD_OK, {0}};
			if (!names_of(&k, &f, &n))
			{
				continue;
			}
			(void)snprintf(expected, sizeof expected,
			               "https://data.binance.vision/data/futures/um/%s/%s/ETHUSDT/ETHUSDT-%s-%s.zip",
			               monthly != 0 ? "monthly" : "daily", spellings[i], spellings[i], date);
			DD_EXPECT_STR(t, expected, dd_string_cstr(n.zip_url));
			(void)snprintf(expected, sizeof expected, "ETHUSDT-%s-%s.csv", spellings[i], date);
			DD_EXPECT_STR(t, expected, dd_string_cstr(n.csv_name));
			zip = zip_csv(&k, &f, csv, 1);
			if (!DD_EXPECT(t, zip.p != NULL && zip.len != 0 && !k.arena.failed))
			{
				continue;
			}
			checksum = digest(&k, bytes_view(&zip), n.zip_name);
			if (!DD_EXPECT(t, checksum.p != NULL && checksum.len != 0))
			{
				continue;
			}
			steps[0] = (step){n.zip_url, bytes_view(&zip), 200, DD_OK};
			steps[1] = (step){n.checksum_url, bytes_view(&checksum), 200, DD_OK};
			if (!replayer_open(t, &r, steps, 2, 0))
			{
				continue;
			}
			/* Typed records are refused before any callback or request. */
			result_init(&records, t);
			DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
			                 pa_binance_parse_csv(&f, as_text(csv), NULL, &k.scratch, on_record, &records, &err));
			DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
			                 pa_binance_fetch(r.client, &f, NULL, t->alloc, on_record, &records, &err));
			memset(&window, 0, sizeof window);
			window.market = PA_BINANCE_UM;
			window.kind = kinds[i];
			window.period = PA_BINANCE_DAILY;
			window.symbol = f.symbol;
			window.start_date = dd_string_cstr("2024-07-22");
			window.end_date = window.start_date;
			DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
			                 pa_binance_fetch_window(r.client, &window, NULL, t->alloc, on_record, &records, &err));
			DD_EXPECT(t, r.m.next == 0 && records.count == 0);
			/* The download itself is exact. */
			if (DD_EXPECT_OK(t, pa_binance_download(r.client, &f, NULL, &k.arena, &k.scratch, &output, &err)))
			{
				DD_EXPECT(t, r.m.next == 2 && same_bytes(dd_string_bytes(output), csv));
			}
			r.m.next = 0;
			checksum.p[0] = checksum.p[0] == '0' ? '1' : '0';
			DD_EXPECT_STATUS(t, DD_CHANGED,
			                 pa_binance_download(r.client, &f, NULL, &k.arena, &k.scratch, &output, &err));
			DD_EXPECT(t, r.m.next == 2 && same_bytes(dd_string_bytes(output), csv));
			/* They take no interval. */
			f.interval = dd_string_cstr("1m");
			DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pa_binance_build_names(&f, &n, &err));
			replayer_close(t, &r);
		}
	}
	kit_close(&k);
}

typedef struct sha_case
{
	const char* text;
	const char* hex;
} sha_case;

/* FIPS 180-4's examples: the digest the sidecars are compared with is SHA-256 itself, not merely self-consistent. */
static void binance_sha256(dd_test* t)
{
	static const sha_case cases[] = {{"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
	                                 {"abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
	                                 {"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
	                                  "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"}};
	uint8_t bytes[32];
	dd_error err = {DD_OK, {0}};
	for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i)
	{
		char hex[65];
		if (DD_EXPECT_OK(t, pa_sha256(bytes_of(cases[i].text), bytes, &err)))
		{
			for (size_t j = 0; j < sizeof bytes; ++j)
			{
				(void)snprintf(hex + 2 * j, 3, "%02x", bytes[j]);
			}
			DD_EXPECT_STR(t, cases[i].hex, dd_string_cstr(hex));
		}
	}
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pa_sha256((dd_view_u8){NULL, 1}, bytes, &err));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pa_sha256(bytes_of("abc"), NULL, &err));
}

static const dd_test_case binance_cases[] = {
	{"sha256", binance_sha256},
	{"names", binance_names},
	{"download_only_kinds", binance_download_only_kinds},
	{"fixtures", binance_fixtures},
	{"archives", binance_archives},
	{"csv", binance_csv},
	{"http", binance_http},
	{"windows", binance_windows},
};

extern const dd_test_suite pa_binance_suite;
const dd_test_suite pa_binance_suite = {"binance", binance_cases, sizeof binance_cases / sizeof binance_cases[0]};
