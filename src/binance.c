/* binance.c - Binance archive names, verified downloads, the ZIP reader and typed CSV records. */

#include "binance.h"

#include <fg_source_utils.h>

#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <zlib.h>

enum
{
	BINANCE_ROW_LIMIT = 10000000,
	BINANCE_FILE_LIMIT = 3660,
	BINANCE_CHECKSUM_LIMIT = 4096,
	BINANCE_ARENA_CHUNK = 1024 * 1024
};

static const size_t binance_archive_limit = (size_t)256 * 1024 * 1024;
static const size_t binance_csv_limit = (size_t)512 * 1024 * 1024;

typedef struct binance_period
{
	int64_t begin_us;
	int64_t end_us;
	bool microseconds;
} binance_period;

static dd_status fail(dd_error* e, dd_status status, const char* text)
{
	return dd_fail(e, status, dd_string_cstr(text));
}

static size_t archive_limit(const pa_binance_limits* l)
{
	return l != NULL && l->max_archive_bytes != 0 ? l->max_archive_bytes : binance_archive_limit;
}

static size_t csv_limit(const pa_binance_limits* l)
{
	return l != NULL && l->max_csv_bytes != 0 ? l->max_csv_bytes : binance_csv_limit;
}

static size_t row_limit(const pa_binance_limits* l)
{
	return l != NULL && l->max_rows != 0 ? l->max_rows : (size_t)BINANCE_ROW_LIMIT;
}

static size_t file_limit(const pa_binance_limits* l)
{
	return l != NULL && l->max_archives != 0 ? l->max_archives : (size_t)BINANCE_FILE_LIMIT;
}

static bool valid_symbol(dd_string s)
{
	size_t i;
	if (s.p == NULL || s.len == 0 || s.len > 64)
	{
		return false;
	}
	for (i = 0; i < s.len; ++i)
	{
		uint8_t c = s.p[i];
		if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
		{
			continue;
		}
		if (c != '_' || i == 0)
		{
			return false;
		}
	}
	return true;
}

static bool valid_interval(dd_string s, pa_binance_market market)
{
	static const char* const intervals[] = {"1m", "3m", "5m",  "15m", "30m", "1h", "2h",  "4h",
	                                        "6h", "8h", "12h", "1d",  "3d",  "1w", "1mo", "1M"};
	size_t i;
	if (s.p == NULL)
	{
		return false;
	}
	if (fg_s_equal(s, "1s"))
	{
		return market == PA_BINANCE_SPOT;
	}
	for (i = 0; i < sizeof intervals / sizeof intervals[0]; ++i)
	{
		if (fg_s_equal(s, intervals[i]))
		{
			return true;
		}
	}
	return false;
}

static bool valid_file(const pa_binance_file* f)
{
	bool interval_ok;
	if (f == NULL || f->market < PA_BINANCE_SPOT || f->market > PA_BINANCE_CM || f->kind < PA_BINANCE_KLINES ||
	    f->kind > PA_BINANCE_METRICS || f->period < PA_BINANCE_DAILY || f->period > PA_BINANCE_MONTHLY ||
	    !valid_symbol(f->symbol) || (f->interval.p == NULL && f->interval.len != 0))
	{
		return false;
	}
	interval_ok = f->kind != PA_BINANCE_KLINES ? f->interval.len == 0 : valid_interval(f->interval, f->market);
	return interval_ok && f->date.p != NULL && f->date.len == (f->period == PA_BINANCE_DAILY ? 10u : 7u);
}

static dd_status period_info(const pa_binance_file* f, binance_period* p, dd_error* e)
{
	static const int32_t days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	char date[11];
	int64_t begin;
	int32_t year;
	int32_t month;
	int32_t count = 1;
	if (p == NULL || !valid_file(f))
	{
		return fail(e, DD_INVALID_ARGUMENT, "Invalid Binance market, kind, symbol, interval or date");
	}
	memcpy(date, f->date.p, f->date.len);
	if (f->period == PA_BINANCE_MONTHLY)
	{
		memcpy(date + 7, "-01", 3);
	}
	date[10] = '\0';
	if (fg_s_date(dd_string_cstr(date), &begin, NULL) != DD_OK || begin < 0)
	{
		return fail(e, DD_INVALID_ARGUMENT, "Binance date must be a real calendar date in 1970..9999");
	}
	year = (date[0] - '0') * 1000 + (date[1] - '0') * 100 + (date[2] - '0') * 10 + date[3] - '0';
	month = (date[5] - '0') * 10 + date[6] - '0';
	if (f->period == PA_BINANCE_MONTHLY)
	{
		bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
		count = days[month - 1] + (month == 2 && leap ? 1 : 0);
	}
	p->begin_us = begin * INT64_C(1000000);
	p->end_us = (begin + (int64_t)count * 86400) * INT64_C(1000000);
	p->microseconds = f->market == PA_BINANCE_SPOT && year >= 2025;
	return DD_OK;
}

