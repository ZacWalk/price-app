/* bars.c - building, reading, writing and fingerprinting bar series. */

#include "bars.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"

#include <inttypes.h>
#include <stdio.h>

static const char PA_BARS_MAGIC[4] = {'S', 'P', 'Q', 'B'};
enum
{
	PA_BARS_VERSION = 1
};

/* Binance publishes at most a few days of continuous silence. A hole of this many bars or more is in the archive, not a
   quiet market, so the import refuses it rather than filling it or joining its two sides as one step. */
#define PA_MAX_FILL_BARS INT64_C(400000)

void pa_market_default(pa_market* m)
{
	memset(m, 0, sizeof *m);
	snprintf(m->source, sizeof m->source, "binance");
	snprintf(m->currency, sizeof m->currency, "unspecified");
	snprintf(m->calendar, sizeof m->calendar, "utc");
	snprintf(m->price_basis, sizeof m->price_basis, "raw");
	m->volume_available = true;
}

void pa_series_init(pa_series* s, const dd_allocator* alloc)
{
	memset(s, 0, sizeof *s);
	s->interval_ms = 1000;
	s->alloc = alloc;
	pa_market_default(&s->market);
}

void pa_series_free(pa_series* s)
{
	const dd_allocator* alloc = s->alloc;
	if (s->bars != NULL)
	{
		dd_free(alloc, s->bars, s->cap * sizeof(pa_bar));
	}
	if (s->sessions != NULL)
	{
		dd_free(alloc, s->sessions, s->sessions_cap * sizeof(int64_t));
	}
	s->bars = NULL;
	s->sessions = NULL;
	s->count = 0;
	s->cap = 0;
	s->sessions_cap = 0;
}

void pa_series_move(pa_series* to, pa_series* from)
{
	pa_series_free(to);
	*to = *from;
	from->bars = NULL;
	from->sessions = NULL;
	from->count = 0;
	from->cap = 0;
	from->sessions_cap = 0;
}

bool pa_series_push(pa_series* s, const pa_bar* b)
{
	void* p = s->bars;
	if (!pa_reserve(s->alloc, &p, &s->cap, s->count + 1, sizeof(pa_bar)))
	{
		return false;
	}
	s->bars = (pa_bar*)p;
	s->bars[s->count] = *b;
	s->count += 1;
	return true;
}

bool pa_series_push_session(pa_series* s, int64_t session)
{
	/* Sessions are pushed after their bar, so the bar count is the index. */
	void* p = s->sessions;
	if (!pa_reserve(s->alloc, &p, &s->sessions_cap, s->count, sizeof(int64_t)))
	{
		return false;
	}
	s->sessions = (int64_t*)p;
	s->sessions[s->count - 1] = session;
	return true;
}

static bool pa_valid_text(const char* text, size_t limit)
{
	const size_t n = strlen(text);
	if (n == 0 || n > limit)
	{
		return false;
	}
	for (size_t i = 0; i < n; i += 1)
	{
		const uint8_t c = (uint8_t)text[i];
		if (c < 32 || c == 127)
		{
			return false;
		}
	}
	return true;
}

static dd_status pa_row_fail(dd_error* err, const pa_series* s, size_t i, const char* message)
{
	char buf[256];
	snprintf(buf, sizeof buf, "%s %zu: %s", s->generic ? "OHLCV record" : "bar", i + 1, message);
	return pa_fail(err, DD_INVALID_ARGUMENT, buf);
}

/* What every bar holds, in either format: an increasing, non-overlapping epoch-millisecond time and finite positive
   prices with low <= open/close <= high. */
static dd_status pa_valid_bar(const pa_series* s, size_t i, dd_error* err)
{
	const pa_bar* b = &s->bars[i];
	if (b->time < 0 || b->time > INT64_MAX - s->interval_ms ||
	    (i != 0 && b->time - s->bars[i - 1].time < s->interval_ms))
	{
		return pa_row_fail(err, s, i, "timestamps must be increasing, non-overlapping epoch milliseconds");
	}
	if (!(b->low > 0.0) || !pa_finite(b->open) || !pa_finite(b->high) || !pa_finite(b->low) || !pa_finite(b->close) ||
	    b->low > pa_min(b->open, b->close) || b->high < pa_max(b->open, b->close) || b->high < b->low)
	{
		return pa_row_fail(err, s, i, "expected finite positive OHLC prices with low <= open/close <= high");
	}
	return DD_OK;
}

/* SPQB v1, Binance's bars: a symbol its header can hold, and flows that are finite and nonnegative. */
static dd_status pa_valid_v1(const pa_series* s, dd_error* err)
{
	if (s->interval_ms <= 0 || strlen(s->symbol) > 64)
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "invalid bar interval or symbol");
	}
	for (size_t i = 0; i < s->count; i += 1)
	{
		const pa_bar* b = &s->bars[i];
		const dd_status st = pa_valid_bar(s, i, err);
		if (st != DD_OK)
		{
			return st;
		}
		if (!isfinite(b->volume) || b->volume < 0.0 || !isfinite(b->quote) || b->quote < 0.0 ||
		    !isfinite(b->buy_volume) || b->buy_volume < 0.0 || b->trades < 0 || (b->filled != 0 && b->filled != 1))
		{
			return pa_row_fail(err, s, i, "expected nonnegative volumes and trades, and a filled flag of 0 or 1");
		}
	}
	return DD_OK;
}

