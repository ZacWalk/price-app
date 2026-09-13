#include "fg_binance.h"
#include <fg_source_utils.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#else
#include <openssl/evp.h>
#endif

#define BINANCE_ARCHIVE_LIMIT ((size_t)256 * 1024 * 1024)
#define BINANCE_CSV_LIMIT ((size_t)512 * 1024 * 1024)
#define BINANCE_ROW_LIMIT ((size_t)10000000)
#define BINANCE_FILE_LIMIT ((size_t)3660)

typedef struct binance_period
{
	int64_t begin_us, end_us;
	int microseconds;
} binance_period;

static size_t archive_limit(const fg_binance_limits* l)
{
	return l && l->max_archive_bytes ? l->max_archive_bytes : BINANCE_ARCHIVE_LIMIT;
}
static size_t csv_limit(const fg_binance_limits* l)
{
	return l && l->max_csv_bytes ? l->max_csv_bytes : BINANCE_CSV_LIMIT;
}
static size_t row_limit(const fg_binance_limits* l)
{
	return l && l->max_rows ? l->max_rows : BINANCE_ROW_LIMIT;
}
static size_t file_limit(const fg_binance_limits* l)
{
	return l && l->max_archives ? l->max_archives : BINANCE_FILE_LIMIT;
}

static int valid_symbol(fg_str s)
{
	size_t i;
	if (!s.data || !s.len || s.len > 64) return 0;
	for (i = 0; i < s.len; ++i)
	{
		char c = s.data[i];
		if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) continue;
		if (c != '_' || !i) return 0;
	}
	return 1;
}

static int valid_interval(fg_str s, fg_binance_market market)
{
	static const char* const intervals[] = {"1m", "3m", "5m",  "15m", "30m", "1h", "2h",  "4h",
	                                        "6h", "8h", "12h", "1d",  "3d",  "1w", "1mo", "1M"};
	size_t i;
	if (!s.data) return 0;
	if (fg_str_equal(s, FG_STR("1s"))) return market == FG_BINANCE_SPOT;
	for (i = 0; i < sizeof(intervals) / sizeof(*intervals); ++i)
		if (fg_str_equal(s, FG_STR(intervals[i]))) return 1;
	return 0;
}

static fg_status period_info(const fg_binance_file* f, binance_period* p, fg_error* e)
{
	static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	char date[11];
	int64_t begin;
	int year, month, count = 1;
	if (!f || !p || f->market < FG_BINANCE_SPOT || f->market > FG_BINANCE_CM || f->kind < FG_BINANCE_KLINES ||
	    f->kind > FG_BINANCE_METRICS || f->period < FG_BINANCE_DAILY || f->period > FG_BINANCE_MONTHLY ||
	    !valid_symbol(f->symbol) || (!f->interval.data && f->interval.len) ||
	    (f->kind != FG_BINANCE_KLINES ? f->interval.len != 0 : !valid_interval(f->interval, f->market)) ||
	    !f->date.data || f->date.len != (f->period == FG_BINANCE_DAILY ? 10u : 7u))
		return fg_fail(e, FG_INVALID, "Invalid Binance market, kind, symbol, interval or date");
	memcpy(date, f->date.data, f->date.len);
	if (f->period == FG_BINANCE_MONTHLY) memcpy(date + 7, "-01", 3);
	date[10] = 0;
	if (fg_s_date(FG_STR(date), &begin, NULL) != FG_OK || begin < 0)
		return fg_fail(e, FG_INVALID, "Binance date must be a real calendar date in 1970..9999");
	year = (date[0] - '0') * 1000 + (date[1] - '0') * 100 + (date[2] - '0') * 10 + date[3] - '0';
	month = (date[5] - '0') * 10 + date[6] - '0';
	if (f->period == FG_BINANCE_MONTHLY)
		count = days[month - 1] + (month == 2 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0));
	p->begin_us = begin * INT64_C(1000000);
	p->end_us = (begin + (int64_t)count * 86400) * INT64_C(1000000);
	p->microseconds = f->market == FG_BINANCE_SPOT && year >= 2025;
	return FG_OK;
}