dd_status pa_binance_build_names(const pa_binance_file* f, pa_binance_names* out, dd_error* e)
{
	static const char* const kinds[] = {"klines", "trades", "aggTrades", "fundingRate", "metrics"};
	pa_binance_names n;
	binance_period p;
	const char* market;
	const char* period;
	const char* kind;
	char stem[120];
	char prefix[320];
	dd_status s;
	if (out == NULL)
	{
		return fail(e, DD_INVALID_ARGUMENT, "Missing Binance names output");
	}
	s = period_info(f, &p, e);
	if (s != DD_OK)
	{
		return s;
	}
	memset(&n, 0, sizeof n);
	market = f->market == PA_BINANCE_SPOT ? "spot" : f->market == PA_BINANCE_UM ? "futures/um" : "futures/cm";
	period = f->period == PA_BINANCE_DAILY ? "daily" : "monthly";
	kind = kinds[f->kind];
	if (f->kind == PA_BINANCE_KLINES)
	{
		(void)snprintf(stem, sizeof stem, "%.*s-%.*s-%.*s", (int)f->symbol.len, (const char*)f->symbol.p,
		               (int)f->interval.len, (const char*)f->interval.p, (int)f->date.len, (const char*)f->date.p);
		(void)snprintf(prefix, sizeof prefix, "https://data.binance.vision/data/%s/%s/%s/%.*s/%.*s", market, period,
		               kind, (int)f->symbol.len, (const char*)f->symbol.p, (int)f->interval.len,
		               (const char*)f->interval.p);
	}
	else
	{
		(void)snprintf(stem, sizeof stem, "%.*s-%s-%.*s", (int)f->symbol.len, (const char*)f->symbol.p, kind,
		               (int)f->date.len, (const char*)f->date.p);
		(void)snprintf(prefix, sizeof prefix, "https://data.binance.vision/data/%s/%s/%s/%.*s", market, period, kind,
		               (int)f->symbol.len, (const char*)f->symbol.p);
	}
	(void)snprintf(n.zip_name, sizeof n.zip_name, "%s.zip", stem);
	(void)snprintf(n.csv_name, sizeof n.csv_name, "%s.csv", stem);
	(void)snprintf(n.zip_url, sizeof n.zip_url, "%s/%s", prefix, n.zip_name);
	(void)snprintf(n.checksum_url, sizeof n.checksum_url, "%s.CHECKSUM", n.zip_url);
	*out = n;
	return DD_OK;
}

static dd_status get_archive(fg_client* client, const char* url, dd_arena* arena, fg_response* out, dd_error* e)
{
	fg_header_list none;
	dd_status s;
	int32_t http;
	none.p = NULL;
	none.len = 0;
	s = fg_get(client, dd_string_cstr(url), none, arena, out, e);
	http = out->http_status;
	if (s == DD_REFUSED && http == 404)
	{
		s = DD_NOT_FOUND;
	}
	if (s == DD_OK && http != 200)
	{
		s = DD_REFUSED;
	}
	if (s != DD_OK)
	{
		(void)fail(e, s, s == DD_NOT_FOUND ? "Binance archive or checksum not found" : "Binance request failed");
	}
	return s;
}

static int32_t hex_digit(uint8_t c)
{
	if (c >= '0' && c <= '9')
	{
		return c - '0';
	}
	if (c >= 'a' && c <= 'f')
	{
		return c - 'a' + 10;
	}
	if (c >= 'A' && c <= 'F')
	{
		return c - 'A' + 10;
	}
	return -1;
}

static dd_status verify_digest(dd_view_u8 zip, dd_view_u8 checksum, const char* name, dd_error* e)
{
	uint8_t expected[32];
	uint8_t actual[32];
	uint8_t difference = 0;
	size_t i;
	size_t length = strlen(name);
	dd_status s;
	if (checksum.len != 0 && checksum.p[checksum.len - 1] == '\n')
	{
		--checksum.len;
		if (checksum.len != 0 && checksum.p[checksum.len - 1] == '\r')
		{
			--checksum.len;
		}
	}
	if (checksum.len != 66 + length || checksum.p[64] != ' ' || (checksum.p[65] != ' ' && checksum.p[65] != '*') ||
	    memcmp(checksum.p + 66, name, length) != 0)
	{
		return fail(e, DD_CHANGED, "Invalid Binance checksum filename or format");
	}
	for (i = 0; i < 32; ++i)
	{
		int32_t a = hex_digit(checksum.p[2 * i]);
		int32_t b = hex_digit(checksum.p[2 * i + 1]);
		if (a < 0 || b < 0)
		{
			return fail(e, DD_CHANGED, "Invalid Binance SHA256 digest");
		}
		expected[i] = (uint8_t)((a << 4) | b);
	}
	s = pa_sha256(zip, actual, e);
	if (s != DD_OK)
	{
		return s;
	}
	for (i = 0; i < 32; ++i)
	{
		difference |= (uint8_t)(expected[i] ^ actual[i]);
	}
	if (difference != 0)
	{
		return fail(e, DD_CHANGED, "Binance SHA256 mismatch");
	}
	return DD_OK;
}