static dd_status pa_valid_generic(const pa_series* s, dd_error* err)
{
	const pa_market* m = &s->market;
	if (s->interval_ms <= 0 || s->interval_ms > INT64_C(365) * 86400000 || !pa_valid_text(s->symbol, 64) ||
	    !pa_valid_text(m->source, 256) || !pa_valid_text(m->currency, 256) || !pa_valid_text(m->calendar, 256) ||
	    (strcmp(m->price_basis, "raw") != 0 && strcmp(m->price_basis, "adjusted") != 0))
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "invalid OHLCV interval, symbol or market metadata");
	}
	if (s->sessions == NULL || s->count > INT32_MAX)
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "OHLCV sessions must match the bar count");
	}
	const bool utc = strcmp(m->calendar, "utc") == 0;
	for (size_t i = 0; i < s->count; i += 1)
	{
		const pa_bar* b = &s->bars[i];
		const dd_status st = pa_valid_bar(s, i, err);
		if (st != DD_OK)
		{
			return st;
		}
		if (!isfinite(b->volume) || b->volume < 0.0 || (!m->volume_available && b->volume != 0.0) || b->quote != 0.0 ||
		    b->buy_volume != 0.0 || b->trades != 0 || b->filled != 0)
		{
			return pa_row_fail(err, s, i, "invalid volume or unsupported flow/filled fields");
		}
		if (s->sessions[i] < 0 || (i != 0 && s->sessions[i] < s->sessions[i - 1]) ||
		    (utc && s->sessions[i] != b->time / 86400000))
		{
			return pa_row_fail(
				err, s, i, "session identifiers must be nonnegative and nondecreasing and match the declared calendar");
		}
	}
	return DD_OK;
}

const char* pa_bar_format_name(const pa_series* s)
{
	return s->generic ? "SPQB-v2" : "SPQB-v1";
}

size_t pa_bar_index_at_time(const pa_series* s, int64_t time)
{
	size_t lo = 0;
	size_t hi = s->count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (s->bars[mid].time < time)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	return lo < s->count && s->bars[lo].time == time ? lo : s->count;
}

/* ---- Generic OHLCV CSV ------------------------------------------------------------------------------------------- */

enum
{
	PA_COL_TIME,
	PA_COL_OPEN,
	PA_COL_HIGH,
	PA_COL_LOW,
	PA_COL_CLOSE,
	PA_COL_VOLUME,
	PA_COL_SESSION,
	PA_COL_COUNT
};

static const char* const pa_ohlcv_columns[PA_COL_COUNT] = {"time", "open", "high", "low", "close", "volume", "session"};

typedef struct pa_csv_fail
{
	const char* path;
	size_t line;
	dd_error* err;
} pa_csv_fail;

static dd_status pa_ohlcv_fail(const pa_csv_fail* f, const char* message)
{
	char buf[1400];
	snprintf(buf, sizeof buf, "%s:%zu: %s", f->path, f->line, message);
	return pa_fail(f->err, DD_INVALID_ARGUMENT, buf);
}

typedef struct pa_ohlcv_state
{
	pa_lines lines;
	pa_series candidate;
} pa_ohlcv_state;