fg_status fg_binance_build_names(const fg_binance_file* f, fg_binance_names* out, fg_error* e)
{
	static const char* const kinds[] = {"klines", "trades", "aggTrades", "fundingRate", "metrics"};
	fg_binance_names n = {0};
	binance_period p;
	const char *market, *period, *kind;
	char stem[120], prefix[320];
	fg_status s;
	if (!out) return fg_fail(e, FG_INVALID, "Missing Binance names output");
	s = period_info(f, &p, e);
	if (s != FG_OK) return s;
	market = f->market == FG_BINANCE_SPOT ? "spot" : f->market == FG_BINANCE_UM ? "futures/um" : "futures/cm";
	period = f->period == FG_BINANCE_DAILY ? "daily" : "monthly";
	kind = kinds[f->kind];
	if (f->kind == FG_BINANCE_KLINES)
	{
		(void)snprintf(stem, sizeof(stem), "%.*s-%.*s-%.*s", (int)f->symbol.len, f->symbol.data, (int)f->interval.len,
		               f->interval.data, (int)f->date.len, f->date.data);
		(void)snprintf(prefix, sizeof(prefix), "https://data.binance.vision/data/%s/%s/%s/%.*s/%.*s", market, period,
		               kind, (int)f->symbol.len, f->symbol.data, (int)f->interval.len, f->interval.data);
	}
	else
	{
		(void)snprintf(stem, sizeof(stem), "%.*s-%s-%.*s", (int)f->symbol.len, f->symbol.data, kind, (int)f->date.len,
		               f->date.data);
		(void)snprintf(prefix, sizeof(prefix), "https://data.binance.vision/data/%s/%s/%s/%.*s", market, period, kind,
		               (int)f->symbol.len, f->symbol.data);
	}
	(void)snprintf(n.zip_name, sizeof(n.zip_name), "%s.zip", stem);
	(void)snprintf(n.csv_name, sizeof(n.csv_name), "%s.csv", stem);
	(void)snprintf(n.zip_url, sizeof(n.zip_url), "%s/%s", prefix, n.zip_name);
	(void)snprintf(n.checksum_url, sizeof(n.checksum_url), "%s.CHECKSUM", n.zip_url);
	*out = n;
	return FG_OK;
}

static fg_status get_archive(fg_client* client, const char* url, fg_response* out, fg_error* e)
{
	fg_status s = fg_get(client, FG_STR(url), NULL, 0, out, e);
	int http = out->status;
	if (s == FG_HTTP && http == 404) s = FG_NOT_FOUND;
	if (s == FG_OK && http != 200) s = FG_HTTP;
	if (s != FG_OK)
	{
		fg_fail(e, s, s == FG_NOT_FOUND ? "Binance archive or checksum not found" : "Binance request failed");
		if (e) e->http_status = http;
	}
	return s;
}

static int hex_digit(unsigned char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

fg_status fg_binance_sha256(fg_str data, unsigned char digest[32], fg_error* e)
{
	if (!digest || (!data.data && data.len)) return fg_fail(e, FG_INVALID, "Invalid SHA256 input");
#ifdef _WIN32
	{
		/* BCrypt hashes at most 4 GiB a call. */
		BCRYPT_HASH_HANDLE hash = NULL;
		const unsigned char* next = (const unsigned char*)data.data;
		size_t left = data.len;
		int ok = BCRYPT_SUCCESS(BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash, NULL, 0, NULL, 0, 0));
		while (ok && left)
		{
			ULONG part = left > 0x40000000u ? 0x40000000u : (ULONG)left;
			ok = BCRYPT_SUCCESS(BCryptHashData(hash, (PUCHAR)next, part, 0));
			next += part;
			left -= part;
		}
		if (ok) ok = BCRYPT_SUCCESS(BCryptFinishHash(hash, digest, 32, 0));
		if (hash) BCryptDestroyHash(hash);
		if (!ok) return fg_fail(e, FG_IO, "BCrypt SHA256 operation failed");
	}
#else
	{
		unsigned int length = 0;
		if (EVP_Digest(data.data, data.len, digest, &length, EVP_sha256(), NULL) != 1 || length != 32)
			return fg_fail(e, FG_IO, "OpenSSL SHA256 operation failed");
	}
#endif
	return FG_OK;
}

