/* common.h - what every part of price-app shares: the deterministic random source, the FNV-1a fingerprint, text
 * parsing and formatting, a growable text buffer, a line reader over sys's files, and the console. */

#ifndef PA_COMMON_H
#define PA_COMMON_H

#include "dd.h"

#include <float.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* The longest path price-app builds, with its terminator. */
#define PA_PATH 1024

/* ---- The random source ---------------------------------------------------------------------------------------------
 * Deterministic by design: anything a run's result depends on is written out here. */

typedef struct pa_rng
{
	uint64_t state;
	double spare;
	bool has_spare;
} pa_rng;

static inline pa_rng pa_rng_make(uint64_t seed)
{
	pa_rng r = {seed + UINT64_C(0x9e3779b97f4a7c15), 0.0, false};
	return r;
}

static inline uint64_t pa_rng_next(pa_rng* r)
{
	r->state += UINT64_C(0x9e3779b97f4a7c15);
	uint64_t z = r->state;
	z = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
	z = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);
	return z ^ (z >> 31);
}

static inline double pa_rng_uniform(pa_rng* r)
{
	return (double)(pa_rng_next(r) >> 11) * (1.0 / 9007199254740992.0);
}

static inline double pa_rng_range(pa_rng* r, double lo, double hi)
{
	return lo + (hi - lo) * pa_rng_uniform(r);
}

double pa_rng_normal(pa_rng* r);

static inline int32_t pa_rng_index(pa_rng* r, int32_t n)
{
	return n <= 0 ? 0 : (int32_t)(pa_rng_next(r) % (uint64_t)n);
}

/* ---- Numbers ----------------------------------------------------------------------------------------------------- */