static uint32_t zip_u16(const uint8_t* p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

static uint32_t zip_u32(const uint8_t* p)
{
	return zip_u16(p) | (zip_u16(p + 2) << 16);
}

static uint64_t zip_u64(const uint8_t* p)
{
	return zip_u32(p) | ((uint64_t)zip_u32(p + 4) << 32);
}

static bool zip_directory(dd_view_u8 zip, size_t end, size_t* offset, size_t* size, size_t* directory_end)
{
	const uint8_t* data = zip.p;
	const uint8_t* p = data + end;
	uint64_t off = zip_u32(p + 16);
	uint64_t len = zip_u32(p + 12);
	uint32_t count = zip_u16(p + 10);
	*directory_end = end;
	if (zip_u16(p + 4) != 0 || zip_u16(p + 6) != 0 || zip_u16(p + 8) != count)
	{
		return false;
	}
	if (end >= 20 && memcmp(data + end - 20, "PK\006\007", 4) == 0)
	{
		const uint8_t* locator = data + end - 20;
		const uint8_t* z;
		uint64_t position = zip_u64(locator + 8);
		if (zip_u32(locator + 4) != 0 || zip_u32(locator + 16) != 1 || position > end - 20 || end - 20 - position < 56)
		{
			return false;
		}
		z = data + (size_t)position;
		if (memcmp(z, "PK\006\006", 4) != 0 || zip_u64(z + 4) != end - 20 - position - 12 || zip_u32(z + 16) != 0 ||
		    zip_u32(z + 20) != 0 || zip_u64(z + 24) != 1 || zip_u64(z + 32) != 1 || (count != 1 && count != 65535))
		{
			return false;
		}
		if ((off != UINT32_MAX && off != zip_u64(z + 48)) || (len != UINT32_MAX && len != zip_u64(z + 40)))
		{
			return false;
		}
		off = zip_u64(z + 48);
		len = zip_u64(z + 40);
		*directory_end = (size_t)position;
	}
	else if (count != 1)
	{
		return false;
	}
	if (off > *directory_end || len > *directory_end - off)
	{
		return false;
	}
	*offset = (size_t)off;
	*size = (size_t)len;
	return true;
}

enum
{
	ZIP_UNIX_TYPE = 0170000,
	ZIP_UNIX_REGULAR = 0100000,
	ZIP_DATA_DESCRIPTOR = 0x0008
};

/* The archive's one member: where its compressed data lies, and what the central directory records of it. */
typedef struct zip_member
{
	size_t data;
	uint64_t compressed;
	uint64_t size;
	uint32_t crc;
	uint32_t method;
} zip_member;

/* The ZIP64 extended information an extra field holds (APPNOTE 4.5.3): the eight-byte value of each size its header
   marks 0xFFFFFFFF, the uncompressed size first. present says whether there is one at all. */
static bool zip64_sizes(dd_view_u8 extra, bool want_size, bool want_compressed, uint64_t* size, uint64_t* compressed,
                        bool* present)
{
	const uint8_t* p = extra.p;
	size_t length = extra.len;
	*present = false;
	while (length >= 4)
	{
		size_t field = zip_u16(p + 2);
		if (field > length - 4)
		{
			return false;
		}
		if (zip_u16(p) == 1)
		{
			const uint8_t* q = p + 4;
			if (*present || field < (size_t)(want_size ? 8 : 0) + (want_compressed ? 8 : 0))
			{
				return false;
			}
			*present = true;
			if (want_size)
			{
				*size = zip_u64(q);
				q += 8;
			}
			if (want_compressed)
			{
				*compressed = zip_u64(q);
			}
		}
		p += 4 + field;
		length -= 4 + field;
	}
	return length == 0 && (*present || (!want_size && !want_compressed));
}

/* Where the member's data lies, once its local header, its central directory entry and the data descriptor of one
   written as a stream all agree on its CRC and sizes, and its data - with the descriptor - runs up to the central
   directory, with nothing between. */
static bool zip_locate(dd_view_u8 zip, const uint8_t* central, size_t name_len, size_t directory, zip_member* m)
{
	const uint8_t* local = zip.p;
	size_t local_extra = zip_u16(local + 28);
	size_t start = 30 + name_len + local_extra;
	size_t end;
	uint64_t compressed = zip_u32(central + 20);
	uint64_t size = zip_u32(central + 24);
	uint64_t local_compressed = zip_u32(local + 18);
	uint64_t local_size = zip_u32(local + 22);
	uint32_t crc = zip_u32(central + 16);
	bool central64;
	bool local64;
	bool local_marked = local_compressed == UINT32_MAX || local_size == UINT32_MAX;
	if (!zip64_sizes(dd_view_u8_make(central + 46 + name_len, zip_u16(central + 30)), size == UINT32_MAX,
	                 compressed == UINT32_MAX, &size, &compressed, &central64) ||
	    !zip64_sizes(dd_view_u8_make(local + 30 + name_len, local_extra), local_marked, local_marked, &local_size,
	                 &local_compressed, &local64))
	{
		return false;
	}
	if (compressed > directory - start || (zip_u16(central + 10) == 0 && compressed != size))
	{
		return false;
	}
	end = start + (size_t)compressed;
	if ((zip_u16(central + 8) & ZIP_DATA_DESCRIPTOR) != 0)
	{
		/* The CRC and sizes follow the data, after a signature that may be left out, the sizes eight bytes each
		   where the local header holds ZIP64 information; what the local header says of them is not used. */
		const uint8_t* d = local + end;
		size_t wide = local64 ? 8 : 4;
		size_t gap = directory - end;
		uint64_t d_compressed;
		uint64_t d_size;
		if (gap == 8 + 2 * wide && memcmp(d, "PK\007\010", 4) == 0)
		{
			d += 4;
		}
		else if (gap != 4 + 2 * wide)
		{
			return false;
		}
		d_compressed = wide == 8 ? zip_u64(d + 4) : zip_u32(d + 4);
		d_size = wide == 8 ? zip_u64(d + 12) : zip_u32(d + 8);
		if (zip_u32(d) != crc || d_compressed != compressed || d_size != size)
		{
			return false;
		}
	}
	else if (end != directory || zip_u32(local + 14) != crc || local_compressed != compressed || local_size != size)
	{
		return false;
	}
	m->data = start;
	m->compressed = compressed;
	m->size = size;
	m->crc = crc;
	m->method = zip_u16(central + 10);
	return true;
}

static bool zip_end_record(dd_view_u8 zip, size_t i, const char* name, size_t name_len, zip_member* m)
{
	const uint8_t* local = zip.p;
	size_t offset;
	size_t size;
	size_t directory_end;
	const uint8_t* central;
	uint32_t mode;
	uint32_t flags;
	uint32_t method;
	if (!zip_directory(zip, i, &offset, &size, &directory_end) || size < 46 || size != directory_end - offset ||
	    offset < 30 || memcmp(zip.p + offset, "PK\001\002", 4) != 0)
	{
		return false;
	}
	central = local + offset;
	if (zip_u16(central + 28) != name_len || size != 46 + name_len + zip_u16(central + 30) + zip_u16(central + 32) ||
	    memcmp(central + 46, name, name_len) != 0 || zip_u16(central + 34) != 0 || zip_u32(central + 42) != 0 ||
	    zip_u16(local + 26) != name_len || offset - 30 < name_len || zip_u16(local + 28) > offset - 30 - name_len ||
	    memcmp(local + 30, name, name_len) != 0)
	{
		return false;
	}
	flags = zip_u16(central + 8);
	method = zip_u16(central + 10);
	if (flags != zip_u16(local + 6) || (flags & 0x2041u) != 0 || method != zip_u16(local + 8) ||
	    (method != 0 && method != 8))
	{
		return false;
	}
	mode = (zip_u32(central + 38) >> 16) & ZIP_UNIX_TYPE;
	if ((central[5] == 3 || central[5] == 19) && mode != 0 && mode != ZIP_UNIX_REGULAR)
	{
		return false;
	}
	if ((central[38] & 0x10u) != 0)
	{
		return false;
	}
	return zip_locate(zip, central, name_len, offset, m);
}

/* The archive's one member, if everything the archive says of it agrees: the end record and the central directory,
   the central directory and the local header, and the data descriptor of a member written as a stream. Refuses
   anything else, and anything unsafe: another member or name, a link, a device or a directory, encryption, a method
   other than stored or deflated, and bytes after the end record. */
static bool zip_envelope(dd_view_u8 zip, const char* name, zip_member* m)
{
	size_t i;
	size_t first;
	size_t name_len = strlen(name);
	if (zip.len < 22 || memcmp(zip.p, "PK\003\004", 4) != 0)
	{
		return false;
	}
	first = zip.len > 65557 ? zip.len - 65557 : 0;
	i = zip.len - 22;
	for (;;)
	{
		if (memcmp(zip.p + i, "PK\005\006", 4) == 0)
		{
			size_t comment = zip_u16(zip.p + i + 20);
			if (zip.len - i == 22 + comment)
			{
				return zip_end_record(zip, i, name, name_len, m);
			}
		}
		if (i == first)
		{
			break;
		}
		--i;
	}
	return false;
}

static dd_status csv_append(dd_memory_file* csv, const uint8_t* p, size_t len, dd_error* e)
{
	if (dd_memory_file_write_at(csv, csv->len, dd_view_u8_make(p, len)) != DD_OK)
	{
		return fail(e, DD_NO_MEMORY, "Out of memory decompressing Binance ZIP");
	}
	return DD_OK;
}

static dd_status zip_inflate(const uint8_t* in, const zip_member* m, dd_memory_file* csv, uint64_t* total, dd_error* e)
{
	z_stream z;
	uint8_t block[8192];
	size_t left = (size_t)m->compressed;
	int rc;
	dd_status s = DD_OK;
	memset(&z, 0, sizeof z);
	if (inflateInit2(&z, -MAX_WBITS) != Z_OK)
	{
		return fail(e, DD_NO_MEMORY, "Cannot start ZIP decompression");
	}
	do
	{
		size_t produced;
		if (z.avail_in == 0 && left != 0)
		{
			z.avail_in = left > UINT_MAX ? UINT_MAX : (uInt)left;
			z.next_in = (Bytef*)(uintptr_t)in;
			in += z.avail_in;
			left -= z.avail_in;
		}
		z.next_out = block;
		z.avail_out = (uInt)sizeof block;
		rc = inflate(&z, Z_NO_FLUSH);
		produced = sizeof block - z.avail_out;
		if (produced > m->size - *total)
		{
			rc = Z_DATA_ERROR;
			break;
		}
		if (produced != 0)
		{
			s = csv_append(csv, block, produced, e);
			if (s != DD_OK)
			{
				break;
			}
			*total += produced;
		}
	} while (rc == Z_OK);
	if (s == DD_OK && (rc != Z_STREAM_END || left != 0 || z.avail_in != 0))
	{
		s = rc == Z_MEM_ERROR ? fail(e, DD_NO_MEMORY, "Out of memory decompressing Binance ZIP")
		                      : fail(e, DD_MALFORMED, "Corrupt Binance ZIP data, size or CRC");
	}
	(void)inflateEnd(&z);
	return s;
}

/* The member's bytes: stored, or inflated with zlib a block at a time, so memory follows what the data really holds
   rather than what its header claims. They must be exactly the size the archive records, with its CRC. */
static dd_status zip_extract(dd_view_u8 zip, const zip_member* m, size_t limit, dd_memory_file* csv, dd_error* e)
{
	const uint8_t* in = zip.p + m->data;
	uint64_t total = 0;
	dd_status s;
	if (m->size > limit)
	{
		return fail(e, DD_LIMIT, "Binance ZIP member exceeds decompression limit");
	}
	if (m->method == 0)
	{
		s = csv_append(csv, in, (size_t)m->size, e);
		total = m->size;
	}
	else
	{
		s = zip_inflate(in, m, csv, &total, e);
	}
	if (s == DD_OK && (total != m->size || crc32_z(0, csv->p, csv->len) != m->crc))
	{
		s = fail(e, DD_MALFORMED, "Corrupt Binance ZIP data, size or CRC");
	}
	return s;
}

static dd_status download_into(fg_client* client, const pa_binance_names* names, const pa_binance_limits* limits,
                               dd_arena* arena, dd_arena* scratch, dd_string* csv, dd_error* e)
{
	fg_response zip;
	fg_response checksum;
	dd_memory_file result;
	zip_member member;
	dd_view_u8 zip_bytes;
	dd_status s = get_archive(client, names->zip_url, scratch, &zip, e);
	if (s != DD_OK)
	{
		return s;
	}
	if (zip.body.len > archive_limit(limits))
	{
		return fail(e, DD_LIMIT, "Binance compressed archive exceeds limit");
	}
	s = get_archive(client, names->checksum_url, scratch, &checksum, e);
	if (s == DD_NOT_FOUND)
	{
		s = fail(e, DD_CHANGED, "Binance checksum sidecar is missing");
	}
	if (s != DD_OK)
	{
		return s;
	}
	if (checksum.body.len > BINANCE_CHECKSUM_LIMIT)
	{
		return fail(e, DD_LIMIT, "Binance checksum exceeds limit");
	}
	zip_bytes = dd_memory_file_bytes(&zip.body);
	s = verify_digest(zip_bytes, dd_memory_file_bytes(&checksum.body), names->zip_name, e);
	if (s != DD_OK)
	{
		return s;
	}
	if (!zip_envelope(zip_bytes, names->csv_name, &member))
	{
		return fail(e, DD_MALFORMED, "Incomplete or unsupported Binance ZIP envelope");
	}
	dd_memory_file_growable(&result, arena);
	s = zip_extract(zip_bytes, &member, csv_limit(limits), &result, e);
	if (s == DD_OK)
	{
		*csv = dd_string_make(result.p, result.len);
	}
	return s;
}

dd_status pa_binance_download(fg_client* client, const pa_binance_file* f, const pa_binance_limits* limits,
                              dd_arena* arena, dd_arena* scratch, dd_string* csv, dd_error* e)
{
	pa_binance_names names;
	dd_arena_mark arena_mark;
	dd_arena_mark scratch_mark;
	dd_status s;
	if (client == NULL || arena == NULL || scratch == NULL || arena == scratch || csv == NULL)
	{
		return fail(e, DD_INVALID_ARGUMENT, "Invalid Binance client or output");
	}
	s = pa_binance_build_names(f, &names, e);
	if (s != DD_OK)
	{
		return s;
	}
	arena_mark = dd_arena_save(arena);
	scratch_mark = dd_arena_save(scratch);
	s = download_into(client, &names, limits, arena, scratch, csv, e);
	if (s != DD_OK)
	{
		dd_arena_restore(arena, arena_mark);
	}
	dd_arena_restore(scratch, scratch_mark);
	return s;
}

typedef struct binance_csv
{
	const pa_binance_file* file;
	binance_period period;
	pa_binance_callback callback;
	void* user;
	dd_arena* scratch;
	size_t rows;
	size_t limit;
} binance_csv;

/* A nonnegative JSON number's lexeme; with out, an exact uint64 of decimal digits alone. */
static dd_status number(dd_string text, dd_arena* scratch, uint64_t* out, dd_error* e)
{
	size_t i;
	fg_json* v = NULL;
	dd_arena_mark mark;
	dd_status s;
	if (text.len == 0 || text.p[0] == '-' || text.len > 256)
	{
		return fail(e, text.len > 256 ? DD_LIMIT : DD_MALFORMED, "Invalid Binance numeric field");
	}
	if (out != NULL)
	{
		for (i = 0; i < text.len; ++i)
		{
			if (text.p[i] < '0' || text.p[i] > '9')
			{
				return fail(e, DD_MALFORMED, "Binance integer must contain decimal digits only");
			}
		}
	}
	mark = dd_arena_save(scratch);
	s = fg_json_new_number(text, scratch, &v, e);
	if (s == DD_OK && out != NULL)
	{
		s = fg_json_u64(v, out, e);
	}
	dd_arena_restore(scratch, mark);
	if (s != DD_OK && s != DD_LIMIT && s != DD_NO_MEMORY)
	{
		return fail(e, DD_MALFORMED, "Invalid Binance numeric field");
	}
	return s;
}

static dd_status timestamp(dd_string text, const binance_csv* c, int64_t* out, dd_error* e)
{
	uint64_t value;
	uint64_t factor = c->period.microseconds ? 1 : 1000;
	dd_status s = number(text, c->scratch, &value, e);
	if (s != DD_OK)
	{
		return s;
	}
	if (value > (uint64_t)INT64_MAX / factor)
	{
		return fail(e, DD_LIMIT, "Binance timestamp exceeds int64 microseconds");
	}
	*out = (int64_t)(value * factor);
	return DD_OK;
}

static dd_status parse_boolean(dd_string text, bool* out, dd_error* e)
{
	if (fg_s_iequal(text, dd_string_cstr("true")))
	{
		*out = true;
	}
	else if (fg_s_iequal(text, dd_string_cstr("false")))
	{
		*out = false;
	}
	else
	{
		return fail(e, DD_MALFORMED, "Invalid Binance boolean");
	}
	return DD_OK;
}

static bool column(dd_string s, const char* a, const char* b, const char* c)
{
	return fg_s_equal(s, a) || (b != NULL && fg_s_equal(s, b)) || (c != NULL && fg_s_equal(s, c));
}

static bool is_header(const pa_binance_file* file, dd_view_string fields)
{
	const dd_string* f = fields.p;
	bool cm = file->market == PA_BINANCE_CM;
	if (file->kind == PA_BINANCE_TRADES)
	{
		return column(f[0], "id", "trade_id", NULL) && fg_s_equal(f[1], "price") && fg_s_equal(f[2], "qty") &&
		       column(f[3], cm ? "base_qty" : "quote_qty", cm ? "baseQty" : "quoteQty", NULL) &&
		       fg_s_equal(f[4], "time") && column(f[5], "is_buyer_maker", "isBuyerMaker", NULL) &&
		       (fields.len == 6 || column(f[6], "is_best_match", "isBestMatch", NULL));
	}
	/* Binance's published CM klines label the base-asset columns quote_volume and taker_buy_quote_volume, exactly as
	   UM does; the values stay base. */
	return column(f[0], "open_time", "openTime", NULL) && fg_s_equal(f[1], "open") && fg_s_equal(f[2], "high") &&
	       fg_s_equal(f[3], "low") && fg_s_equal(f[4], "close") && fg_s_equal(f[5], "volume") &&
	       column(f[6], "close_time", "closeTime", NULL) &&
	       column(f[7], cm ? "base_volume" : "quote_volume", cm ? "base_asset_volume" : "quote_asset_volume",
	              cm ? "quote_volume" : NULL) &&
	       column(f[8], "count", "number_of_trades", NULL) &&
	       column(f[9], "taker_buy_volume", cm ? NULL : "taker_buy_base_asset_volume", NULL) &&
	       column(f[10], cm ? "taker_buy_base_volume" : "taker_buy_quote_volume",
	              cm ? "taker_buy_base_asset_volume" : "taker_buy_quote_asset_volume",
	              cm ? "taker_buy_quote_volume" : NULL) &&
	       fg_s_equal(f[11], "ignore");
}

static dd_status kline_row(binance_csv* c, const dd_string* f, pa_binance_kline* k, int64_t* time, dd_error* e)
{
	size_t i;
	dd_status s = timestamp(f[0], c, &k->open_time_us, e);
	if (s == DD_OK)
	{
		s = timestamp(f[6], c, &k->close_time_us, e);
	}
	if (s == DD_OK)
	{
		s = number(f[8], c->scratch, &k->trade_count, e);
	}
	for (i = 1; s == DD_OK && i < 12; ++i)
	{
		if (i != 6 && i != 8)
		{
			s = number(f[i], c->scratch, NULL, e);
		}
	}
	if (s != DD_OK)
	{
		return s;
	}
	if (k->close_time_us < k->open_time_us)
	{
		return fail(e, DD_MALFORMED, "Binance kline closes before it opens");
	}
	k->open = f[1];
	k->high = f[2];
	k->low = f[3];
	k->close = f[4];
	k->volume = f[5];
	k->asset_volume = f[7];
	k->taker_buy_volume = f[9];
	k->taker_buy_asset_volume = f[10];
	k->ignore = f[11];
	*time = k->open_time_us;
	return DD_OK;
}

static dd_status trade_row(binance_csv* c, dd_view_string fields, pa_binance_trade* t, int64_t* time, dd_error* e)
{
	const dd_string* f = fields.p;
	size_t i;
	dd_status s = number(f[0], c->scratch, &t->id, e);
	for (i = 1; s == DD_OK && i <= 3; ++i)
	{
		s = number(f[i], c->scratch, NULL, e);
	}
	if (s == DD_OK)
	{
		s = timestamp(f[4], c, &t->time_us, e);
	}
	if (s == DD_OK)
	{
		s = parse_boolean(f[5], &t->buyer_maker, e);
	}
	if (s == DD_OK && fields.len == 7)
	{
		s = parse_boolean(f[6], &t->best_match, e);
		t->has_best_match = true;
	}
	if (s != DD_OK)
	{
		return s;
	}
	t->price = f[1];
	t->quantity = f[2];
	t->asset_quantity = f[3];
	*time = t->time_us;
	return DD_OK;
}

static dd_status csv_row(void* user, dd_view_string fields, size_t row, dd_error* e)
{
	binance_csv* c = (binance_csv*)user;
	pa_binance_record r;
	dd_status s;
	int64_t time = 0;
	size_t expected = c->file->kind == PA_BINANCE_KLINES ? 12u : c->file->market == PA_BINANCE_SPOT ? 7u : 6u;
	if (fields.len != expected)
	{
		return fail(e, DD_MALFORMED, "Unexpected Binance CSV column count");
	}
	if (row == 0 && is_header(c->file, fields))
	{
		return DD_OK;
	}
	if (c->rows >= c->limit)
	{
		return fail(e, DD_LIMIT, "Binance CSV row limit exceeded");
	}
	memset(&r, 0, sizeof r);
	r.kind = c->file->kind;
	r.fields = fields;
	r.row_index = c->rows;
	if (r.kind == PA_BINANCE_KLINES)
	{
		s = kline_row(c, fields.p, &r.value.kline, &time, e);
	}
	else
	{
		s = trade_row(c, fields, &r.value.trade, &time, e);
	}
	if (s != DD_OK)
	{
		return s;
	}
	if (time < c->period.begin_us || time >= c->period.end_us)
	{
		return fail(e, DD_MALFORMED, "Binance timestamp is outside its archive period");
	}
	++c->rows;
	return c->callback(c->user, c->file, &r, e);
}

dd_status pa_binance_parse_csv(const pa_binance_file* f, dd_string csv, const pa_binance_limits* limits,
                               dd_arena* scratch, pa_binance_callback cb, void* user, dd_error* e)
{
	binance_csv c;
	dd_status s;
	if (f == NULL || cb == NULL || scratch == NULL || (csv.p == NULL && csv.len != 0) ||
	    (f->kind != PA_BINANCE_KLINES && f->kind != PA_BINANCE_TRADES))
	{
		return fail(e, DD_INVALID_ARGUMENT, "Typed Binance records require klines or trades");
	}
	memset(&c, 0, sizeof c);
	s = period_info(f, &c.period, e);
	if (s != DD_OK)
	{
		return s;
	}
	if (csv.len > csv_limit(limits))
	{
		return fail(e, DD_LIMIT, "Binance CSV exceeds byte limit");
	}
	c.file = f;
	c.callback = cb;
	c.user = user;
	c.scratch = scratch;
	c.limit = row_limit(limits);
	s = fg_csv_parse(csv, scratch, csv_row, &c, e);
	if (s == DD_OK && c.rows == 0)
	{
		return fail(e, DD_MALFORMED, "Binance CSV contains no data rows");
	}
	return s;
}

dd_status pa_binance_fetch(fg_client* client, const pa_binance_file* f, const pa_binance_limits* limits,
                           const dd_allocator* alloc, pa_binance_callback cb, void* user, dd_error* e)
{
	dd_arena arena;
	dd_arena scratch;
	dd_string csv = dd_string_make(NULL, 0);
	dd_status s;
	if (f == NULL || cb == NULL || alloc == NULL || (f->kind != PA_BINANCE_KLINES && f->kind != PA_BINANCE_TRADES))
	{
		return fail(e, DD_INVALID_ARGUMENT, "Typed Binance records require klines or trades");
	}
	dd_arena_init_growable(&arena, alloc, BINANCE_ARENA_CHUNK);
	dd_arena_init_growable(&scratch, alloc, BINANCE_ARENA_CHUNK);
	s = pa_binance_download(client, f, limits, &arena, &scratch, &csv, e);
	if (s == DD_OK)
	{
		s = pa_binance_parse_csv(f, csv, limits, &scratch, cb, user, e);
	}
	dd_arena_free(&scratch);
	dd_arena_free(&arena);
	return s;
}

dd_status pa_binance_fetch_window(fg_client* client, const pa_binance_window* w, const pa_binance_limits* limits,
                                  const dd_allocator* alloc, pa_binance_callback cb, void* user, dd_error* e)
{
	pa_binance_file f;
	binance_period p;
	int64_t start;
	int64_t end;
	int64_t day;
	size_t count = 0;
	size_t i;
	uint8_t date[FG_S_TIME_TEXT];
	size_t date_len;
	dd_status s;
	if (client == NULL || w == NULL || cb == NULL || (w->kind != PA_BINANCE_KLINES && w->kind != PA_BINANCE_TRADES) ||
	    fg_s_date(w->start_date, &start, NULL) != DD_OK || fg_s_date(w->end_date, &end, NULL) != DD_OK || start < 0 ||
	    end < start)
	{
		return fail(e, DD_INVALID_ARGUMENT, "Binance requires an explicit ordered date window");
	}
	memset(&f, 0, sizeof f);
	memset(&p, 0, sizeof p);
	f.market = w->market;
	f.kind = w->kind;
	f.period = w->period;
	f.symbol = w->symbol;
	f.interval = w->interval;
	date_len = w->period == PA_BINANCE_MONTHLY ? 7u : 10u;
	day = start;
	do
	{
		s = fg_s_format_time(day, dd_slice_u8_make(date, sizeof date), true, e);
		if (s != DD_OK)
		{
			return s;
		}
		f.date = dd_string_make(date, date_len);
		s = period_info(&f, &p, e);
		if (s != DD_OK)
		{
			return s;
		}
		if (++count > file_limit(limits))
		{
			return fail(e, DD_LIMIT, "Binance window exceeds archive limit");
		}
		day = p.end_us / INT64_C(1000000);
	} while (day <= end);
	day = start;
	for (i = 0; i < count; ++i)
	{
		s = fg_s_format_time(day, dd_slice_u8_make(date, sizeof date), true, e);
		if (s == DD_OK)
		{
			f.date = dd_string_make(date, date_len);
			s = period_info(&f, &p, e);
		}
		if (s == DD_OK)
		{
			s = pa_binance_fetch(client, &f, limits, alloc, cb, user, e);
		}
		if (s != DD_OK)
		{
			return s;
		}
		day = p.end_us / INT64_C(1000000);
	}
	return DD_OK;
}