static fg_status verify_digest(fg_str zip, fg_str checksum, const char* name, fg_error* e)
{
	unsigned char expected[32], actual[32], difference = 0;
	size_t i, length = strlen(name);
	fg_status s;
	if (checksum.len && checksum.data[checksum.len - 1] == '\n')
	{
		--checksum.len;
		if (checksum.len && checksum.data[checksum.len - 1] == '\r') --checksum.len;
	}
	if (checksum.len != 66 + length || checksum.data[64] != ' ' ||
	    (checksum.data[65] != ' ' && checksum.data[65] != '*') || memcmp(checksum.data + 66, name, length) != 0)
		return fg_fail(e, FG_CHECKSUM, "Invalid Binance checksum filename or format");
	for (i = 0; i < 32; ++i)
	{
		int a = hex_digit((unsigned char)checksum.data[2 * i]);
		int b = hex_digit((unsigned char)checksum.data[2 * i + 1]);
		if (a < 0 || b < 0) return fg_fail(e, FG_CHECKSUM, "Invalid Binance SHA256 digest");
		expected[i] = (unsigned char)((a << 4) | b);
	}
	s = fg_binance_sha256(zip, actual, e);
	if (s != FG_OK) return s;
	for (i = 0; i < 32; ++i) difference |= (unsigned char)(expected[i] ^ actual[i]);
	if (difference) return fg_fail(e, FG_CHECKSUM, "Binance SHA256 mismatch");
	return FG_OK;
}

static uint32_t zip_u16(const unsigned char* p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}
static uint32_t zip_u32(const unsigned char* p)
{
	return zip_u16(p) | (zip_u16(p + 2) << 16);
}
static uint64_t zip_u64(const unsigned char* p)
{
	return zip_u32(p) | ((uint64_t)zip_u32(p + 4) << 32);
}

static int zip_directory(fg_str zip, size_t end, size_t* offset, size_t* size, size_t* directory_end)
{
	const unsigned char *data = (const unsigned char*)zip.data, *p = data + end;
	uint64_t off = zip_u32(p + 16), len = zip_u32(p + 12);
	uint32_t count = zip_u16(p + 10);
	*directory_end = end;
	if (zip_u16(p + 4) || zip_u16(p + 6) || zip_u16(p + 8) != count) return 0;
	if (end >= 20 && memcmp(data + end - 20, "PK\006\007", 4) == 0)
	{
		const unsigned char *locator = data + end - 20, *z;
		uint64_t position = zip_u64(locator + 8);
		if (zip_u32(locator + 4) || zip_u32(locator + 16) != 1 || position > end - 20 || end - 20 - position < 56)
			return 0;
		z = data + (size_t)position;
		if (memcmp(z, "PK\006\006", 4) != 0 || zip_u64(z + 4) != end - 20 - position - 12 || zip_u32(z + 16) ||
		    zip_u32(z + 20) || zip_u64(z + 24) != 1 || zip_u64(z + 32) != 1 || (count != 1 && count != 65535))
			return 0;
		if ((off != UINT32_MAX && off != zip_u64(z + 48)) || (len != UINT32_MAX && len != zip_u64(z + 40))) return 0;
		off = zip_u64(z + 48);
		len = zip_u64(z + 40);
		*directory_end = (size_t)position;
	}
	else if (count != 1) return 0;
	if (off > *directory_end || len > *directory_end - off) return 0;
	*offset = (size_t)off;
	*size = (size_t)len;
	return 1;
}

#define ZIP_UNIX_TYPE 0170000u
#define ZIP_UNIX_REGULAR 0100000u
#define ZIP_DATA_DESCRIPTOR 0x0008u

/* The archive's one member: where its compressed data lies, and what the central directory records of it. */
typedef struct zip_member
{
	size_t data;
	uint64_t compressed, size;
	uint32_t crc, method;
} zip_member;

/* The ZIP64 extended information an extra field holds (APPNOTE 4.5.3): the eight-byte value of each size its header
   marks 0xFFFFFFFF, the uncompressed size first. present says whether there is one at all. */
static int zip64_sizes(const unsigned char* extra, size_t length, int want_size, int want_compressed, uint64_t* size,
                       uint64_t* compressed, int* present)
{
	*present = 0;
	while (length >= 4)
	{
		size_t field = zip_u16(extra + 2);
		if (field > length - 4) return 0;
		if (zip_u16(extra) == 1)
		{
			const unsigned char* p = extra + 4;
			if (*present || field < (size_t)(want_size ? 8 : 0) + (want_compressed ? 8 : 0)) return 0;
			*present = 1;
			if (want_size)
			{
				*size = zip_u64(p);
				p += 8;
			}
			if (want_compressed) *compressed = zip_u64(p);
		}
		extra += 4 + field;
		length -= 4 + field;
	}
	return length == 0 && (*present || (!want_size && !want_compressed));
}

/* Where the member's data lies, once its local header, its central directory entry and the data descriptor of one
   written as a stream all agree on its CRC and sizes, and its data - with the descriptor - runs up to the central
   directory, with nothing between. */
static int zip_locate(fg_str zip, const unsigned char* central, size_t name_len, size_t directory, zip_member* m)
{
	const unsigned char* local = (const unsigned char*)zip.data;
	size_t local_extra = zip_u16(local + 28), start = 30 + name_len + local_extra, end;
	uint64_t compressed = zip_u32(central + 20), size = zip_u32(central + 24);
	uint64_t local_compressed = zip_u32(local + 18), local_size = zip_u32(local + 22);
	uint32_t crc = zip_u32(central + 16);
	int central64, local64, local_marked = local_compressed == UINT32_MAX || local_size == UINT32_MAX;
	if (!zip64_sizes(central + 46 + name_len, zip_u16(central + 30), size == UINT32_MAX, compressed == UINT32_MAX,
	                 &size, &compressed, &central64) ||
	    !zip64_sizes(local + 30 + name_len, local_extra, local_marked, local_marked, &local_size, &local_compressed,
	                 &local64))
		return 0;
	if (compressed > directory - start || (zip_u16(central + 10) == 0 && compressed != size)) return 0;
	end = start + (size_t)compressed;
	if (zip_u16(central + 8) & ZIP_DATA_DESCRIPTOR)
	{
		/* The CRC and sizes follow the data, after a signature that may be left out, the sizes eight bytes each
		   where the local header holds ZIP64 information; what the local header says of them is not used. */
		const unsigned char* d = local + end;
		size_t wide = local64 ? 8 : 4, gap = directory - end;
		if (gap == 8 + 2 * wide && memcmp(d, "PK\007\010", 4) == 0) d += 4;
		else if (gap != 4 + 2 * wide) return 0;
		if (zip_u32(d) != crc || (wide == 8 ? zip_u64(d + 4) : zip_u32(d + 4)) != compressed ||
		    (wide == 8 ? zip_u64(d + 12) : zip_u32(d + 8)) != size)
			return 0;
	}
	else if (end != directory || zip_u32(local + 14) != crc || local_compressed != compressed || local_size != size)
	{
		return 0;
	}
	m->data = start;
	m->compressed = compressed;
	m->size = size;
	m->crc = crc;
	m->method = zip_u16(central + 10);
	return 1;
}

/* The archive's one member, if everything the archive says of it agrees: the end record and the central directory,
   the central directory and the local header, and the data descriptor of a member written as a stream. Refuses
   anything else, and anything unsafe: another member or name, a link, a device or a directory, encryption, a method
   other than stored or deflated, and bytes after the end record. */
