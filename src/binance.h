/* binance.h - Binance's public data archives: names, verified downloads and typed CSV records.

   Application-owned acquisition over libfindata's client. Every view passed in is borrowed; what a call returns lives
   in the arena it was given. */

#ifndef PA_BINANCE_H
#define PA_BINANCE_H

#include <fg_data.h>

#ifdef __cplusplus
extern "C"
{
#endif

typedef enum pa_binance_market
{
	PA_BINANCE_SPOT,
	PA_BINANCE_UM,
	PA_BINANCE_CM
} pa_binance_market;

typedef enum pa_binance_kind
{
	PA_BINANCE_KLINES,
	PA_BINANCE_TRADES,
	PA_BINANCE_AGG_TRADES,
	PA_BINANCE_FUNDING_RATE,
	PA_BINANCE_METRICS
} pa_binance_kind;

typedef enum pa_binance_period
{
	PA_BINANCE_DAILY,
	PA_BINANCE_MONTHLY
} pa_binance_period;

typedef struct pa_binance_file
{
	pa_binance_market market;
	pa_binance_kind kind;
	pa_binance_period period;
	dd_string symbol;   /* [A-Z0-9][A-Z0-9_]{0,63}; no case conversion */
	dd_string interval; /* required for klines; empty for every other kind */
	dd_string date;     /* daily YYYY-MM-DD, monthly YYYY-MM, years 1970..9999 */
} pa_binance_file;

typedef struct pa_binance_limits
{
	size_t max_archive_bytes; /* 0: 256 MiB compressed */
	size_t max_csv_bytes;     /* 0: 512 MiB, both declared and actual size */
	size_t max_rows;          /* 0: 10 million data rows a file */
	size_t max_archives;      /* 0: 3660 files a window, checked up front */
} pa_binance_limits;

typedef struct pa_binance_names
{
	char zip_url[512];
	char checksum_url[528];
	char zip_name[128];
	char csv_name[128];
} pa_binance_names;

/* Validation and names alone. Intervals: 1s (spot only), 1m, 3m, 5m, 15m, 30m, 1h, 2h, 4h, 6h, 8h, 12h, 1d, 3d, 1w, 1mo
   and the legacy 1M, kept verbatim. URLs are https://data.binance.vision/data/{spot|futures/um|futures/cm}, such as
   ETHUSDT-trades-2024-07-22.zip and ETHUSDT-1m-2024-07.zip; the sidecar is the ZIP's URL followed by .CHECKSUM. The
   download-only kinds use the provider's spellings aggTrades, fundingRate and metrics. A valid name is no promise the
   archive exists. DD_INVALID_ARGUMENT. */
dd_status pa_binance_build_names(const pa_binance_file* file, pa_binance_names* out, dd_error* error);

/* Fetches the ZIP, then its mandatory .CHECKSUM, and verifies the compressed bytes' SHA-256 before any ZIP parsing. One
   regular, unencrypted member with the expected name is accepted, stored or deflated, ZIP64 included; the end record,
   central directory, local header and any data descriptor must agree on its CRC and sizes, and its bytes must match
   them. Nothing is written to disk. The CSV is checked against no schema here.
   The responses are held in scratch, restored before the call returns; *csv lives in arena, and is untouched on
   failure. A ZIP's 404 is DD_NOT_FOUND; a checksum's 404 is DD_CHANGED, so a missing archive cannot bypass the check.
   Another HTTP failure is DD_REFUSED (fg_client_http_status has the status), a digest or sidecar failure DD_CHANGED,
   an unsafe or corrupt ZIP DD_MALFORMED, a limit DD_LIMIT. Transport failures propagate. */
dd_status pa_binance_download(fg_client* client, const pa_binance_file* file, const pa_binance_limits* limits,
                              dd_arena* arena, dd_arena* scratch, dd_string* csv, dd_error* error);

/* The SHA-256 of data, as a .CHECKSUM sidecar records it in hex; DD_IO when the system's implementation fails. */
dd_status pa_sha256(dd_view_u8 data, uint8_t digest[32], dd_error* error);

typedef struct pa_binance_kline
{
	int64_t open_time_us;
	int64_t close_time_us;
	dd_string open;
	dd_string high;
	dd_string low;
	dd_string close;
	dd_string volume;
	dd_string asset_volume;
	dd_string taker_buy_volume;
	dd_string taker_buy_asset_volume;
	dd_string ignore;
	uint64_t trade_count;
} pa_binance_kline;

typedef struct pa_binance_trade
{
	uint64_t id;
	dd_string price;
	dd_string quantity;
	dd_string asset_quantity;
	int64_t time_us;
	bool buyer_maker;
	bool has_best_match;
	bool best_match;
} pa_binance_trade;

typedef struct pa_binance_record
{
	pa_binance_kind kind;
	union
	{
		pa_binance_kline kline;
		pa_binance_trade trade;
	} value;
	dd_view_string fields; /* the CSV's decoded lexemes, no header */
	size_t row_index;      /* the data row, from 0 */
} pa_binance_record;

/* Everything passed to the callback is borrowed until it returns. Its status and error propagate unchanged; earlier
   callbacks are not undone by a later failure, and none is called before the checksum and the ZIP are verified.
   Typed records are klines and trades alone; aggTrades, fundingRate and metrics are download-only and refused
   (DD_INVALID_ARGUMENT) before any callback or request.
   Klines have 12 columns; spot trades 7 (isBestMatch included); UM and CM trades 6. An optional header must match the
   known columns, snake_case or the provider's camelCase. Headerless files are valid; empty and header-only files
   are not.
   Times are exact Unix int64 microseconds: spot archives from 2025-01 hold microseconds, earlier spot and every futures
   archive milliseconds, multiplied by 1000 with overflow checked - chosen by market and archive date, never guessed.
   Trade and open times must fall in the archive's period, and a close time not before its open. IDs and counts are
   exact uint64; booleans true or false without case. Decimals stay exact, nonnegative JSON-number lexemes of at most
   256 bytes. For spot and UM the asset amounts are quote amounts; for CM they are base amounts and volume and quantity
   are contract counts. */
typedef dd_status (*pa_binance_callback)(void* user, const pa_binance_file* file, const pa_binance_record* record,
                                         dd_error* error);

/* Parses csv with scratch for its decoded fields, restored as it goes. */
dd_status pa_binance_parse_csv(const pa_binance_file* file, dd_string csv, const pa_binance_limits* limits,
                               dd_arena* scratch, pa_binance_callback callback, void* user, dd_error* error);

/* Downloads and parses one file, its memory from alloc and given back before the call returns. */
dd_status pa_binance_fetch(fg_client* client, const pa_binance_file* file, const pa_binance_limits* limits,
                           const dd_allocator* alloc, pa_binance_callback callback, void* user, dd_error* error);

typedef struct pa_binance_window
{
	pa_binance_market market;
	pa_binance_kind kind;
	pa_binance_period period;
	dd_string symbol;
	dd_string interval;
	dd_string start_date; /* both required, inclusive YYYY-MM-DD */
	dd_string end_date;
} pa_binance_window;

/* Ascending explicit dates, no wall clock or default window. Daily selects each day; monthly the whole months the
   inclusive window touches, as cli download does. Stops on the first error, a 404 included; memory is given back
   between files. */
dd_status pa_binance_fetch_window(fg_client* client, const pa_binance_window* window, const pa_binance_limits* limits,
                                  const dd_allocator* alloc, pa_binance_callback callback, void* user, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif
