/* bars.h - the bar series: Binance trades and klines aggregated into bars, generic OHLCV CSV, and the SPQB bar file. */

#ifndef PA_BARS_H
#define PA_BARS_H

#include "common.h"

typedef struct pa_bar
{
	int64_t time; /* open time, epoch ms */
	double open;
	double high;
	double low;
	double close;
	double volume;     /* base asset traded */
	double quote;      /* quote asset traded */
	double buy_volume; /* base asset bought by the aggressor */
	int32_t trades;
	int32_t filled; /* 1 when the interval had no trades */
} pa_bar;

_Static_assert(sizeof(pa_bar) == 72, "the bar layout is written to disk verbatim");

#define PA_MARKET_TEXT 257

typedef struct pa_market
{
	char source[PA_MARKET_TEXT];
	char currency[PA_MARKET_TEXT];
	char calendar[PA_MARKET_TEXT];
	char price_basis[PA_MARKET_TEXT];
	bool volume_available;
} pa_market;

/* binance, unspecified, utc, raw, with volume. */
void pa_market_default(pa_market* m);

typedef struct pa_series
{
	int64_t interval_ms;
	char symbol[PA_MARKET_TEXT];
	pa_bar* bars;
	size_t count;
	size_t cap;
	bool generic;
	pa_market market;
	int64_t* sessions; /* count of them when generic */
	size_t sessions_cap;
	const dd_allocator* alloc;
} pa_series;

/* An empty series of 1 s bars with the default market. */
void pa_series_init(pa_series* s, const dd_allocator* alloc);
void pa_series_free(pa_series* s);
/* Moves from into to, freeing what to held; from is left empty. */
void pa_series_move(pa_series* to, pa_series* from);
bool pa_series_push(pa_series* s, const pa_bar* b);
bool pa_series_push_session(pa_series* s, int64_t session);

static inline int64_t pa_series_session(const pa_series* s, size_t i)
{
	return s->generic ? s->sessions[i] : s->bars[i].time / 86400000;
}

/* The index of the bar opening at time, or count when none does. */
size_t pa_bar_index_at_time(const pa_series* s, int64_t time);
const char* pa_bar_format_name(const pa_series* s);

/* Reads a generic OHLCV CSV into s, whose interval, symbol and market (calendar above all) it keeps. */
dd_status pa_load_ohlcv_csv(const char* path, pa_series* s, dd_error* err);

/* Trades or klines into bars of one interval. */
typedef struct pa_builder
{
	int64_t interval_ms;
	int64_t slot;
	int64_t last_time;
	pa_bar current;
	bool open;
	pa_bar* bars;
	size_t count;
	size_t cap;
	bool failed;      /* memory ran out */
	bool overflow;    /* a bar would count more trades than an int32 holds */
	int64_t gap_bars; /* the first gap longer than the fill limit, in bars; 0 when there is none */
	int64_t gap_time; /* where that gap begins, epoch ms */
	const dd_allocator* alloc;
} pa_builder;

void pa_builder_init(pa_builder* b, int64_t interval_ms, const dd_allocator* alloc);
void pa_builder_free(pa_builder* b);
void pa_builder_push(pa_builder* b, int64_t time_ms, double price, double qty, double quote, bool buyer_is_maker);
/* Merges an already-complete source bar, so a fine-grained kline file can be aggregated to any wider interval by the
   same code path. A kline that does not follow the previous one is refused, never merged into the open bar. */
bool pa_builder_push_bar(pa_builder* b, const pa_bar* source);
/* Whether a source file starting at this time follows what was already read. */
static inline bool pa_builder_continues(const pa_builder* b, int64_t time_ms)
{
	return time_ms >= b->last_time;
}
void pa_builder_finish(pa_builder* b);
/* Moves the bars into s's bars, leaving the builder empty. */
void pa_builder_take(pa_builder* b, pa_series* s);

typedef enum pa_csv_kind
{
	PA_CSV_UNKNOWN,
	PA_CSV_TRADES,
	PA_CSV_KLINES,
} pa_csv_kind;

pa_csv_kind pa_detect_csv_kind(const char* path, const dd_allocator* alloc);

/* Streams one Binance trades CSV into the builder; *rows is how many rows were read. Timestamps are epoch milliseconds or
   microseconds, one unit to a file (pa_csv_time in bars.c). A failure leaves an error. */
dd_status pa_load_trades_csv(const char* path, pa_builder* b, size_t* rows, dd_error* err);

/* Binance kline columns carry taker buy volume and trade count, so a kline file produces the same bar as the raw trades
   it was aggregated from. Every kline must span what the file's first one does and lie inside one bar; one that does
   not is refused, never credited whole to the bar it opens in. */
dd_status pa_load_klines_csv(const char* path, pa_builder* b, size_t* rows, dd_error* err);

/* The interval a kline file was published at, in epoch milliseconds, from its first row's open and close times; 0 when no
   row carries both. pa_load_klines_csv refuses a file whose later rows differ. */
int64_t pa_kline_interval_ms(const char* path, const dd_allocator* alloc);

/* Writes s to a new file at path. A series the reader would refuse is refused before anything is written; a file
   already there is refused with DD_EXISTS and left as it is; a write that fails removes the file it made. */
dd_status pa_write_bars(const char* path, const pa_series* s, dd_error* err);
/* Reads and checks a bar file: a record that breaks the format's rules is refused, never handed on. */
dd_status pa_read_bars(const char* path, pa_series* s, dd_error* err);

uint64_t pa_hash_bars(const pa_series* s);

#endif
