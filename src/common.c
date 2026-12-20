/* common.c - the shared helpers common.h declares. */

#include "common.h"

#include "libdesktop/sys/console.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/number.h"

#include <inttypes.h>
#include <stdio.h>

double pa_rng_normal(pa_rng* r)
{
	if (r->has_spare)
	{
		r->has_spare = false;
		return r->spare;
	}

	double u = 0.0;
	double v = 0.0;
	double s = 0.0;
	do
	{
		u = pa_rng_range(r, -1.0, 1.0);
		v = pa_rng_range(r, -1.0, 1.0);
		s = u * u + v * v;
	} while (s >= 1.0 || s == 0.0);

	const double f = sqrt(-2.0 * log(s) / s);
	r->spare = v * f;
	r->has_spare = true;
	return u * f;
}

void pa_hex64(uint64_t v, char out[17])
{
	for (int i = 0; i < 16; i += 1)
	{
		out[15 - i] = "0123456789abcdef"[(v >> (i * 4)) & 0xf];
	}
	out[16] = '\0';
}

static bool pa_space(uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

dd_string pa_trim(dd_string text)
{
	size_t a = 0;
	size_t b = text.len;
	while (a < b && pa_space(text.p[a]))
	{
		a += 1;
	}
	while (b > a && pa_space(text.p[b - 1]))
	{
		b -= 1;
	}
	return dd_string_make(text.p != NULL ? text.p + a : NULL, b - a);
}

bool pa_eq(dd_string a, const char* b)
{
	return dd_string_eq(a, dd_string_cstr(b));
}

bool pa_split_cells(dd_string text, char sep, dd_string* cells, size_t max, size_t* count)
{
	size_t n = 0;
	size_t start = 0;
	for (size_t i = 0; i <= text.len; i += 1)
	{
		if (i == text.len || text.p[i] == (uint8_t)sep)
		{
			if (n == max)
			{
				return false;
			}
			cells[n] = pa_trim(dd_string_make(text.p != NULL ? text.p + start : NULL, i - start));
			n += 1;
			start = i + 1;
		}
	}
	*count = n;
	return true;
}

bool pa_starts(dd_string text, const char* prefix)
{
	const size_t n = strlen(prefix);
	return text.len >= n && (n == 0 || memcmp(text.p, prefix, n) == 0);
}

static bool pa_digit(char c)
{
	return c >= '0' && c <= '9';
}

static char pa_lower(char c)
{
	return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

static bool pa_word_at(const char* p, const char* end, const char* word)
{
	const size_t n = strlen(word);
	if ((size_t)(end - p) < n)
	{
		return false;
	}
	for (size_t i = 0; i < n; i += 1)
	{
		if (pa_lower(p[i]) != word[i])
		{
			return false;
		}
	}
	return true;
}

/* The extent of a strtod number at p, without white space: its end, or p when there is none. */
static const char* pa_number_end(const char* p, const char* end)
{
	const char* q = p;
	if (q < end && (*q == '+' || *q == '-'))
	{
		q += 1;
	}
	if (pa_word_at(q, end, "infinity"))
	{
		return q + 8;
	}
	if (pa_word_at(q, end, "inf"))
	{
		return q + 3;
	}
	if (pa_word_at(q, end, "nan"))
	{
		return q + 3;
	}
	size_t digits = 0;
	while (q < end && pa_digit(*q))
	{
		q += 1;
		digits += 1;
	}
	if (q < end && *q == '.')
	{
		q += 1;
		while (q < end && pa_digit(*q))
		{
			q += 1;
			digits += 1;
		}
	}
	if (digits == 0)
	{
		return p;
	}
	if (q < end && (*q == 'e' || *q == 'E'))
	{
		const char* e = q + 1;
		if (e < end && (*e == '+' || *e == '-'))
		{
			e += 1;
		}
		if (e < end && pa_digit(*e))
		{
			while (e < end && pa_digit(*e))
			{
				e += 1;
			}
			q = e;
		}
	}
	return q;
}

/* The double of a token pa_number_end measured. */
static double pa_number_value(const char* p, const char* end)
{
	bool negative = false;
	const char* q = p;
	if (*q == '+' || *q == '-')
	{
		negative = *q == '-';
		q += 1;
	}
	double v = 0.0;
	if (txt_number_parse_double(dd_string_make((const uint8_t*)q, (size_t)(end - q)), &v))
	{
		return negative ? -v : v;
	}
	/* from_chars refuses what overflows or underflows; strtod gives an infinity or zero. Tell them apart by the
	   exponent's sign. */
	bool small = false;
	for (const char* e = q; e < end; e += 1)
	{
		if (*e == 'e' || *e == 'E')
		{
			small = e + 1 < end && e[1] == '-';
		}
	}
	v = small ? 0.0 : (double)INFINITY;
	return negative ? -v : v;
}

double pa_scan_real(const char* p, const char* end, const char** next)
{
	const char* q = p;
	while (q < end && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n' || *q == '\v' || *q == '\f'))
	{
		q += 1;
	}
	const char* e = pa_number_end(q, end);
	if (e == q)
	{
		*next = p;
		return 0.0;
	}
	*next = e;
	return pa_number_value(q, e);
}

bool pa_parse_real(dd_string text, double* out)
{
	const dd_string t = pa_trim(text);
	if (t.len == 0)
	{
		return false;
	}
	const char* p = (const char*)t.p;
	const char* end = p + t.len;
	const char* e = pa_number_end(p, end);
	if (e == p || e != end)
	{
		return false;
	}
	*out = pa_number_value(p, e);
	return true;
}

bool pa_parse_i64(dd_string text, int64_t* out)
{
	size_t i = 0;
	bool negative = false;
	if (i < text.len && text.p[i] == '-')
	{
		negative = true;
		i += 1;
	}
	if (i == text.len)
	{
		return false;
	}
	uint64_t v = 0;
	const uint64_t limit = negative ? (uint64_t)INT64_MAX + 1 : (uint64_t)INT64_MAX;
	for (; i < text.len; i += 1)
	{
		const uint8_t c = text.p[i];
		if (c < '0' || c > '9')
		{
			return false;
		}
		const uint64_t d = (uint64_t)(c - '0');
		if (v > (limit - d) / 10)
		{
			return false;
		}
		v = v * 10 + d;
	}
	if (negative)
	{
		*out = v == (uint64_t)INT64_MAX + 1 ? INT64_MIN : -(int64_t)v;
	}
	else
	{
		*out = (int64_t)v;
	}
	return true;
}

int64_t pa_parse_duration_ms(dd_string text)
{
	const dd_string t = pa_trim(text);
	if (t.len == 0)
	{
		return 0;
	}
	size_t digits = 0;
	while (digits < t.len && t.p[digits] >= '0' && t.p[digits] <= '9')
	{
		digits += 1;
	}
	if (digits == 0)
	{
		return 0;
	}
	int64_t value = 0;
	if (!pa_parse_i64(dd_string_make(t.p, digits), &value))
	{
		return 0;
	}
	const dd_string unit = dd_string_make(t.p + digits, t.len - digits);
	int64_t scale = 0;
	if (unit.len == 0 || pa_eq(unit, "ms"))
	{
		scale = 1;
	}
	else if (pa_eq(unit, "s"))
	{
		scale = 1000;
	}
	else if (pa_eq(unit, "m"))
	{
		scale = 60 * 1000;
	}
	else if (pa_eq(unit, "h"))
	{
		scale = 60 * 60 * 1000;
	}
	else if (pa_eq(unit, "d"))
	{
		scale = 24 * 60 * 60 * 1000;
	}

	/* Too large is invalid, never wrapped: 106751991167d once became one bar in 1970. */
	if (scale == 0 || value > INT64_MAX / scale)
	{
		return 0;
	}
	return value * scale;
}

int64_t pa_days_from_civil(int64_t y, int32_t m, int32_t d)
{
	y -= m <= 2 ? 1 : 0;
	const int64_t era = (y >= 0 ? y : y - 399) / 400;
	const int64_t yoe = y - era * 400;
	const int64_t mp = m > 2 ? m - 3 : m + 9;
	const int64_t doy = (153 * mp + 2) / 5 + d - 1;
	const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + doe - 719468;
}

void pa_civil_from_days(int64_t days, int64_t* y, int32_t* m, int32_t* d)
{
	const int64_t z = days + 719468;
	const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
	const int64_t doe = z - era * 146097;
	const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	const int64_t mp = (5 * doy + 2) / 153;
	*d = (int32_t)(doy - (153 * mp + 2) / 5 + 1);
	*m = (int32_t)(mp < 10 ? mp + 3 : mp - 9);
	*y = yoe + era * 400 + (*m <= 2 ? 1 : 0);
}

void pa_format_time_ms(int64_t ms, char out[PA_TIME_TEXT])
{
	const int64_t seconds = ms / 1000;
	if (seconds < 0)
	{
		snprintf(out, PA_TIME_TEXT, "?");
		return;
	}
	int64_t y = 0;
	int32_t m = 0;
	int32_t d = 0;
	pa_civil_from_days(seconds / 86400, &y, &m, &d);
	const int64_t rest = seconds % 86400;
	snprintf(out, PA_TIME_TEXT, "%04" PRId64 "-%02" PRId32 "-%02" PRId32 " %02" PRId64 ":%02" PRId64 ":%02" PRId64, y,
	         m, d, rest / 3600, rest / 60 % 60, rest % 60);
}

int64_t pa_now_ms(void)
{
	/* sys's instants are FILETIME intervals: 100 ns since 1601. */
	return (sys_utc_now() - INT64_C(116444736000000000)) / 10000;
}

bool pa_reserve(const dd_allocator* alloc, void** p, size_t* cap, size_t need, size_t size)
{
	if (need <= *cap)
	{
		return true;
	}
	size_t next = *cap != 0 ? *cap : 16;
	while (next < need)
	{
		if (next > SIZE_MAX / 2)
		{
			return false;
		}
		next *= 2;
	}
	size_t bytes = 0;
	if (!dd_mul_size(next, size, &bytes))
	{
		return false;
	}
	void* grown = dd_alloc(alloc, bytes);
	if (grown == NULL)
	{
		return false;
	}
	if (*p != NULL)
	{
		memcpy(grown, *p, *cap * size);
		dd_free(alloc, *p, *cap * size);
	}
	*p = grown;
	*cap = next;
	return true;
}

/* ---- Text -------------------------------------------------------------------------------------------------------- */

void pa_text_init(pa_text* t, const dd_allocator* alloc)
{
	t->p = NULL;
	t->len = 0;
	t->cap = 0;
	t->alloc = alloc;
	t->failed = false;
}

void pa_text_free(pa_text* t)
{
	if (t->p != NULL)
	{
		dd_free(t->alloc, t->p, t->cap);
	}
	pa_text_init(t, t->alloc);
}

void pa_text_clear(pa_text* t)
{
	t->len = 0;
	if (t->p != NULL)
	{
		t->p[0] = '\0';
	}
}

void pa_text_put(pa_text* t, dd_string s)
{
	if (t->failed || s.len == 0)
	{
		return;
	}
	void* p = t->p;
	if (!pa_reserve(t->alloc, &p, &t->cap, t->len + s.len + 1, 1))
	{
		t->failed = true;
		return;
	}
	t->p = (char*)p;
	memcpy(t->p + t->len, s.p, s.len);
	t->len += s.len;
	t->p[t->len] = '\0';
}

void pa_text_cstr(pa_text* t, const char* s)
{
	pa_text_put(t, dd_string_cstr(s));
}

void pa_text_char(pa_text* t, char c)
{
	pa_text_put(t, dd_string_make((const uint8_t*)&c, 1));
}

void pa_text_i64(pa_text* t, int64_t v)
{
	char buf[32];
	snprintf(buf, sizeof buf, "%" PRId64, v);
	pa_text_cstr(t, buf);
}

void pa_text_u64(pa_text* t, uint64_t v)
{
	char buf[32];
	snprintf(buf, sizeof buf, "%" PRIu64, v);
	pa_text_cstr(t, buf);
}

void pa_text_g(pa_text* t, double v)
{
	char buf[64];
	snprintf(buf, sizeof buf, "%g", v);
	pa_text_cstr(t, buf);
}

void pa_text_g10(pa_text* t, double v)
{
	char buf[64];
	snprintf(buf, sizeof buf, "%.10g", v);
	pa_text_cstr(t, buf);
}

void pa_text_fixed(pa_text* t, double v, int precision)
{
	char buf[400];
	snprintf(buf, sizeof buf, "%.*f", precision, v);
	pa_text_cstr(t, buf);
}

void pa_text_json(pa_text* t, dd_string s)
{
	pa_text_char(t, '"');
	for (size_t i = 0; i < s.len; i += 1)
	{
		const uint8_t c = s.p[i];
		if (c == '"' || c == '\\')
		{
			pa_text_char(t, '\\');
			pa_text_char(t, (char)c);
		}
		else if (c == '\n')
		{
			pa_text_cstr(t, "\\n");
		}
		else if (c == '\r')
		{
			pa_text_cstr(t, "\\r");
		}
		else if (c == '\t')
		{
			pa_text_cstr(t, "\\t");
		}
		else if (c < 0x20)
		{
			char buf[8];
			snprintf(buf, sizeof buf, "\\u%04x", (uint32_t)c);
			pa_text_cstr(t, buf);
		}
		else
		{
			pa_text_char(t, (char)c);
		}
	}
	pa_text_char(t, '"');
}

dd_string pa_text_string(const pa_text* t)
{
	return dd_string_make((const uint8_t*)t->p, t->len);
}

const char* pa_text_c(const pa_text* t)
{
	return t->p != NULL ? t->p : "";
}

/* ---- Files ------------------------------------------------------------------------------------------------------- */

dd_status pa_fail(dd_error* err, dd_status status, const char* text)
{
	return dd_fail(err, status, dd_string_cstr(text));
}

static sys_file pa_lines_file(const pa_lines* r)
{
	sys_file f = {r->file};
	return f;
}

dd_status pa_lines_open(pa_lines* r, const char* path, const dd_allocator* alloc, dd_error* err)
{
	memset(r, 0, sizeof *r);
	r->alloc = alloc;
	const sys_open_mode mode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_READ, 0, true};
	sys_file f = {0};
	const dd_status st = sys_file_open(dd_string_cstr(path), mode, &f, err);
	if (st != DD_OK)
	{
		return st;
	}
	r->file = f.native;
	r->open = true;
	return DD_OK;
}

dd_status pa_lines_next(pa_lines* r, char** line, size_t* len, bool* got, dd_error* err)
{
	*got = false;
	if (!r->open)
	{
		return DD_OK;
	}
	for (;;)
	{
		for (size_t i = r->pos; i < r->len; i += 1)
		{
			if (r->buf[i] == '\n')
			{
				r->buf[i] = '\0';
				*line = (char*)r->buf + r->pos;
				*len = i - r->pos;
				r->pos = i + 1;
				*got = true;
				return DD_OK;
			}
		}
		if (r->eof)
		{
			if (r->pos < r->len)
			{
				r->buf[r->len] = '\0';
				*line = (char*)r->buf + r->pos;
				*len = r->len - r->pos;
				r->pos = r->len;
				*got = true;
			}
			return DD_OK;
		}
		/* Move the partial line to the front, and read more after it. */
		const size_t keep = r->len - r->pos;
		if (keep != 0 && r->pos != 0)
		{
			memmove(r->buf, r->buf + r->pos, keep);
		}
		r->len = keep;
		r->pos = 0;
		void* p = r->buf;
		if (!pa_reserve(r->alloc, &p, &r->cap, r->len + 65536 + 1, 1))
		{
			return pa_fail(err, DD_NO_MEMORY, "out of memory reading a line");
		}
		r->buf = (uint8_t*)p;
		const size_t room = r->cap - r->len - 1;
		size_t done = 0;
		const sys_file f = pa_lines_file(r);
		const dd_status st = sys_file_read_at(&f, r->offset, dd_slice_u8_make(r->buf + r->len, room), &done, err);
		if (st != DD_OK)
		{
			return st;
		}
		r->offset += done;
		r->len += done;
		if (done == 0)
		{
			r->eof = true;
		}
	}
}

void pa_lines_close(pa_lines* r)
{
	if (r->open)
	{
		sys_file f = pa_lines_file(r);
		sys_file_close(&f);
	}
	if (r->buf != NULL)
	{
		dd_free(r->alloc, r->buf, r->cap);
	}
	const dd_allocator* alloc = r->alloc;
	memset(r, 0, sizeof *r);
	r->alloc = alloc;
}

dd_status pa_write_file(const char* path, dd_view_u8 bytes, dd_error* err)
{
	const sys_open_mode mode = {SYS_ACCESS_WRITE, SYS_CREATE_ALWAYS, 0, 0, true};
	sys_file f = {0};
	dd_status st = sys_file_open(dd_string_cstr(path), mode, &f, err);
	if (st != DD_OK)
	{
		return st;
	}
	size_t done = 0;
	st = bytes.len != 0 ? sys_file_write_at(&f, 0, bytes, &done, err) : DD_OK;
	if (st == DD_OK && done != bytes.len)
	{
		st = pa_fail(err, DD_IO, "short write");
	}
	if (st == DD_OK)
	{
		st = sys_file_flush(&f, err);
	}
	sys_file_close(&f);
	return st;
}

dd_status pa_append_file(const char* path, dd_view_u8 bytes, dd_error* err)
{
	const sys_open_mode mode = {SYS_ACCESS_WRITE, SYS_OPEN_OR_CREATE, SYS_SHARE_READ, 0, false};
	sys_file f = {0};
	dd_status st = sys_file_open(dd_string_cstr(path), mode, &f, err);
	if (st != DD_OK)
	{
		return st;
	}
	uint64_t end = 0;
	st = sys_file_size(&f, &end, err);
	size_t done = 0;
	if (st == DD_OK && bytes.len != 0)
	{
		st = sys_file_write_at(&f, end, bytes, &done, err);
		if (st == DD_OK && done != bytes.len)
		{
			st = pa_fail(err, DD_IO, "short write");
		}
	}
	sys_file_close(&f);
	return st;
}

dd_status pa_read_file(const char* path, const dd_allocator* alloc, uint8_t** out, size_t* size, dd_error* err)
{
	*out = NULL;
	*size = 0;
	/* Shared with every other open, so a replacement of the file is not refused while it is read. */
	const sys_open_mode mode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, true};
	sys_file f = {0};
	dd_status st = sys_file_open(dd_string_cstr(path), mode, &f, err);
	if (st != DD_OK)
	{
		return st;
	}
	uint64_t bytes = 0;
	st = sys_file_size(&f, &bytes, err);
	if (st == DD_OK && bytes >= SIZE_MAX)
	{
		st = pa_fail(err, DD_TOO_LARGE, "file is too large to read");
	}
	uint8_t* p = NULL;
	if (st == DD_OK)
	{
		p = (uint8_t*)dd_alloc(alloc, (size_t)bytes + 1);
		if (p == NULL)
		{
			st = pa_fail(err, DD_NO_MEMORY, "out of memory reading a file");
		}
	}
	size_t total = 0;
	while (st == DD_OK && total < (size_t)bytes)
	{
		size_t done = 0;
		st = sys_file_read_at(&f, total, dd_slice_u8_make(p + total, (size_t)bytes - total), &done, err);
		if (st == DD_OK && done == 0)
		{
			break;
		}
		total += done;
	}
	sys_file_close(&f);
	if (st != DD_OK)
	{
		if (p != NULL)
		{
			dd_free(alloc, p, (size_t)bytes + 1);
		}
		return st;
	}
	/* A file that shrank as it was read keeps its first size's allocation; the caller frees *size + 1. */
	if (total != (size_t)bytes)
	{
		dd_free(alloc, p, (size_t)bytes + 1);
		return pa_fail(err, DD_CHANGED, "file changed while it was read");
	}
	p[total] = 0;
	*out = p;
	*size = total;
	return DD_OK;
}

bool pa_path_exists(const char* path)
{
	sys_file_info info;
	dd_error e;
	return sys_path_info(dd_string_cstr(path), &info, &e) == DD_OK;
}

bool pa_is_directory(const char* path)
{
	sys_file_info info;
	dd_error e;
	return sys_path_info(dd_string_cstr(path), &info, &e) == DD_OK && info.kind == SYS_KIND_DIRECTORY;
}

dd_status pa_create_directories(const char* path, dd_error* err)
{
	const size_t n = strlen(path);
	if (n == 0 || n >= PA_PATH)
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "invalid directory path");
	}
	char part[PA_PATH];
	memcpy(part, path, n + 1);
	for (size_t i = 1; i <= n; i += 1)
	{
		if (i == n || part[i] == '/' || part[i] == '\\')
		{
			const char saved = part[i];
			part[i] = '\0';
			/* "C:" and a bare root are never created. */
			const bool drive = i == 2 && part[1] == ':';
			if (!drive && !pa_is_directory(part))
			{
				const dd_status st = sys_dir_create(dd_string_cstr(part), err);
				if (st != DD_OK && !(st == DD_EXISTS && pa_is_directory(part)))
				{
					return st;
				}
			}
			part[i] = saved;
		}
	}
	return DD_OK;
}