static dd_status pa_load_ohlcv_rows(pa_ohlcv_state* st, pa_series* s, pa_csv_fail* f)
{
	char* line = NULL;
	size_t len = 0;
	bool got = false;
	dd_status status = pa_lines_next(&st->lines, &line, &len, &got, f->err);
	if (status != DD_OK)
	{
		return pa_ohlcv_fail(f, "failed reading OHLCV CSV");
	}
	if (!got)
	{
		return pa_ohlcv_fail(f, "missing OHLCV header");
	}
	dd_string header = dd_string_make((const uint8_t*)line, len);
	if (pa_starts(header, "\xef\xbb\xbf"))
	{
		header = dd_string_make(header.p + 3, header.len - 3);
	}
	dd_string columns[PA_COL_COUNT + 1];
	size_t ncol = 0;
	const bool fits = pa_split_cells(pa_trim(header), ',', columns, PA_COL_COUNT + 1, &ncol);
	size_t index[PA_COL_COUNT];
	for (size_t c = 0; c < PA_COL_COUNT; c += 1)
	{
		index[c] = ncol;
	}
	for (size_t i = 0; i < ncol; i += 1)
	{
		size_t known = PA_COL_COUNT;
		for (size_t c = 0; c < PA_COL_COUNT; c += 1)
		{
			if (pa_eq(columns[i], pa_ohlcv_columns[c]))
			{
				known = c;
			}
		}
		if (known == PA_COL_COUNT || index[known] != ncol)
		{
			char buf[400];
			char name[300];
			pa_copy(name, sizeof name, columns[i].len < sizeof name ? columns[i] : dd_string_make(columns[i].p, 299));
			snprintf(buf, sizeof buf, "unknown or duplicate OHLCV column: %s", name);
			return pa_ohlcv_fail(f, buf);
		}
		index[known] = i;
	}
	if (!fits)
	{
		return pa_ohlcv_fail(f, "unknown or duplicate OHLCV column: ");
	}
	for (size_t c = PA_COL_TIME; c <= PA_COL_CLOSE; c += 1)
	{
		if (index[c] == ncol)
		{
			char buf[64];
			snprintf(buf, sizeof buf, "missing OHLCV column: %s", pa_ohlcv_columns[c]);
			return pa_ohlcv_fail(f, buf);
		}
	}
	const bool has_session = index[PA_COL_SESSION] != ncol;
	if (has_session != (strcmp(s->market.calendar, "utc") != 0))
	{
		return pa_ohlcv_fail(
			f, "--calendar utc requires no session column; a supplied calendar requires a session column");
	}

	pa_series* cand = &st->candidate;
	cand->generic = true;
	cand->interval_ms = s->interval_ms;
	memcpy(cand->symbol, s->symbol, sizeof cand->symbol);
	cand->market = s->market;
	cand->market.volume_available = index[PA_COL_VOLUME] != ncol;

	for (;;)
	{
		status = pa_lines_next(&st->lines, &line, &len, &got, f->err);
		if (status != DD_OK)
		{
			return pa_ohlcv_fail(f, "failed reading OHLCV CSV");
		}
		if (!got)
		{
			break;
		}
		f->line += 1;
		const dd_string row = dd_string_make((const uint8_t*)line, len);
		if (pa_trim(row).len == 0)
		{
			continue;
		}
		dd_string cells[PA_COL_COUNT];
		size_t ncell = 0;
		if (!pa_split_cells(row, ',', cells, PA_COL_COUNT, &ncell) || ncell != ncol)
		{
			return pa_ohlcv_fail(f, "OHLCV row width differs from the header");
		}
		pa_bar b;
		memset(&b, 0, sizeof b);
		int64_t session = 0;
		if (!pa_parse_i64(cells[index[PA_COL_TIME]], &b.time))
		{
			return pa_ohlcv_fail(f, "time must be integer epoch milliseconds");
		}
		if (has_session && !pa_parse_i64(cells[index[PA_COL_SESSION]], &session))
		{
			return pa_ohlcv_fail(f, "session must be an integer identifier");
		}
		if (!has_session)
		{
			session = b.time / 86400000;
		}
		double* values[5] = {&b.open, &b.high, &b.low, &b.close, &b.volume};
		for (size_t c = PA_COL_OPEN; c <= PA_COL_VOLUME; c += 1)
		{
			if (c == PA_COL_VOLUME && !cand->market.volume_available)
			{
				continue;
			}
			double* value = values[c - PA_COL_OPEN];
			if (!pa_parse_real(cells[index[c]], value) || !isfinite(*value))
			{
				char buf[80];
				snprintf(buf, sizeof buf, "%s must be a finite number, not a missing value", pa_ohlcv_columns[c]);
				return pa_ohlcv_fail(f, buf);
			}
		}
		if (!pa_series_push(cand, &b) || !pa_series_push_session(cand, session))
		{
			return pa_ohlcv_fail(f, "out of memory");
		}
	}
	if (cand->count == 0)
	{
		return pa_ohlcv_fail(f, "no OHLCV rows");
	}
	return pa_valid_generic(cand, f->err);
}

dd_status pa_load_ohlcv_csv(const char* path, pa_series* s, dd_error* err)
{
	pa_csv_fail f = {path, 1, err};
	pa_ohlcv_state st;
	pa_series_init(&st.candidate, s->alloc);
	if (pa_lines_open(&st.lines, path, s->alloc, err) != DD_OK)
	{
		return pa_ohlcv_fail(&f, "cannot open OHLCV CSV");
	}
	const dd_status status = pa_load_ohlcv_rows(&st, s, &f);
	pa_lines_close(&st.lines);
	if (status != DD_OK)
	{
		pa_series_free(&st.candidate);
		return status;
	}
	pa_series_move(s, &st.candidate);
	return DD_OK;
}

/* ---- The bar builder --------------------------------------------------------------------------------------------- */

void pa_builder_init(pa_builder* b, int64_t interval_ms, const dd_allocator* alloc)
{
	memset(b, 0, sizeof *b);
	b->interval_ms = interval_ms > 0 ? interval_ms : 1000;
	b->slot = -1;
	b->last_time = INT64_MIN;
	b->alloc = alloc;
}

void pa_builder_free(pa_builder* b)
{
	if (b->bars != NULL)
	{
		dd_free(b->alloc, b->bars, b->cap * sizeof(pa_bar));
	}
	b->bars = NULL;
	b->count = 0;
	b->cap = 0;
}

static void pa_builder_append(pa_builder* b, const pa_bar* bar)
{
	void* p = b->bars;
	if (!pa_reserve(b->alloc, &p, &b->cap, b->count + 1, sizeof(pa_bar)))
	{
		b->failed = true;
		return;
	}
	b->bars = (pa_bar*)p;
	b->bars[b->count] = *bar;
	b->count += 1;
}

static void pa_builder_open_bar(pa_builder* b, int64_t slot, double price)
{
	memset(&b->current, 0, sizeof b->current);
	b->current.time = slot * b->interval_ms;
	b->current.open = price;
	b->current.high = price;
	b->current.low = price;
	b->current.close = price;
	b->slot = slot;
	b->open = true;
}

static void pa_builder_close_bar(pa_builder* b)
{
	if (!b->open)
	{
		return;
	}
	pa_builder_append(b, &b->current);
	b->open = false;
}

static void pa_builder_advance(pa_builder* b, int64_t slot, double price)
{
	if (!b->open)
	{
		pa_builder_open_bar(b, slot, price);
		return;
	}
	if (slot <= b->slot)
	{
		return;
	}
	const double carry = b->current.close;
	pa_builder_close_bar(b);

	const int64_t gap = slot - b->slot - 1;
	if (gap >= PA_MAX_FILL_BARS)
	{
		/* The loader that pushed this bar refuses the file; nothing more is built from it. */
		if (b->gap_bars == 0)
		{
			b->gap_bars = gap;
			b->gap_time = (b->slot + 1) * b->interval_ms;
		}
		return;
	}
	for (int64_t i = 1; i <= gap; i += 1)
	{
		pa_bar quiet;
		memset(&quiet, 0, sizeof quiet);
		quiet.time = (b->slot + i) * b->interval_ms;
		quiet.open = carry;
		quiet.high = carry;
		quiet.low = carry;
		quiet.close = carry;
		quiet.filled = 1;
		pa_builder_append(b, &quiet);
	}
	pa_builder_open_bar(b, slot, price);
}