static int zip_envelope(fg_str zip, const char* name, zip_member* m)
{
	size_t i, first;
	const unsigned char* local = (const unsigned char*)zip.data;
	size_t name_len = strlen(name);
	if (zip.len < 22 || memcmp(zip.data, "PK\003\004", 4) != 0) return 0;
	first = zip.len > 65557 ? zip.len - 65557 : 0;
	i = zip.len - 22;
	for (;;)
	{
		if (memcmp(zip.data + i, "PK\005\006", 4) == 0)
		{
			const unsigned char* p = (const unsigned char*)zip.data + i;
			size_t comment = zip_u16(p + 20);
			if (zip.len - i == 22 + comment)
			{
				size_t offset, size, directory_end;
				const unsigned char* central;
				uint32_t mode, flags, method;
				if (!zip_directory(zip, i, &offset, &size, &directory_end) || size < 46 ||
				    size != directory_end - offset || offset < 30 || memcmp(zip.data + offset, "PK\001\002", 4) != 0)
					return 0;
				central = local + offset;
				if (zip_u16(central + 28) != name_len ||
				    size != 46 + name_len + zip_u16(central + 30) + zip_u16(central + 32) ||
				    memcmp(central + 46, name, name_len) != 0 || zip_u16(central + 34) != 0 ||
				    zip_u32(central + 42) != 0 || zip_u16(local + 26) != name_len || offset - 30 < name_len ||
				    zip_u16(local + 28) > offset - 30 - name_len || memcmp(local + 30, name, name_len) != 0)
					return 0;
				flags = zip_u16(central + 8);
				method = zip_u16(central + 10);
				if (flags != zip_u16(local + 6) || (flags & 0x2041u) || method != zip_u16(local + 8) ||
				    (method != 0 && method != 8))
					return 0;
				mode = (zip_u32(central + 38) >> 16) & ZIP_UNIX_TYPE;
				if ((central[5] == 3 || central[5] == 19) && mode && mode != ZIP_UNIX_REGULAR) return 0;
				if (central[38] & 0x10u) return 0;
				return zip_locate(zip, central, name_len, offset, m);
			}
		}
		if (i == first) break;
		--i;
	}
	return 0;
}

/* The member's bytes: stored, or inflated with zlib a block at a time, so memory follows what the data really holds
   rather than what its header claims. They must be exactly the size the archive records, with its CRC. */
static fg_status zip_extract(fg_str zip, const zip_member* m, size_t limit, fg_buffer* csv, fg_error* e)
{
	const unsigned char* in = (const unsigned char*)zip.data + m->data;
	uint64_t total = 0;
	fg_status s = FG_OK;
	if (m->size > limit) return fg_fail(e, FG_LIMIT, "Binance ZIP member exceeds decompression limit");
	if (m->method == 0)
	{
		s = fg_buffer_append(csv, in, (size_t)m->size, e);
		total = m->size;
	}
	else
	{
		z_stream z;
		unsigned char block[32768];
		size_t left = (size_t)m->compressed;
		int rc;
		memset(&z, 0, sizeof(z));
		if (inflateInit2(&z, -MAX_WBITS) != Z_OK) return fg_fail(e, FG_NOMEM, "Cannot start ZIP decompression");
		do
		{
			size_t produced;
			if (!z.avail_in && left)
			{
				z.avail_in = left > UINT_MAX ? UINT_MAX : (uInt)left;
				z.next_in = (Bytef*)in;
				in += z.avail_in;
				left -= z.avail_in;
			}
			z.next_out = block;
			z.avail_out = (uInt)sizeof(block);
			rc = inflate(&z, Z_NO_FLUSH);
			produced = sizeof(block) - z.avail_out;
			if (produced > m->size - total)
			{
				rc = Z_DATA_ERROR;
				break;
			}
			if (produced)
			{
				s = fg_buffer_append(csv, block, produced, e);
				if (s != FG_OK) break;
				total += produced;
			}
		} while (rc == Z_OK);
		if (s == FG_OK && (rc != Z_STREAM_END || left || z.avail_in))
			s = rc == Z_MEM_ERROR ? fg_fail(e, FG_NOMEM, "Out of memory decompressing Binance ZIP")
			                      : fg_fail(e, FG_PARSE, "Corrupt Binance ZIP data, size or CRC");
		inflateEnd(&z);
	}
	if (s == FG_OK && (total != m->size || crc32_z(0, (const Bytef*)csv->data, csv->len) != m->crc))
		s = fg_fail(e, FG_PARSE, "Corrupt Binance ZIP data, size or CRC");
	return s;
}