static inline double pa_clamp(double v, double lo, double hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static inline bool pa_finite(double v)
{
	return v == v && v > -1e300 && v < 1e300;
}

static inline double pa_min(double a, double b)
{
	return b < a ? b : a;
}

static inline double pa_max(double a, double b)
{
	return a < b ? b : a;
}

/* The log change from price a to price b, or 0 unless both are positive and finite. With difference unset it is
   log(b / a), the Binance profile's recorded arithmetic, wherever that ratio is a normal finite number; at the
   extremes, where the ratio overflows or underflows though both prices are valid, and always with difference set, it
   is log(b) - log(a), which stays finite. */
static inline double pa_log_change(double a, double b, bool difference)
{
	if (!(a > 0.0 && b > 0.0 && a <= DBL_MAX && b <= DBL_MAX))
	{
		return 0.0;
	}
	if (!difference)
	{
		const double ratio = b / a;
		if (ratio >= DBL_MIN && ratio <= DBL_MAX)
		{
			return log(ratio);
		}
	}
	return log(b) - log(a);
}

/* The remainder of a by m > 0, in [0, m) whatever a's sign. */
static inline int64_t pa_floor_mod(int64_t a, int64_t m)
{
	const int64_t r = a % m;
	return r < 0 ? r + m : r;
}

/* FNV-1a. Fingerprints input data in the run manifest. */
typedef struct pa_hasher
{
	uint64_t h;
} pa_hasher;

static inline pa_hasher pa_hasher_make(void)
{
	pa_hasher h = {UINT64_C(0xcbf29ce484222325)};
	return h;
}

static inline void pa_hasher_feed(pa_hasher* h, const void* data, size_t bytes)
{
	const uint8_t* p = (const uint8_t*)data;
	for (size_t i = 0; i < bytes; i += 1)
	{
		h->h ^= p[i];
		h->h *= UINT64_C(0x100000001b3);
	}
}

static inline void pa_hasher_text(pa_hasher* h, const char* s)
{
	pa_hasher_feed(h, s, strlen(s));
}

/* v as sixteen lower-case hex digits and a terminator. */
void pa_hex64(uint64_t v, char out[17]);

/* text without the spaces, tabs, carriage returns and line feeds at its ends. */
dd_string pa_trim(dd_string text);

/* Splits plain, unquoted text at sep into trimmed cells; false if max is exceeded. */
bool pa_split_cells(dd_string text, char sep, dd_string* cells, size_t max, size_t* count);

/* Whether a and the C string b are the same text. */
bool pa_eq(dd_string a, const char* b);

/* Whether text starts with the C string prefix. */
bool pa_starts(dd_string text, const char* prefix);

/* The number that is the whole of text once trimmed, as strtod reads one: "0.5x" or "0.9.9" is a typo, not 0.5 or 0.9.
   A leading '+' is allowed; infinities and NaN are read, and callers that need finite values check. */
bool pa_parse_real(dd_string text, double* out);

/* The number at the start of [p, end), after any spaces and tabs, as strtod scans one: *next is where it ends,
   or p when there is none. A number too large for a double reads as an infinity, and one too small as zero. */
double pa_scan_real(const char* p, const char* end, const char** next);

/* The decimal integer that is the whole of text, with an optional '-': from_chars' rules, so no '+', no spaces, and
   false on overflow. */
bool pa_parse_i64(dd_string text, int64_t* out);

/* "1s", "500ms", "5m", "1h", "1d" -> milliseconds; 0 when unparseable or too large. */
int64_t pa_parse_duration_ms(dd_string text);

/* "YYYY-MM-DD hh:mm:ss" for epoch milliseconds, or "?" before 1970. */
#define PA_TIME_TEXT 32
void pa_format_time_ms(int64_t ms, char out[PA_TIME_TEXT]);

/* The days since 1970-01-01 of a civil date, and back. */
int64_t pa_days_from_civil(int64_t y, int32_t m, int32_t d);
void pa_civil_from_days(int64_t days, int64_t* y, int32_t* m, int32_t* d);

/* The current UTC time in epoch milliseconds. */
int64_t pa_now_ms(void);

/* ---- Growable arrays --------------------------------------------------------------------------------------------- */

/* Makes room for need records of size bytes in *p, which holds *cap: grows by doubling, copying into a new allocation
   from alloc and freeing the old. False, leaving *p as it was, when memory is short. */
bool pa_reserve(const dd_allocator* alloc, void** p, size_t* cap, size_t need, size_t size);

/* ---- Text -------------------------------------------------------------------------------------------------------- */

/* A growable UTF-8 buffer from the allocator, always NUL-terminated. failed is set, and every later put ignored, when
   memory runs out. */
typedef struct pa_text
{
	char* p;
	size_t len;
	size_t cap;
	const dd_allocator* alloc;
	bool failed;
} pa_text;

void pa_text_init(pa_text* t, const dd_allocator* alloc);
void pa_text_free(pa_text* t);
void pa_text_clear(pa_text* t);
void pa_text_put(pa_text* t, dd_string s);
void pa_text_cstr(pa_text* t, const char* s);
void pa_text_char(pa_text* t, char c);
void pa_text_i64(pa_text* t, int64_t v);
void pa_text_u64(pa_text* t, uint64_t v);
/* "%g": six significant digits. */
void pa_text_g(pa_text* t, double v);
/* "%.10g": ten significant digits for compact text. */
void pa_text_g10(pa_text* t, double v);
/* "%.*f". */
void pa_text_fixed(pa_text* t, double v, int precision);
/* s as a JSON string, quotes included. */
void pa_text_json(pa_text* t, dd_string s);
dd_string pa_text_string(const pa_text* t);
/* The text as a C string: "" while empty. */
const char* pa_text_c(const pa_text* t);

/* ---- Files ------------------------------------------------------------------------------------------------------- */

/* A list of names, each NUL-terminated in one text buffer. */
typedef struct pa_names
{
	pa_text text;
	size_t* offsets;
	size_t count;
	size_t cap;
	bool failed;
} pa_names;

void pa_names_init(pa_names* n, const dd_allocator* alloc);
void pa_names_free(pa_names* n);
void pa_names_add(pa_names* n, dd_string name);
const char* pa_names_at(const pa_names* n, size_t i);
/* Into byte order (strcmp), keeping equal names in their order. */
void pa_names_sort(pa_names* n);

/* The names of the entries of folder, without "." and "..": folders when folders is set, files otherwise. Missing or
   unreadable folders give no names. */
void pa_list_entries(const char* folder, bool folders, pa_names* out);

/* Lines from a file as getline reads them: split at '\n' alone, a '\r' kept, a final line without its '\n' given too.
   Each line is NUL-terminated where it lies, so it can be scanned in place, until the next call. */
typedef struct pa_lines
{
	uintptr_t file; /* a sys_file's native handle */
	bool open;
	uint64_t offset;
	uint8_t* buf;
	size_t cap;
	size_t len;
	size_t pos;
	bool eof;
	const dd_allocator* alloc;
} pa_lines;

dd_status pa_lines_open(pa_lines* r, const char* path, const dd_allocator* alloc, dd_error* err);
/* *got is false at the end of the file. */
dd_status pa_lines_next(pa_lines* r, char** line, size_t* len, bool* got, dd_error* err);
void pa_lines_close(pa_lines* r);

/* Writes bytes as the whole of the file at path, creating or truncating it. */
dd_status pa_write_file(const char* path, dd_view_u8 bytes, dd_error* err);

/* Adds bytes to the end of the file at path, creating it when it is missing. */
dd_status pa_append_file(const char* path, dd_view_u8 bytes, dd_error* err);

/* The text's bytes, for the writers above. */
static inline dd_view_u8 pa_bytes(const char* p, size_t len)
{
	dd_view_u8 v = {(const uint8_t*)p, len};
	return v;
}

/* Reads the whole file at path into memory from alloc, freed with dd_free(alloc, *out, *size + 1); a NUL follows the
   bytes. */
dd_status pa_read_file(const char* path, const dd_allocator* alloc, uint8_t** out, size_t* size, dd_error* err);

bool pa_path_exists(const char* path);
bool pa_is_directory(const char* path);

/* Creates path and every folder above it that is missing. */
dd_status pa_create_directories(const char* path, dd_error* err);

/* a, "/" and b into out; false when it does not fit. */
bool pa_join(char out[PA_PATH], const char* a, const char* b);

/* s copied into out of size bytes as a C string; false, with out empty, when it does not fit. */
bool pa_copy(char* out, size_t size, dd_string s);

/* ---- The console ------------------------------------------------------------------------------------------------- */

void pa_out(const char* s);
void pa_out_str(dd_string s);
void pa_err(const char* s);
void pa_err_str(dd_string s);

/* dd_fail with a C string. */
dd_status pa_fail(dd_error* err, dd_status status, const char* text);

#endif