void pa_builder_push(pa_builder* b, int64_t time_ms, double price, double qty, double quote, bool buyer_is_maker)
{
	pa_builder_advance(b, time_ms / b->interval_ms, price);
	if (time_ms > b->last_time)
	{
		b->last_time = time_ms;
	}

	/* Trades within a file are ordered, so anything earlier than the open bar is a timestamp artifact; fold it into
	   the bar in progress. */
	pa_bar* c = &b->current;
	if (c->trades == INT32_MAX)
	{
		b->overflow = true;
		return;
	}
	if (price > c->high)
	{
		c->high = price;
	}
	if (price < c->low)
	{
		c->low = price;
	}
	c->close = price;
	c->volume += qty;
	c->quote += quote;
	if (!buyer_is_maker)
	{
		c->buy_volume += qty;
	}
	c->trades += 1;
}

bool pa_builder_push_bar(pa_builder* b, const pa_bar* source)
{
	if (source->time <= b->last_time)
	{
		return false;
	}
	b->last_time = source->time;
	pa_builder_advance(b, source->time / b->interval_ms, source->open);

	pa_bar* c = &b->current;
	if (source->trades > INT32_MAX - c->trades)
	{
		b->overflow = true;
		return true;
	}
	if (source->high > c->high)
	{
		c->high = source->high;
	}
	if (source->low < c->low)
	{
		c->low = source->low;
	}
	c->close = source->close;
	c->volume += source->volume;
	c->quote += source->quote;
	c->buy_volume += source->buy_volume;
	c->trades += source->trades;
	return true;
}

void pa_builder_finish(pa_builder* b)
{
	pa_builder_close_bar(b);
}

void pa_builder_take(pa_builder* b, pa_series* s)
{
	if (s->bars != NULL)
	{
		dd_free(s->alloc, s->bars, s->cap * sizeof(pa_bar));
	}
	s->bars = b->bars;
	s->count = b->count;
	s->cap = b->cap;
	b->bars = NULL;
	b->count = 0;
	b->cap = 0;
}

/* Whether the builder has stopped taking input: memory ran out, a bar's trade count overflowed, or a hole was reached. */
static bool pa_builder_refused(const pa_builder* b)
{
	return b->failed || b->overflow || b->gap_bars != 0;
}

/* Why the builder stopped. Called once pa_builder_refused, so the first reason that holds is the one reported. */
static dd_status pa_builder_fail(const pa_builder* b, const char* path, dd_error* err)
{
	if (b->failed)
	{
		return pa_fail(err, DD_NO_MEMORY, "out of memory building bars");
	}
	if (b->overflow)
	{
		return pa_fail(err, DD_TOO_LARGE, "a bar would count more than 2147483647 trades; use a shorter interval");
	}
	char when[PA_TIME_TEXT];
	char message[PA_PATH + 160];
	pa_format_time_ms(b->gap_time, when);
	snprintf(message, sizeof message,
	         "%s: a hole of %" PRId64 " bars from %s reaches the %" PRId64
	         "-bar fill limit; import the missing archives",
	         path, b->gap_bars, when, PA_MAX_FILL_BARS);
	return pa_fail(err, DD_LIMIT, message);
}

/* ---- Binance CSV ------------------------------------------------------------------------------------------------- */

static dd_status pa_cannot_open(const char* path, dd_error* err)
{
	char buf[PA_PATH + 32];
	snprintf(buf, sizeof buf, "cannot open %s", path);
	return pa_fail(err, DD_NOT_FOUND, buf);
}

static dd_status pa_binance_row_fail(const char* path, size_t row, dd_error* err)
{
	char message[PA_PATH + 96];
	snprintf(message, sizeof message, "%s:%zu: malformed Binance CSV row", path, row);
	return pa_fail(err, DD_INVALID_ARGUMENT, message);
}

static bool pa_csv_boolean(dd_string text, bool* value)
{
	if (pa_eq(text, "true") || pa_eq(text, "True") || pa_eq(text, "TRUE") || pa_eq(text, "1"))
	{
		*value = true;
		return true;
	}
	if (pa_eq(text, "false") || pa_eq(text, "False") || pa_eq(text, "FALSE") || pa_eq(text, "0"))
	{
		*value = false;
		return true;
	}
	return false;
}

/* Binance CSVs state epoch milliseconds, except spot archives from 2025, which state microseconds. The unit is read from
   the digits: 13 are milliseconds and 16 are microseconds, and both reach from 2001 to 2286, so no value is in both. Any
   other form is refused, and so is a file whose timestamps mix the two. Microseconds lose their sub-millisecond digits,
   which never carries a time into the next millisecond. */
typedef enum pa_time_unit
{
	PA_TIME_UNKNOWN,
	PA_TIME_MILLIS,
	PA_TIME_MICROS
} pa_time_unit;

/* One timestamp cell as epoch milliseconds. *unit is the file's unit so far: the first cell sets it, and a cell of the
   other unit is refused. */
static bool pa_csv_time(dd_string cell, pa_time_unit* unit, int64_t* ms)
{
	if (cell.len != 13 && cell.len != 16)
	{
		return false;
	}
	for (size_t i = 0; i < cell.len; i += 1)
	{
		if (cell.p[i] < '0' || cell.p[i] > '9')
		{
			return false;
		}
	}
	const pa_time_unit found = cell.len == 13 ? PA_TIME_MILLIS : PA_TIME_MICROS;
	int64_t value = 0;
	if ((*unit != PA_TIME_UNKNOWN && *unit != found) || !pa_parse_i64(cell, &value))
	{
		return false;
	}
	*unit = found;
	*ms = found == PA_TIME_MILLIS ? value : value / INT64_C(1000);
	return true;
}

static dd_status pa_binance_time_fail(const char* path, size_t row, dd_string cell, dd_error* err)
{
	char message[PA_PATH + 160];
	const size_t shown = cell.len < 24 ? cell.len : 24;
	snprintf(message, sizeof message,
	         "%s:%zu: timestamp %.*s is neither 13-digit milliseconds nor 16-digit microseconds, or differs from the "
	         "file's unit",
	         path, row, (int)shown, cell.p != NULL ? (const char*)cell.p : "");
	return pa_fail(err, DD_INVALID_ARGUMENT, message);
}

static dd_status pa_load_trade_lines(pa_lines* lines, const char* path, pa_builder* b, size_t* rows, dd_error* err)
{
	bool first = true;
	size_t row = 0;
	pa_time_unit unit = PA_TIME_UNKNOWN;
	for (;;)
	{
		char* line = NULL;
		size_t len = 0;
		bool got = false;
		const dd_status st = pa_lines_next(lines, &line, &len, &got, err);
		if (st != DD_OK)
		{
			return st;
		}
		if (!got)
		{
			return DD_OK;
		}
		row += 1;
		const dd_string text = pa_trim(dd_string_make((const uint8_t*)line, len));
		if (text.len == 0)
		{
			continue;
		}
		if (first)
		{
			first = false;
			/* Newer archives carry a header row; older ones do not. */
			if (pa_starts(text, "id,"))
			{
				continue;
			}
		}

		/* id,price,qty,quote_qty,time,is_buyer_maker */
		dd_string cells[7];
		size_t count = 0;
		int64_t id = 0;
		int64_t time_ms = 0;
		double price = 0.0;
		double qty = 0.0;
		double quote = 0.0;
		bool buyer_is_maker = false;
		bool best_match = false;
		if (!pa_split_cells(text, ',', cells, 7, &count) || (count != 6 && count != 7) ||
		    !pa_parse_i64(cells[0], &id) || id < 0 || !pa_parse_real(cells[1], &price) || !isfinite(price) ||
		    price <= 0.0 || !pa_parse_real(cells[2], &qty) || !isfinite(qty) || qty < 0.0 ||
		    !pa_parse_real(cells[3], &quote) || !isfinite(quote) || quote < 0.0 ||
		    !pa_csv_boolean(cells[5], &buyer_is_maker) || (count == 7 && !pa_csv_boolean(cells[6], &best_match)))
		{
			return pa_binance_row_fail(path, row, err);
		}
		if (!pa_csv_time(cells[4], &unit, &time_ms))
		{
			return pa_binance_time_fail(path, row, cells[4], err);
		}
		if (quote == 0.0)
		{
			quote = price * qty;
		}
		if (!isfinite(quote))
		{
			return pa_binance_row_fail(path, row, err);
		}

		/* A file that starts inside data already read overlaps it, typically a daily archive beside the monthly one
		   covering the same dates. */
		if (*rows == 0 && !pa_builder_continues(b, time_ms))
		{
			char when[PA_TIME_TEXT];
			pa_format_time_ms(time_ms, when);
			char buf[PA_PATH + 160];
			snprintf(buf, sizeof buf,
			         "%s starts at %s, inside trades already read; remove overlapping daily/monthly archives", path,
			         when);
			return pa_fail(err, DD_INVALID_ARGUMENT, buf);
		}
		if (time_ms < b->last_time)
		{
			return pa_binance_row_fail(path, row, err);
		}
		pa_builder_push(b, time_ms, price, qty, quote, buyer_is_maker);
		*rows += 1;
		if (pa_builder_refused(b))
		{
			return pa_builder_fail(b, path, err);
		}
	}
}

dd_status pa_load_trades_csv(const char* path, pa_builder* b, size_t* rows, dd_error* err)
{
	*rows = 0;
	pa_lines lines;
	if (pa_lines_open(&lines, path, b->alloc, err) != DD_OK)
	{
		return pa_cannot_open(path, err);
	}
	const dd_status st = pa_load_trade_lines(&lines, path, b, rows, err);
	pa_lines_close(&lines);
	return st;
}