fg_status fg_binance_download(fg_client* client, const fg_binance_file* f, const fg_binance_limits* limits,
                              fg_buffer* csv, fg_error* e)
{
	fg_binance_names names;
	fg_response zip = {0}, checksum = {0};
	fg_buffer result = {0};
	zip_member member;
	fg_status s;
	if (!client || !csv || (csv->data ? csv->capacity <= csv->len : csv->len || csv->capacity))
		return fg_fail(e, FG_INVALID, "Invalid Binance client or output buffer");
	s = fg_binance_build_names(f, &names, e);
	if (s != FG_OK) return s;
	s = get_archive(client, names.zip_url, &zip, e);
	if (s != FG_OK) goto done;
	if (zip.body.len > archive_limit(limits))
	{
		s = fg_fail(e, FG_LIMIT, "Binance compressed archive exceeds limit");
		goto done;
	}
	s = get_archive(client, names.checksum_url, &checksum, e);
	if (s == FG_NOT_FOUND)
	{
		s = fg_fail(e, FG_CHECKSUM, "Binance checksum sidecar is missing");
		if (e) e->http_status = checksum.status;
	}
	if (s != FG_OK) goto done;
	if (checksum.body.len > 4096)
	{
		s = fg_fail(e, FG_LIMIT, "Binance checksum exceeds limit");
		goto done;
	}
	s = verify_digest(fg_s_view(&zip.body), fg_s_view(&checksum.body), names.zip_name, e);
	if (s != FG_OK) goto done;
	if (!zip_envelope(fg_s_view(&zip.body), names.csv_name, &member))
	{
		s = fg_fail(e, FG_PARSE, "Incomplete or unsupported Binance ZIP envelope");
		goto done;
	}
	s = zip_extract(fg_s_view(&zip.body), &member, csv_limit(limits), &result, e);
	if (s == FG_OK)
	{
		fg_buffer_free(csv);
		*csv = result;
		result = (fg_buffer){0};
	}
done:
	fg_response_free(&zip);
	fg_response_free(&checksum);
	fg_buffer_free(&result);
	return s;
}

typedef struct binance_csv
{
	const fg_binance_file* file;
	binance_period period;
	fg_binance_callback callback;
	void* user;
	size_t rows, limit;
} binance_csv;

static fg_status number(fg_str text, int integer, uint64_t* out, fg_error* e)
{
	size_t i;
	fg_json* v = NULL;
	fg_status s;
	if (!text.len || text.data[0] == '-' || text.len > 256)
		return fg_fail(e, text.len > 256 ? FG_LIMIT : FG_PARSE, "Invalid Binance numeric field");
	if (integer)
		for (i = 0; i < text.len; ++i)
			if (text.data[i] < '0' || text.data[i] > '9')
				return fg_fail(e, FG_PARSE, "Binance integer must contain decimal digits only");
	s = fg_json_new_number(text, &v, e);
	if (s == FG_OK && integer) s = fg_json_u64(v, out, e);
	fg_json_free(v);
	if (s != FG_OK && s != FG_LIMIT && s != FG_NOMEM) return fg_fail(e, FG_PARSE, "Invalid Binance numeric field");
	return s;
}

static fg_status timestamp(fg_str text, const binance_period* p, int64_t* out, fg_error* e)
{
	uint64_t value, factor = p->microseconds ? 1 : 1000;
	fg_status s = number(text, 1, &value, e);
	if (s != FG_OK) return s;
	if (value > (uint64_t)INT64_MAX / factor)
		return fg_fail(e, FG_LIMIT, "Binance timestamp exceeds int64 microseconds");
	*out = (int64_t)(value * factor);
	return FG_OK;
}