bool pa_join(char out[PA_PATH], const char* a, const char* b)
{
	const size_t na = strlen(a);
	const bool sep = na != 0 && a[na - 1] != '/' && a[na - 1] != '\\';
	const int n = snprintf(out, PA_PATH, "%s%s%s", a, sep ? "/" : "", b);
	if (n < 0 || n >= PA_PATH)
	{
		out[0] = '\0';
		return false;
	}
	return true;
}

bool pa_copy(char* out, size_t size, dd_string s)
{
	if (s.len >= size)
	{
		out[0] = '\0';
		return false;
	}
	if (s.len != 0)
	{
		memcpy(out, s.p, s.len);
	}
	out[s.len] = '\0';
	return true;
}

/* ---- The console ------------------------------------------------------------------------------------------------- */

void pa_out_str(dd_string s)
{
	dd_error e;
	sys_console_write_text(SYS_STREAM_OUT, s, &e);
}

void pa_out(const char* s)
{
	pa_out_str(dd_string_cstr(s));
}

void pa_err_str(dd_string s)
{
	dd_error e;
	sys_console_write_text(SYS_STREAM_ERR, s, &e);
}

void pa_err(const char* s)
{
	pa_err_str(dd_string_cstr(s));
}

/* ---- Names ------------------------------------------------------------------------------------------------------- */