pa_csv_kind pa_detect_csv_kind(const char* path, const dd_allocator* alloc)
{
	pa_lines lines;
	dd_error err;
	if (pa_lines_open(&lines, path, alloc, &err) != DD_OK)
	{
		return PA_CSV_UNKNOWN;
	}
	char* line = NULL;
	size_t len = 0;
	bool got = false;
	pa_csv_kind kind = PA_CSV_UNKNOWN;
	if (pa_lines_next(&lines, &line, &len, &got, &err) == DD_OK && got)
	{
		const dd_string text = dd_string_make((const uint8_t*)line, len);
		size_t commas = 0;
		for (size_t i = 0; i < len; i += 1)
		{
			commas += line[i] == ',' ? 1 : 0;
		}
		if (pa_starts(text, "open_time"))
		{
			kind = PA_CSV_KLINES;
		}
		else if (pa_starts(text, "id,"))
		{
			kind = PA_CSV_TRADES;
		}
		/* Aggregate trades are wide enough for the trades layout, which would read their trade ids as timestamps and
		   publish bars dated 1970. */
		else if (pa_starts(text, "agg_trade_id"))
		{
			kind = PA_CSV_UNKNOWN;
		}
		/* Older archives ship no header, but the two layouts differ in width. */
		else if (commas >= 10)
		{
			kind = PA_CSV_KLINES;
		}
		else if (commas >= 4)
		{
			kind = PA_CSV_TRADES;
		}
	}
	pa_lines_close(&lines);
	return kind;
}

static dd_status pa_load_kline_lines(pa_lines* lines, const char* path, pa_builder* b, size_t* rows, dd_error* err)
{
	bool first = true;
	size_t row = 0;
	int64_t span = 0;
	pa_time_unit unit = PA_TIME_UNKNOWN;
	for (;;)
	{
		char* line = NULL;
		size_t len = 0;
		bool got = false;
		const dd_status st = pa_lines_next(lines, &line, &len, &got, err);
		if (st != DD_OK)
		{
			return st;
		}
		if (!got)
		{
			return DD_OK;
		}
		row += 1;
		const dd_string text = pa_trim(dd_string_make((const uint8_t*)line, len));
		if (text.len == 0)
		{
			continue;
		}
		if (first)
		{
			first = false;
			if (pa_starts(text, "open_time,"))
			{
				continue;
			}
		}

		/* open_time,open,high,low,close,volume,close_time,quote_volume,count,taker_buy_volume,... */
		dd_string cells[12];
		size_t count = 0;
		double field[12] = {0};
		int64_t time = 0;
		int64_t close_time = 0;
		int64_t trades = 0;
		bool valid = pa_split_cells(text, ',', cells, 12, &count) && count >= 11;
		for (size_t i = 0; valid && i < count; i += 1)
		{
			valid = pa_parse_real(cells[i], &field[i]) && isfinite(field[i]);
		}
		if (!valid || !pa_parse_i64(cells[8], &trades) || trades < 0 || trades > INT32_MAX)
		{
			return pa_binance_row_fail(path, row, err);
		}
		if (!pa_csv_time(cells[0], &unit, &time))
		{
			return pa_binance_time_fail(path, row, cells[0], err);
		}
		if (!pa_csv_time(cells[6], &unit, &close_time))
		{
			return pa_binance_time_fail(path, row, cells[6], err);
		}
		if (close_time < time)
		{
			return pa_binance_row_fail(path, row, err);
		}
		pa_bar k;
		memset(&k, 0, sizeof k);
		k.time = time;
		k.open = field[1];
		k.high = field[2];
		k.low = field[3];
		k.close = field[4];
		k.volume = field[5];
		k.quote = field[7];
		k.trades = (int32_t)trades;
		k.buy_volume = field[9];
		if (k.low <= 0.0 || k.low > pa_min(k.open, k.close) || k.high < pa_max(k.open, k.close) || k.high < k.low ||
		    k.volume < 0.0 || k.quote < 0.0 || k.buy_volume < 0.0 || k.buy_volume > k.volume || field[10] < 0.0)
		{
			return pa_binance_row_fail(path, row, err);
		}
		/* Binance closes a kline one millisecond before the next one opens. Every kline in a file spans what its
		   first one does, as pa_kline_interval_ms reads the file's interval from that one, and each lies wholly
		   inside one bar: a longer or misaligned kline would be credited to the bar it opens in. */
		const int64_t kline_span = close_time - time + 1;
		if (span == 0)
		{
			span = kline_span;
		}
		if (kline_span != span || time / b->interval_ms != close_time / b->interval_ms)
		{
			char when[PA_TIME_TEXT];
			pa_format_time_ms(time, when);
			char buf[PA_PATH + 200];
			snprintf(buf, sizeof buf, "%s:%zu: the kline at %s spans %" PRId64 " ms, %s", path, row, when, kline_span,
			         kline_span != span ? "unlike the file's first kline" : "across a bar boundary");
			return pa_fail(err, DD_INVALID_ARGUMENT, buf);
		}
		if (!pa_builder_push_bar(b, &k))
		{
			char when[PA_TIME_TEXT];
			pa_format_time_ms(k.time, when);
			char buf[PA_PATH + 200];
			snprintf(buf, sizeof buf,
			         "%s: kline at %s does not follow the previous one; remove overlapping daily/monthly archives or "
			         "duplicate rows",
			         path, when);
			return pa_fail(err, DD_INVALID_ARGUMENT, buf);
		}
		*rows += 1;
		if (pa_builder_refused(b))
		{
			return pa_builder_fail(b, path, err);
		}
	}
}

dd_status pa_load_klines_csv(const char* path, pa_builder* b, size_t* rows, dd_error* err)
{
	*rows = 0;
	pa_lines lines;
	if (pa_lines_open(&lines, path, b->alloc, err) != DD_OK)
	{
		return pa_cannot_open(path, err);
	}
	const dd_status st = pa_load_kline_lines(&lines, path, b, rows, err);
	pa_lines_close(&lines);
	return st;
}