static fg_status parse_boolean(fg_str text, int* out, fg_error* e)
{
	if (fg_s_iequal(text, FG_STR("true"))) *out = 1;
	else if (fg_s_iequal(text, FG_STR("false"))) *out = 0;
	else return fg_fail(e, FG_PARSE, "Invalid Binance boolean");
	return FG_OK;
}

static int column(fg_str s, const char* a, const char* b, const char* c)
{
	return fg_s_equal(s, a) || (b && fg_s_equal(s, b)) || (c && fg_s_equal(s, c));
}

static int is_header(const fg_binance_file* file, const fg_str* f, size_t n)
{
	int cm = file->market == FG_BINANCE_CM;
	if (file->kind == FG_BINANCE_TRADES)
	{
		return column(f[0], "id", "trade_id", NULL) && fg_s_equal(f[1], "price") && fg_s_equal(f[2], "qty") &&
		       column(f[3], cm ? "base_qty" : "quote_qty", cm ? "baseQty" : "quoteQty", NULL) &&
		       fg_s_equal(f[4], "time") && column(f[5], "is_buyer_maker", "isBuyerMaker", NULL) &&
		       (n == 6 || column(f[6], "is_best_match", "isBestMatch", NULL));
	}
	/* Binance's published CM klines label the base-asset columns quote_volume
	   and taker_buy_quote_volume, exactly as UM does; the values stay base. */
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

static fg_status csv_row(void* user, const fg_str* f, size_t n, size_t row, fg_error* e)
{
	binance_csv* c = (binance_csv*)user;
	fg_binance_record r = {0};
	fg_status s;
	size_t i;
	int64_t time;
	size_t expected = c->file->kind == FG_BINANCE_KLINES ? 12u : c->file->market == FG_BINANCE_SPOT ? 7u : 6u;
	if (n != expected) return fg_fail(e, FG_PARSE, "Unexpected Binance CSV column count");
	if (row == 0 && is_header(c->file, f, n)) return FG_OK;
	if (c->rows >= c->limit) return fg_fail(e, FG_LIMIT, "Binance CSV row limit exceeded");
	r.kind = c->file->kind;
	r.fields = f;
	r.field_count = n;
	r.row_index = c->rows;
	if (r.kind == FG_BINANCE_KLINES)
	{
		fg_binance_kline* k = &r.value.kline;
		s = timestamp(f[0], &c->period, &k->open_time_us, e);
		if (s != FG_OK) return s;
		s = timestamp(f[6], &c->period, &k->close_time_us, e);
		if (s != FG_OK) return s;
		s = number(f[8], 1, &k->trade_count, e);
		if (s != FG_OK) return s;
		for (i = 1; i < 12; ++i)
			if (i != 6 && i != 8)
			{
				s = number(f[i], 0, NULL, e);
				if (s != FG_OK) return s;
			}
		if (k->close_time_us < k->open_time_us) return fg_fail(e, FG_PARSE, "Binance kline closes before it opens");
		k->open = f[1];
		k->high = f[2];
		k->low = f[3];
		k->close = f[4];
		k->volume = f[5];
		k->asset_volume = f[7];
		k->taker_buy_volume = f[9];
		k->taker_buy_asset_volume = f[10];
		k->ignore = f[11];
		time = k->open_time_us;
	}
	else
	{
		fg_binance_trade* t = &r.value.trade;
		s = number(f[0], 1, &t->id, e);
		if (s != FG_OK) return s;
		for (i = 1; i <= 3; ++i)
		{
			s = number(f[i], 0, NULL, e);
			if (s != FG_OK) return s;
		}
		s = timestamp(f[4], &c->period, &t->time_us, e);
		if (s != FG_OK) return s;
		s = parse_boolean(f[5], &t->buyer_maker, e);
		if (s != FG_OK) return s;
		if (n == 7)
		{
			s = parse_boolean(f[6], &t->best_match, e);
			if (s != FG_OK) return s;
			t->has_best_match = 1;
		}
		t->price = f[1];
		t->quantity = f[2];
		t->asset_quantity = f[3];
		time = t->time_us;
	}
	if (time < c->period.begin_us || time >= c->period.end_us)
		return fg_fail(e, FG_PARSE, "Binance timestamp is outside its archive period");
	++c->rows;
	return c->callback(c->user, c->file, &r, e);
}

fg_status fg_binance_parse_csv(const fg_binance_file* f, fg_str csv, const fg_binance_limits* limits,
                               fg_binance_callback cb, void* user, fg_error* e)
{
	binance_csv c = {0};
	fg_status s;
	if (!f || !cb || (!csv.data && csv.len) || (f->kind != FG_BINANCE_KLINES && f->kind != FG_BINANCE_TRADES))
		return fg_fail(e, FG_INVALID, "Typed Binance records require klines or trades");
	s = period_info(f, &c.period, e);
	if (s != FG_OK) return s;
	if (csv.len > csv_limit(limits)) return fg_fail(e, FG_LIMIT, "Binance CSV exceeds byte limit");
	c.file = f;
	c.callback = cb;
	c.user = user;
	c.limit = row_limit(limits);
	s = fg_csv_parse(csv, csv_row, &c, e);
	if (s == FG_OK && !c.rows) return fg_fail(e, FG_PARSE, "Binance CSV contains no data rows");
	return s;
}

fg_status fg_binance_fetch(fg_client* client, const fg_binance_file* f, const fg_binance_limits* limits,
                           fg_binance_callback cb, void* user, fg_error* e)
{
	fg_buffer csv = {0};
	fg_status s;
	if (!f || !cb || (f->kind != FG_BINANCE_KLINES && f->kind != FG_BINANCE_TRADES))
		return fg_fail(e, FG_INVALID, "Typed Binance records require klines or trades");
	s = fg_binance_download(client, f, limits, &csv, e);
	if (s == FG_OK) s = fg_binance_parse_csv(f, fg_s_view(&csv), limits, cb, user, e);
	fg_buffer_free(&csv);
	return s;
}

fg_status fg_binance_fetch_window(fg_client* client, const fg_binance_window* w, const fg_binance_limits* limits,
                                  fg_binance_callback cb, void* user, fg_error* e)
{
	fg_binance_file f;
	binance_period p = {0};
	int64_t start, end, day;
	size_t count = 0, i;
	char date[21];
	fg_status s;
	if (!client || !w || !cb || (w->kind != FG_BINANCE_KLINES && w->kind != FG_BINANCE_TRADES) ||
	    fg_s_date(w->start_date, &start, NULL) != FG_OK || fg_s_date(w->end_date, &end, NULL) != FG_OK || start < 0 ||
	    end < start)
		return fg_fail(e, FG_INVALID, "Binance requires an explicit ordered date window");
	f = (fg_binance_file){w->market, w->kind, w->period, w->symbol, w->interval, {0}};
	day = start;
	do
	{
		s = fg_s_format_time(day, date, 1, e);
		if (s != FG_OK) return s;
		f.date = (fg_str){date, w->period == FG_BINANCE_MONTHLY ? 7u : 10u};
		s = period_info(&f, &p, e);
		if (s != FG_OK) return s;
		if (++count > file_limit(limits)) return fg_fail(e, FG_LIMIT, "Binance window exceeds archive limit");
		day = p.end_us / INT64_C(1000000);
	} while (day <= end);
	day = start;
	for (i = 0; i < count; ++i)
	{
		s = fg_s_format_time(day, date, 1, e);
		if (s != FG_OK) return s;
		f.date = (fg_str){date, w->period == FG_BINANCE_MONTHLY ? 7u : 10u};
		s = period_info(&f, &p, e);
		if (s != FG_OK) return s;
		s = fg_binance_fetch(client, &f, limits, cb, user, e);
		if (s != FG_OK) return s;
		day = p.end_us / INT64_C(1000000);
	}
	return FG_OK;
}