void pa_names_init(pa_names* n, const dd_allocator* alloc)
{
	memset(n, 0, sizeof *n);
	pa_text_init(&n->text, alloc);
}

void pa_names_free(pa_names* n)
{
	if (n->offsets != NULL)
	{
		dd_free(n->text.alloc, n->offsets, n->cap * sizeof(size_t));
	}
	const dd_allocator* alloc = n->text.alloc;
	pa_text_free(&n->text);
	pa_names_init(n, alloc);
}

void pa_names_add(pa_names* n, dd_string name)
{
	void* p = n->offsets;
	if (!pa_reserve(n->text.alloc, &p, &n->cap, n->count + 1, sizeof(size_t)))
	{
		n->failed = true;
		return;
	}
	n->offsets = (size_t*)p;
	const size_t at = n->text.len;
	pa_text_put(&n->text, name);
	pa_text_char(&n->text, '\0');
	if (n->text.failed)
	{
		n->failed = true;
		return;
	}
	n->offsets[n->count] = at;
	n->count += 1;
}

const char* pa_names_at(const pa_names* n, size_t i)
{
	return n->text.p + n->offsets[i];
}

void pa_names_sort(pa_names* n)
{
	/* Insertion sort: the lists are short, and it is stable. */
	for (size_t i = 1; i < n->count; i += 1)
	{
		const size_t key = n->offsets[i];
		size_t j = i;
		while (j > 0 && strcmp(n->text.p + n->offsets[j - 1], n->text.p + key) > 0)
		{
			n->offsets[j] = n->offsets[j - 1];
			j -= 1;
		}
		n->offsets[j] = key;
	}
}

void pa_list_entries(const char* folder, bool folders, pa_names* out)
{
	sys_dir_iter it;
	memset(&it, 0, sizeof it);
	dd_error e;
	if (sys_dir_open(dd_string_cstr(folder), &it, &e) != DD_OK)
	{
		return;
	}
	sys_dir_entry entries[16];
	uint8_t names[4096];
	const sys_dir_entries slots = {entries, 16};
	const dd_slice_u8 storage = {names, sizeof names};
	for (;;)
	{
		size_t count = 0;
		if (sys_dir_next(&it, slots, storage, &count, &e) != DD_OK || count == 0)
		{
			break;
		}
		for (size_t i = 0; i < count; i += 1)
		{
			const bool is_folder = entries[i].info.kind == SYS_KIND_DIRECTORY;
			if (is_folder == folders)
			{
				pa_names_add(out, entries[i].name);
			}
		}
	}
	sys_dir_close(&it);
}