int64_t pa_kline_interval_ms(const char* path, const dd_allocator* alloc)
{
	pa_lines lines;
	dd_error err;
	if (pa_lines_open(&lines, path, alloc, &err) != DD_OK)
	{
		return 0;
	}
	int64_t result = 0;
	pa_time_unit unit = PA_TIME_UNKNOWN;
	for (;;)
	{
		char* line = NULL;
		size_t len = 0;
		bool got = false;
		if (pa_lines_next(&lines, &line, &len, &got, &err) != DD_OK || !got)
		{
			break;
		}
		if (len == 0 || line[0] < '0' || line[0] > '9')
		{
			continue;
		}
		/* open_time,open,high,low,close,volume,close_time,... */
		dd_string cells[12];
		size_t count = 0;
		int64_t open = 0;
		int64_t close = 0;
		if (pa_split_cells(dd_string_make((const uint8_t*)line, len), ',', cells, 12, &count) && count >= 7 &&
		    pa_csv_time(cells[0], &unit, &open) && pa_csv_time(cells[6], &unit, &close) && close >= open)
		{
			/* Binance closes a kline one millisecond before the next one opens. */
			result = close - open + 1;
			break;
		}
	}
	pa_lines_close(&lines);
	return result;
}

/* ---- The SPQB file ----------------------------------------------------------------------------------------------- */

typedef struct pa_out_file
{
	sys_file file;
	uint64_t offset;
	dd_status status;
	dd_error* err;
} pa_out_file;

static void pa_put(pa_out_file* o, const void* p, size_t n)
{
	if (o->status != DD_OK || n == 0)
	{
		return;
	}
	size_t done = 0;
	o->status = sys_file_write_at(&o->file, o->offset, dd_view_u8_make((const uint8_t*)p, n), &done, o->err);
	o->offset += n;
}

static void pa_put_text(pa_out_file* o, const char* text)
{
	const uint32_t size = (uint32_t)strlen(text);
	pa_put(o, &size, sizeof size);
	pa_put(o, text, size);
}

dd_status pa_write_bars(const char* path, const pa_series* s, dd_error* err)
{
	/* What the reader would refuse is never written. */
	const dd_status valid = s->generic ? pa_valid_generic(s, err) : pa_valid_v1(s, err);
	if (valid != DD_OK)
	{
		return valid;
	}
	/* A bar file is a result: one that exists is refused, never replaced. */
	const sys_open_mode mode = {SYS_ACCESS_WRITE, SYS_CREATE_NEW, 0, 0, true};
	pa_out_file o = {{0}, 0, DD_OK, err};
	const dd_status opened = sys_file_open(dd_string_cstr(path), mode, &o.file, err);
	if (opened != DD_OK)
	{
		char buf[PA_PATH + 48];
		if (opened == DD_EXISTS)
		{
			snprintf(buf, sizeof buf, "refusing to overwrite bar file %s", path);
			return pa_fail(err, DD_EXISTS, buf);
		}
		snprintf(buf, sizeof buf, "cannot write %s", path);
		return pa_fail(err, DD_IO, buf);
	}
	const uint32_t version = s->generic ? 2 : PA_BARS_VERSION;
	const int64_t interval = s->interval_ms;
	const int64_t count = (int64_t)s->count;
	const uint32_t symbol_len = (uint32_t)strlen(s->symbol);
	pa_put(&o, PA_BARS_MAGIC, 4);
	pa_put(&o, &version, sizeof version);
	pa_put(&o, &interval, sizeof interval);
	pa_put(&o, &count, sizeof count);
	pa_put(&o, &symbol_len, sizeof symbol_len);
	pa_put(&o, s->symbol, symbol_len);
	if (s->generic)
	{
		const uint32_t volume = s->market.volume_available ? 1 : 0;
		pa_put(&o, &volume, sizeof volume);
		pa_put_text(&o, s->market.source);
		pa_put_text(&o, s->market.currency);
		pa_put_text(&o, s->market.calendar);
		pa_put_text(&o, s->market.price_basis);
	}
	pa_put(&o, s->bars, s->count * sizeof(pa_bar));
	if (s->generic)
	{
		pa_put(&o, s->sessions, s->count * sizeof(int64_t));
	}
	if (o.status == DD_OK)
	{
		o.status = sys_file_flush(&o.file, err);
	}
	sys_file_close(&o.file);
	if (o.status != DD_OK)
	{
		/* The file this made is removed, so no partial bar file is left for a later run to read. Best effort: the
		   failure reported is the write's. */
		dd_error ignored = {DD_OK, {0}};
		(void)sys_path_delete(dd_string_cstr(path), &ignored);
		char buf[PA_PATH + 32];
		snprintf(buf, sizeof buf, "failed writing bar file %s", path);
		return pa_fail(err, DD_IO, buf);
	}
	return DD_OK;
}

typedef struct pa_in
{
	const uint8_t* p;
	size_t len;
	size_t pos;
	bool ok;
} pa_in;

static void pa_take(pa_in* in, void* out, size_t n)
{
	if (n == 0)
	{
		return;
	}
	if (!in->ok || in->len - in->pos < n)
	{
		in->ok = false;
		memset(out, 0, n);
		return;
	}
	memcpy(out, in->p + in->pos, n);
	in->pos += n;
}

static bool pa_take_text(pa_in* in, char out[PA_MARKET_TEXT])
{
	uint32_t size = 0;
	pa_take(in, &size, sizeof size);
	if (!in->ok || size == 0 || size > 256)
	{
		return false;
	}
	pa_take(in, out, size);
	out[in->ok ? size : 0] = '\0';
	return in->ok && pa_valid_text(out, 256);
}

static dd_status pa_bars_fail(const char* path, const char* what, dd_error* err)
{
	char buf[PA_PATH + 64];
	snprintf(buf, sizeof buf, "%s %s", path, what);
	return pa_fail(err, DD_MALFORMED, buf);
}

static dd_status pa_parse_bars(const char* path, pa_in* in, pa_series* cand, dd_error* err)
{
	char magic[4] = {0};
	uint32_t version = 0;
	int64_t interval = 0;
	int64_t count = 0;
	uint32_t symbol_len = 0;
	pa_take(in, magic, 4);
	pa_take(in, &version, sizeof version);
	pa_take(in, &interval, sizeof interval);
	pa_take(in, &count, sizeof count);
	pa_take(in, &symbol_len, sizeof symbol_len);
	if (!in->ok || memcmp(magic, PA_BARS_MAGIC, 4) != 0 || (version != PA_BARS_VERSION && version != 2))
	{
		return pa_bars_fail(path, "is not a supported price-app bar file", err);
	}
	if (count < 0 || interval <= 0 || symbol_len > 64)
	{
		return pa_bars_fail(path, "has an implausible header", err);
	}
	cand->generic = version == 2;
	pa_take(in, cand->symbol, symbol_len);
	cand->symbol[symbol_len] = '\0';
	if (!in->ok)
	{
		return pa_bars_fail(path, "has a truncated or inconsistent record count", err);
	}
	if (cand->generic)
	{
		uint32_t volume = 0;
		pa_take(in, &volume, sizeof volume);
		if (!in->ok || volume > 1 || !pa_take_text(in, cand->market.source) ||
		    !pa_take_text(in, cand->market.currency) || !pa_take_text(in, cand->market.calendar) ||
		    !pa_take_text(in, cand->market.price_basis))
		{
			return pa_bars_fail(path, "has invalid SPQB-v2 market metadata", err);
		}
		cand->market.volume_available = volume == 1;
	}
	const uint64_t header_bytes = in->pos;
	const uint64_t file_bytes = in->len;
	const uint64_t record_bytes = sizeof(pa_bar) + (cand->generic ? sizeof(int64_t) : 0);
	if ((uint64_t)count > (file_bytes - header_bytes) / record_bytes || (uint64_t)count > SIZE_MAX / sizeof(pa_bar) ||
	    (cand->generic && count > INT32_MAX) || header_bytes + (uint64_t)count * record_bytes != file_bytes)
	{
		return pa_bars_fail(path, "has a truncated or inconsistent record count", err);
	}
	cand->interval_ms = interval;
	const size_t n = (size_t)count;
	void* p = NULL;
	size_t cap = 0;
	if (n != 0 && !pa_reserve(cand->alloc, &p, &cap, n, sizeof(pa_bar)))
	{
		return pa_fail(err, DD_NO_MEMORY, "out of memory reading bars");
	}
	cand->bars = (pa_bar*)p;
	cand->cap = cap;
	cand->count = n;
	pa_take(in, cand->bars, n * sizeof(pa_bar));
	if (cand->generic)
	{
		p = NULL;
		cap = 0;
		if (!pa_reserve(cand->alloc, &p, &cap, n != 0 ? n : 1, sizeof(int64_t)))
		{
			return pa_fail(err, DD_NO_MEMORY, "out of memory reading bars");
		}
		cand->sessions = (int64_t*)p;
		cand->sessions_cap = cap;
		pa_take(in, cand->sessions, n * sizeof(int64_t));
	}
	if (!in->ok)
	{
		return pa_bars_fail(path, "is truncated", err);
	}
	return cand->generic ? pa_valid_generic(cand, err) : pa_valid_v1(cand, err);
}

dd_status pa_read_bars(const char* path, pa_series* s, dd_error* err)
{
	uint8_t* bytes = NULL;
	size_t size = 0;
	if (pa_read_file(path, s->alloc, &bytes, &size, err) != DD_OK)
	{
		return pa_cannot_open(path, err);
	}
	pa_in in = {bytes, size, 0, true};
	pa_series cand;
	pa_series_init(&cand, s->alloc);
	const dd_status st = pa_parse_bars(path, &in, &cand, err);
	dd_free(s->alloc, bytes, size + 1);
	if (st != DD_OK)
	{
		pa_series_free(&cand);
		return st;
	}
	pa_series_move(s, &cand);
	return DD_OK;
}

uint64_t pa_hash_bars(const pa_series* s)
{
	pa_hasher h = pa_hasher_make();
	pa_hasher_text(&h, s->symbol);
	pa_hasher_feed(&h, &s->interval_ms, sizeof s->interval_ms);
	pa_hasher_feed(&h, s->bars, s->count * sizeof(pa_bar));
	if (s->generic)
	{
		pa_hasher_text(&h, "SPQB-v2");
		const uint32_t volume = s->market.volume_available ? 1 : 0;
		pa_hasher_feed(&h, &volume, sizeof volume);
		const char* texts[4] = {s->market.source, s->market.currency, s->market.calendar, s->market.price_basis};
		for (int i = 0; i < 4; i += 1)
		{
			const uint32_t size = (uint32_t)strlen(texts[i]);
			pa_hasher_feed(&h, &size, sizeof size);
			pa_hasher_text(&h, texts[i]);
		}
		pa_hasher_feed(&h, s->sessions, s->count * sizeof(int64_t));
	}
	return h.h;
}
