/* cli.c - cli: runs experiments. Headless, deterministic, writes to runs/. */

#include "bars.h"
#include "common.h"
#include "download.h"
#include "experiment.h"
#include "features.h"
#include "model.h"
#include "network.h"
#include "patterns.h"
#include "run.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/heap.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/path.h"

#include <inttypes.h>
#include <stdio.h>

#ifndef PRICE_MLP_REVISION
#define PRICE_MLP_REVISION "unknown"
#endif

/* ---- Options ------------------------------------------------------------------------------------------------------
 * --name value pairs after the command. A bad option is raised here: the first one raised is kept, and the command
 * stops at its next decision, before anything that depends on the option. */

typedef struct pa_cli
{
	const dd_allocator* alloc;
	const char** keys;
	const char** values;
	int32_t count;
	const char* stray;
	bool failed;
	char error[600];
} pa_cli;

static void pa_cli_raise(pa_cli* c, const char* text)
{
	if (!c->failed)
	{
		c->failed = true;
		snprintf(c->error, sizeof c->error, "%s", text);
	}
}

static bool pa_dashes(const char* s)
{
	return s[0] == '-' && s[1] == '-';
}

static int32_t pa_cli_find(const pa_cli* c, const char* key)
{
	for (int32_t i = 0; i < c->count; i += 1)
	{
		if (strcmp(c->keys[i], key) == 0)
		{
			return i;
		}
	}
	return -1;
}

static void pa_cli_parse(pa_cli* c, int32_t argc, const char* const* argv)
{
	for (int32_t i = 2; i < argc; i += 1)
	{
		const char* token = argv[i];
		if (!pa_dashes(token))
		{
			if (c->stray == NULL)
			{
				c->stray = token;
			}
			continue;
		}
		const char* key = token + 2;
		const char* value = "";
		if (i + 1 < argc && !pa_dashes(argv[i + 1]))
		{
			value = argv[i + 1];
			i += 1;
		}
		if (pa_cli_find(c, key) >= 0)
		{
			/* Refused, rather than letting whichever of the two values came last decide what the command runs. */
			char text[600];
			snprintf(text, sizeof text, "duplicate option --%s; give each option once", key);
			pa_cli_raise(c, text);
			continue;
		}
		const int32_t at = c->count;
		c->count += 1;
		c->keys[at] = key;
		c->values[at] = value;
	}
}

/* A misspelt or misplaced argument must fail, not silently run the defaults: `walk --agnet breakout` once trained a
   DQN, and `audit file.bin` audited data/bars/bars.bin. */
static void pa_cli_reject_stray(pa_cli* c)
{
	if (c->stray != NULL)
	{
		char text[600];
		snprintf(text, sizeof text, "unexpected argument '%s'; options take the form --name value", c->stray);
		pa_cli_raise(c, text);
	}
}

static bool pa_listed(const char* key, const char* const* allowed, size_t count)
{
	for (size_t i = 0; i < count; i += 1)
	{
		if (strcmp(key, allowed[i]) == 0)
		{
			return true;
		}
	}
	return false;
}

/* The first key not allowed, in byte order; NULL when every key is. */
static const char* pa_cli_unknown(const pa_cli* c, const char* const* allowed, size_t count)
{
	const char* first = NULL;
	for (int32_t i = 0; i < c->count; i += 1)
	{
		if (!pa_listed(c->keys[i], allowed, count) && (first == NULL || strcmp(c->keys[i], first) < 0))
		{
			first = c->keys[i];
		}
	}
	return first;
}

static void pa_cli_require_known(pa_cli* c, const char* const* allowed, size_t count)
{
	pa_cli_reject_stray(c);
	const char* unknown = pa_cli_unknown(c, allowed, count);
	if (unknown != NULL)
	{
		char text[600];
		snprintf(text, sizeof text, "unknown option --%s", unknown);
		pa_cli_raise(c, text);
	}
}

/* Switches such as --force are only ever asked has(); every other option needs a value. A bare `--q-lr` once trained
   at 1, and a bare --out wrote into ./1. */
static bool pa_cli_has(const pa_cli* c, const char* key)
{
	return pa_cli_find(c, key) >= 0;
}

static bool pa_cli_blank(const pa_cli* c, const char* key)
{
	const int32_t at = pa_cli_find(c, key);
	return at >= 0 && c->values[at][0] == '\0';
}

static const char* pa_cli_text(pa_cli* c, const char* key, const char* fallback)
{
	const int32_t at = pa_cli_find(c, key);
	if (at < 0)
	{
		return fallback;
	}
	if (c->values[at][0] == '\0')
	{
		char text[600];
		snprintf(text, sizeof text, "--%s needs a value", key);
		pa_cli_raise(c, text);
		return fallback;
	}
	return c->values[at];
}

/* As strtoll reads base 10: spaces, a sign and digits. Strict, the digits must end the text. *out saturates on
   overflow, which fails, and is 0 when there are no digits, which fails too. */
static bool pa_strtoll(const char* s, bool strict, int64_t* out)
{
	const char* p = s;
	while (*p == ' ' || (*p >= '\t' && *p <= '\r'))
	{
		p += 1;
	}
	bool negative = false;
	if (*p == '+' || *p == '-')
	{
		negative = *p == '-';
		p += 1;
	}
	const char* digits = p;
	const uint64_t limit = negative ? (uint64_t)INT64_MAX + 1 : (uint64_t)INT64_MAX;
	uint64_t magnitude = 0;
	bool overflow = false;
	while (*p >= '0' && *p <= '9')
	{
		const uint64_t digit = (uint64_t)(*p - '0');
		if (magnitude > (limit - digit) / 10)
		{
			overflow = true;
		}
		else
		{
			magnitude = magnitude * 10 + digit;
		}
		p += 1;
	}
	if (p == digits)
	{
		*out = 0;
		return false;
	}
	if (overflow)
	{
		*out = negative ? INT64_MIN : INT64_MAX;
	}
	else if (negative)
	{
		*out = magnitude == (uint64_t)INT64_MAX + 1 ? INT64_MIN : -(int64_t)magnitude;
	}
	else
	{
		*out = (int64_t)magnitude;
	}
	return !overflow && (!strict || *p == '\0');
}

static int64_t pa_cli_number(pa_cli* c, const char* key, int64_t fallback)
{
	if (!pa_cli_has(c, key))
	{
		return fallback;
	}
	const char* value = pa_cli_text(c, key, "");
	if (value[0] == '\0')
	{
		return fallback;
	}
	int64_t parsed = 0;
	if (!pa_strtoll(value, true, &parsed))
	{
		char text[600];
		snprintf(text, sizeof text, "bad integer --%s '%s'", key, value);
		pa_cli_raise(c, text);
		return fallback;
	}
	return parsed;
}

/* An int option outside int's range would wrap: --seeds 4294967297 once ran one seed. */
static int32_t pa_cli_whole(pa_cli* c, const char* key, int32_t fallback)
{
	const int64_t value = pa_cli_number(c, key, fallback);
	if (value < INT32_MIN || value > INT32_MAX)
	{
		char text[600];
		snprintf(text, sizeof text, "--%s %" PRId64 " is out of range", key, value);
		pa_cli_raise(c, text);
		return fallback;
	}
	return (int32_t)value;
}

static double pa_cli_real(pa_cli* c, const char* key, double fallback)
{
	if (!pa_cli_has(c, key))
	{
		return fallback;
	}
	const char* value = pa_cli_text(c, key, "");
	if (value[0] == '\0')
	{
		return fallback;
	}
	double out = fallback;
	if (!pa_parse_real(dd_string_cstr(value), &out) || !isfinite(out))
	{
		char text[600];
		snprintf(text, sizeof text, "bad finite number --%s '%s'", key, value);
		pa_cli_raise(c, text);
		return fallback;
	}
	return out;
}

/* A text option into a fixed field: one that cannot fit is refused, never cut. */
static void pa_cli_copy(pa_cli* c, char* out, size_t size, const char* key, const char* value)
{
	if (!pa_copy(out, size, dd_string_cstr(value)))
	{
		char text[600];
		snprintf(text, sizeof text, "--%s is too long", key);
		pa_cli_raise(c, text);
	}
}

/* ---- Output ------------------------------------------------------------------------------------------------------ */

static void pa_say(const pa_text* t)
{
	pa_out(pa_text_c(t));
}

static void pa_complain(const char* a, const char* b, const char* c)
{
	pa_err(a);
	pa_err(b);
	pa_err(c);
}

static void pa_print_error(const dd_error* e)
{
	pa_err(e->text);
	pa_err("\n");
}

static const char pa_usage_text[] =
	"Alpha Experiments - Train: prepare data and run offline position-prediction experiments.\n"
	"Launch with dd train <command>. Simulate saved models with dd view.\n\n"
	"  fit --in <csv> --out <model.alpha> --symbol <name> --interval <duration>\n"
	"      --calendar <utc|supplied-name> --currency <unit> [--train-percent 80] [--fill next-open|same-close]\n"
	"      [--source-name local-csv] [--price-basis raw|adjusted] [--seed 1] [--epochs 1] [--episode 3600]\n"
	"      [--cost-bps 5] [--slippage-bps 0] [--hidden 16,16] [--batch 16] [--target-sync 500] [--lr 3e-4]\n"
	"      [--switch-margin 0] [--epsilon-decay 200000]\n"
	"  simulate --model <model.alpha> --data <csv> [--all] [--cost-bps <bps>] [--baseline <rule>] [--controls]\n"
	"  cli download [--symbol ETHUSDT] [--kind trades|aggTrades|klines|fundingRate|metrics]\n"
	"               [--from 2024-07-22] [--to 2024-07-26] [--market um|cm|spot] [--source 1m]\n"
	"               [--period auto|daily|monthly] [--out DIR] [--fixtures DIR]\n"
	"               [--force] [--skip-missing] [--max-archive-bytes N] [--max-csv-bytes N]\n"
	"               [--max-rows N] (positive; default 10000000 typed rows per archive)\n"
	"      The ONLY network command. Mandatory SHA256; failed downloads never replace data.\n\n"
	"  cli bars   --in <dir|file> --out <file> [--interval 1s] [--symbol ETHUSDT]\n"
	"      Aggregate Binance trade or kline CSVs into a causal bar file. Klines\n"
	"      default to their own interval and accept only whole multiples of it.\n"
	"      Timestamps are epoch milliseconds or microseconds, one unit per file.\n\n"
	"  cli bars --format ohlcv --in <csv> --out <file> --symbol <name>\n"
	"           --interval <duration> --calendar <utc|supplied-name> --currency <unit>\n"
	"           [--source-name local-csv] [--price-basis raw|adjusted]\n"
	"      Import time,open,high,low,close[,volume][,session]. Time is UTC epoch ms\n"
	"      at bar OPEN. Non-UTC calendars require integer session IDs supplied\n"
	"      by the data producer. Gaps remain gaps; no bars or flow are invented.\n\n"
	"  cli walk   --bars <file> [--agent dqn] [--seeds 3] [--train 40000]\n"
	"             [--test 10000] [--valid 0] [--gap 2000] [--episode 3600]\n"
	"             [--epochs 2] [--cost-bps 5] [--slippage-bps 0]\n"
	"             [--cost-activity 0] [--hold-penalty 0] [--lr 3e-4]\n"
	"             [--lr-decay 1] [--switch-margin 0] [--hidden 64,64]\n"
	"             [--gamma 0.99] [--epsilon-decay 200000] [--batch 32]\n"
	"             [--target-sync 2000] [--huber-delta 1] [--q-lr 0.1] [--seed 1]\n"
	"             [--out runs]\n"
	"      Walk-forward train and evaluate, with baselines, a cost curve\n"
	"      (1, 2, 5, 10 bps) and shuffled and rotated controls. The headline\n"
	"      is the vote of all seeds; no artifact is picked on the test window.\n"
	"      Parameters are chosen on --valid, never on the test table; with it,\n"
	"      no fold validates on a bar any fold tests. Prints\n"
	"      each variant's break-even round-trip cost and the headline by\n"
	"      calendar year with a rotated timing control inside each year.\n"
	"      Agents: flat, long, short, random, crossover, breakout, qtable, dqn\n\n"
	"  cli audit  --bars <file>\n"
	"      Shift audit: recompute each feature over a truncated series and\n"
	"      prove the value at t is unchanged. Fails loudly on look-ahead.\n\n"
	"  cli patterns --bars <file> [--width 0.25] [--shuffles 200] [--block 0]\n"
	"               [--cost-bps 5] [--seed 1]\n"
	"      Measure whether hour of day, day of week, distance to the previous\n"
	"      day's high, low and close, or the participant proxies carry forward\n"
	"      return. Reports each bucket over both halves of the sample against a\n"
	"      permutation null that accounts for testing every bucket, and flags\n"
	"      PAYS only when the implied position also outlasts its own costs.\n\n"
	"  cli report --run <id> [--root runs]\n"
	"  cli list   [--root runs]\n"
	"  cli verify --run <id> [--root runs]\n"
	"      Re-run a recorded run under <root>/verify and require byte-identical\n"
	"      metrics, equity, learning and policy artifacts.\n"
	"  cli help\n\n"
	"Exit codes: 0 success, 1 a control or the audit failed, 2 bad input.\n";

/* Help asked for is a success; a usage error is bad input, exit 2, never the exit 1 that means a control or the audit
   failed. */
static int32_t pa_usage(int32_t code)
{
	if (code == 0)
	{
		pa_out(pa_usage_text);
	}
	else
	{
		pa_err(pa_usage_text);
	}
	return code;
}

/* ---- Paths ------------------------------------------------------------------------------------------------------- */

static bool pa_is_separator(char ch)
{
	return ch == '/' || ch == '\\';
}

/* The last component of path. */
static const char* pa_filename(const char* path)
{
	const char* name = path;
	for (const char* p = path; *p != '\0'; p += 1)
	{
		if (pa_is_separator(*p))
		{
			name = p + 1;
		}
	}
	return name;
}

/* The folder above path, up to its last separator, or the root when that is the first character: false when path has
   no separator. */
static bool pa_parent(const char* path, char out[PA_PATH])
{
	size_t cut = 0;
	bool found = false;
	for (size_t i = 0; path[i] != '\0'; i += 1)
	{
		if (pa_is_separator(path[i]))
		{
			cut = i;
			found = true;
		}
	}
	if (!found)
	{
		return false;
	}
	const size_t keep = cut == 0 ? 1 : cut;
	return pa_copy(out, PA_PATH, dd_string_make((const uint8_t*)path, keep));
}

static dd_status pa_ensure_parent(const char* path, dd_error* err)
{
	char parent[PA_PATH];
	return pa_parent(path, parent) ? pa_ensure_directory(parent, err) : DD_OK;
}

static bool pa_regular_file(const char* path)
{
	sys_file_info info;
	dd_error e;
	return sys_path_info(dd_string_cstr(path), &info, &e) == DD_OK && info.kind == SYS_KIND_FILE;
}

/* The CSVs of a folder, sorted, or the one file named. */
static void pa_gather_inputs(const char* input, const dd_allocator* alloc, pa_names* files)
{
	if (!pa_is_directory(input))
	{
		pa_names_add(files, dd_string_cstr(input));
		return;
	}
	pa_names names;
	pa_names_init(&names, alloc);
	pa_list_entries(input, false, &names);
	pa_names_sort(&names);
	for (size_t i = 0; i < names.count; i += 1)
	{
		const char* name = pa_names_at(&names, i);
		const size_t len = strlen(name);
		char path[PA_PATH];
		if (len > 4 && strcmp(name + len - 4, ".csv") == 0 && pa_join(path, input, name))
		{
			pa_names_add(files, dd_string_cstr(path));
		}
	}
	pa_names_free(&names);
}

/* The inverse of pa_parse_duration_ms, in the largest unit that divides exactly. */
static void pa_duration_text(int64_t ms, char out[32])
{
	static const int64_t sizes[] = {86400000, 3600000, 60000, 1000};
	static const char* const units[] = {"d", "h", "m", "s"};
	for (size_t i = 0; i < 4; i += 1)
	{
		if (ms != 0 && ms % sizes[i] == 0)
		{
			snprintf(out, 32, "%" PRId64 "%s", ms / sizes[i], units[i]);
			return;
		}
	}
	snprintf(out, 32, "%" PRId64 "ms", ms);
}

static bool pa_same_bytes(const char* a, const char* b, const dd_allocator* alloc)
{
	uint8_t* x = NULL;
	uint8_t* y = NULL;
	size_t nx = 0;
	size_t ny = 0;
	dd_error e;
	bool same = false;
	if (pa_read_file(a, alloc, &x, &nx, &e) == DD_OK && pa_read_file(b, alloc, &y, &ny, &e) == DD_OK)
	{
		same = nx == ny && (nx == 0 || memcmp(x, y, nx) == 0);
	}
	if (x != NULL)
	{
		dd_free(alloc, x, nx + 1);
	}
	if (y != NULL)
	{
		dd_free(alloc, y, ny + 1);
	}
	return same;
}

/* ---- bars -------------------------------------------------------------------------------------------------------- */

static int32_t pa_write_series(const char* output, const pa_series* series)
{
	dd_error err = {DD_OK, ""};
	if (pa_ensure_parent(output, &err) != DD_OK || pa_write_bars(output, series, &err) != DD_OK)
	{
		pa_print_error(&err);
		return 2;
	}
	return 0;
}

static void pa_csv_metadata(pa_cli* c, pa_series* series, const char* symbol, int64_t interval)
{
	series->generic = true;
	series->interval_ms = interval;
	pa_cli_copy(c, series->symbol, sizeof series->symbol, "symbol", symbol);
	pa_cli_copy(c, series->market.source, sizeof series->market.source, "source-name",
	            pa_cli_text(c, "source-name", "local-csv"));
	pa_cli_copy(c, series->market.currency, sizeof series->market.currency, "currency", pa_cli_text(c, "currency", ""));
	pa_cli_copy(c, series->market.calendar, sizeof series->market.calendar, "calendar", pa_cli_text(c, "calendar", ""));
	pa_cli_copy(c, series->market.price_basis, sizeof series->market.price_basis, "price-basis",
	            pa_cli_text(c, "price-basis", "raw"));
}

static int32_t pa_bars_ohlcv(pa_cli* c, const char* input, const char* output, const char* symbol, int64_t interval)
{
	if (!pa_regular_file(input))
	{
		pa_cli_raise(c, "--format ohlcv requires a single CSV file");
		return 2;
	}
	pa_series series;
	pa_series_init(&series, c->alloc);
	pa_csv_metadata(c, &series, symbol, interval);
	if (c->failed)
	{
		pa_series_free(&series);
		return 2;
	}
	dd_error err = {DD_OK, ""};
	if (pa_load_ohlcv_csv(input, &series, &err) != DD_OK)
	{
		pa_print_error(&err);
		pa_series_free(&series);
		return 2;
	}
	if (pa_write_series(output, &series) != 0)
	{
		pa_series_free(&series);
		return 2;
	}
	int64_t gaps = 0;
	for (size_t i = 1; i < series.count; i += 1)
	{
		if (series.bars[i].time - series.bars[i - 1].time != interval)
		{
			gaps += 1;
		}
	}
	char hex[17];
	pa_hex64(pa_hash_bars(&series), hex);
	pa_text o;
	pa_text_init(&o, c->alloc);
	pa_text_u64(&o, series.count);
	pa_text_cstr(&o, " bars x ");
	pa_text_i64(&o, interval);
	pa_text_cstr(&o, "ms, ");
	pa_text_i64(&o, gaps);
	pa_text_cstr(&o, " gaps preserved\nformat ");
	pa_text_cstr(&o, pa_bar_format_name(&series));
	pa_text_cstr(&o, ", calendar ");
	pa_text_cstr(&o, series.market.calendar);
	pa_text_cstr(&o, ", volume ");
	pa_text_cstr(&o, series.market.volume_available ? "available" : "unavailable");
	pa_text_cstr(&o, "\nhash ");
	pa_text_cstr(&o, hex);
	pa_text_cstr(&o, "\nwrote ");
	pa_text_cstr(&o, output);
	pa_text_char(&o, '\n');
	pa_say(&o);
	pa_text_free(&o);
	pa_series_free(&series);
	return 0;
}

/* A kline cannot be split or shared: at 1s each 1m kline became one bar and 59 synthetic copies of its close. Says what
   would work: the whole multiples of the klines' interval either side of the one asked for. */
static void pa_refuse_split(const char* input, int64_t interval, int64_t source)
{
	const int64_t below = interval / source * source;
	char asked[32];
	char unit[32];
	char low[32];
	char high[32];
	pa_duration_text(interval, asked);
	pa_duration_text(source, unit);
	pa_duration_text(below, low);
	pa_duration_text(below + source, high);
	pa_complain("--interval ", asked, " is not a whole multiple of the ");
	pa_complain(unit, " klines in ", input);
	pa_complain(", and a kline cannot be split between bars.\n", "Use --interval ", below > 0 ? low : "");
	pa_complain(below > 0 ? " or " : "", high, ", or any other whole multiple of ");
	pa_complain(unit, ".\n", "");
}

static int32_t pa_bars_binance(pa_cli* c, const char* input, const char* output, const char* symbol, int64_t interval)
{
	pa_names files;
	pa_names_init(&files, c->alloc);
	pa_gather_inputs(input, c->alloc, &files);
	if (files.count == 0)
	{
		pa_complain("no csv files under ", input, "\n");
		pa_names_free(&files);
		return 2;
	}
	/* Classified before any is read, because klines decide the interval. */
	const size_t count = files.count;
	pa_csv_kind* kinds = (pa_csv_kind*)dd_alloc(c->alloc, count * sizeof *kinds);
	int64_t* sources = (int64_t*)dd_alloc(c->alloc, count * sizeof *sources);
	int32_t code = 0;
	size_t source_count = 0;
	if (kinds == NULL || sources == NULL)
	{
		pa_cli_raise(c, "out of memory");
		code = 2;
	}
	for (size_t i = 0; code == 0 && i < count; i += 1)
	{
		const char* file = pa_names_at(&files, i);
		kinds[i] = pa_detect_csv_kind(file, c->alloc);
		if (kinds[i] == PA_CSV_UNKNOWN)
		{
			pa_complain("unrecognised csv layout in ", file, "\n");
			code = 2;
		}
		else if (kinds[i] == PA_CSV_KLINES)
		{
			sources[source_count] = pa_kline_interval_ms(file, c->alloc);
			source_count += 1;
		}
	}
	if (code == 0)
	{
		int64_t native = 0;
		for (size_t i = 0; i < source_count; i += 1)
		{
			native = sources[i] > native ? sources[i] : native;
		}
		if (!pa_cli_has(c, "interval") && native > 0)
		{
			interval = native;
		}
		for (size_t i = 0; code == 0 && i < source_count; i += 1)
		{
			if (sources[i] > 0 && interval % sources[i] != 0)
			{
				pa_refuse_split(input, interval, sources[i]);
				code = 2;
			}
		}
	}
	pa_builder builder;
	pa_builder_init(&builder, interval, c->alloc);
	uint64_t trade_rows = 0;
	uint64_t kline_rows = 0;
	pa_text o;
	pa_text_init(&o, c->alloc);
	for (size_t i = 0; code == 0 && i < count; i += 1)
	{
		const char* file = pa_names_at(&files, i);
		dd_error err = {DD_OK, ""};
		size_t parsed = 0;
		const bool klines = kinds[i] == PA_CSV_KLINES;
		const dd_status st = klines ? pa_load_klines_csv(file, &builder, &parsed, &err)
		                            : pa_load_trades_csv(file, &builder, &parsed, &err);
		if (st != DD_OK)
		{
			pa_print_error(&err);
			code = 2;
			break;
		}
		pa_text_clear(&o);
		pa_text_cstr(&o, "  ");
		pa_text_cstr(&o, pa_filename(file));
		pa_text_cstr(&o, "  ");
		pa_text_u64(&o, parsed);
		pa_text_cstr(&o, klines ? " klines\n" : " trades\n");
		pa_say(&o);
		if (klines)
		{
			kline_rows += parsed;
		}
		else
		{
			trade_rows += parsed;
		}
	}
	pa_series series;
	pa_series_init(&series, c->alloc);
	if (code == 0)
	{
		pa_builder_finish(&builder);
		series.interval_ms = interval;
		pa_cli_copy(c, series.symbol, sizeof series.symbol, "symbol", symbol);
		pa_builder_take(&builder, &series);
		if (c->failed || builder.failed)
		{
			pa_cli_raise(c, "out of memory building bars");
			code = 2;
		}
		else if (series.count == 0)
		{
			pa_err("no bars produced\n");
			code = 2;
		}
	}
	if (code == 0)
	{
		code = pa_write_series(output, &series);
	}
	if (code == 0)
	{
		int64_t quiet = 0;
		for (size_t i = 0; i < series.count; i += 1)
		{
			quiet += series.bars[i].filled != 0 ? 1 : 0;
		}
		char first[PA_TIME_TEXT];
		char last[PA_TIME_TEXT];
		char hex[17];
		pa_format_time_ms(series.bars[0].time, first);
		pa_format_time_ms(series.bars[series.count - 1].time, last);
		pa_hex64(pa_hash_bars(&series), hex);
		pa_text_clear(&o);
		pa_text_char(&o, '\n');
		if (trade_rows > 0 || kline_rows == 0)
		{
			pa_text_u64(&o, trade_rows);
			pa_text_cstr(&o, " trades");
		}
		if (trade_rows > 0 && kline_rows > 0)
		{
			pa_text_cstr(&o, " + ");
		}
		if (kline_rows > 0)
		{
			pa_text_u64(&o, kline_rows);
			pa_text_cstr(&o, " klines");
		}
		pa_text_cstr(&o, " -> ");
		pa_text_u64(&o, series.count);
		pa_text_cstr(&o, " bars x ");
		pa_text_i64(&o, interval);
		pa_text_cstr(&o, "ms (");
		pa_text_i64(&o, quiet);
		pa_text_cstr(&o, " empty)\n");
		pa_text_cstr(&o, first);
		pa_text_cstr(&o, " .. ");
		pa_text_cstr(&o, last);
		pa_text_cstr(&o, "\nhash ");
		pa_text_cstr(&o, hex);
		pa_text_cstr(&o, "\nwrote ");
		pa_text_cstr(&o, output);
		pa_text_char(&o, '\n');
		pa_say(&o);
	}
	pa_text_free(&o);
	pa_series_free(&series);
	pa_builder_free(&builder);
	if (kinds != NULL)
	{
		dd_free(c->alloc, kinds, count * sizeof *kinds);
	}
	if (sources != NULL)
	{
		dd_free(c->alloc, sources, count * sizeof *sources);
	}
	pa_names_free(&files);
	return code;
}

static int32_t pa_command_bars(pa_cli* c)
{
	const char* format = pa_cli_text(c, "format", "binance");
	const bool ohlcv = strcmp(format, "ohlcv") == 0;
	if (strcmp(format, "binance") != 0 && !ohlcv)
	{
		pa_cli_raise(c, "--format must be binance or ohlcv");
	}
	static const char* const required[] = {"in", "out", "symbol", "interval", "calendar", "currency"};
	static const char* const forbidden[] = {"calendar", "currency", "source-name", "price-basis"};
	char text[96];
	if (ohlcv)
	{
		for (size_t i = 0; i < sizeof required / sizeof required[0]; i += 1)
		{
			if (!pa_cli_has(c, required[i]))
			{
				snprintf(text, sizeof text, "--format ohlcv requires --%s", required[i]);
				pa_cli_raise(c, text);
			}
		}
	}
	else
	{
		for (size_t i = 0; i < sizeof forbidden / sizeof forbidden[0]; i += 1)
		{
			if (pa_cli_has(c, forbidden[i]))
			{
				snprintf(text, sizeof text, "--%s requires --format ohlcv", forbidden[i]);
				pa_cli_raise(c, text);
			}
		}
	}
	const char* input = pa_cli_text(c, "in", "data/raw");
	const char* output = pa_cli_text(c, "out", "data/bars/bars.bin");
	const char* symbol = pa_cli_text(c, "symbol", "ETHUSDT");
	const char* interval_text = pa_cli_text(c, "interval", "1s");
	if (c->failed)
	{
		return 2;
	}
	const int64_t interval = pa_parse_duration_ms(dd_string_cstr(interval_text));

	/* Capped at a year, so neither slot arithmetic nor the advice below can overflow. */
	if (interval <= 0 || interval > INT64_C(365) * 86400000)
	{
		pa_complain("bad --interval '", interval_text,
		            "'; expected a whole number and a unit (ms, s, m, h or d) up to 365d, such as 10s, 15m or 1h\n");
		return 2;
	}
	if (!pa_path_exists(input))
	{
		pa_complain("cannot open ", input, "\n");
		return 2;
	}
	/* A bar file that exists is a result, never replaced (pa_write_bars refuses one too). */
	if (pa_path_exists(output))
	{
		char refusal[600];
		snprintf(refusal, sizeof refusal, "refusing to overwrite bar file %s", output);
		pa_cli_raise(c, refusal);
		return 2;
	}
	return ohlcv ? pa_bars_ohlcv(c, input, output, symbol, interval)
	             : pa_bars_binance(c, input, output, symbol, interval);
}

/* ---- walk -------------------------------------------------------------------------------------------------------- */

/* Empty text keeps the default; anything else must be a list of positive widths, so a typo cannot quietly train the
   default 64,64 network. */
static void pa_parse_hidden(pa_cli* c, const char* text, pa_dqn_config* dqn)
{
	const dd_string all = dd_string_cstr(text);
	if (pa_trim(all).len == 0)
	{
		return;
	}
	int32_t sizes[PA_HIDDEN_MAX];
	int32_t count = 0;
	bool bad = false;
	size_t start = 0;
	for (size_t i = 0; i <= all.len && !bad; i += 1)
	{
		if (i < all.len && all.p[i] != ',')
		{
			continue;
		}
		const dd_string digits = pa_trim(dd_string_make(all.p + start, i - start));
		start = i + 1;
		size_t at = 0;
		if (digits.len > 0 && digits.p[0] == '+')
		{
			at = 1;
		}
		int64_t value = 0;
		bad = at == digits.len || count == PA_HIDDEN_MAX;
		for (; at < digits.len && !bad; at += 1)
		{
			const uint8_t ch = digits.p[at];
			bad = ch < '0' || ch > '9';
			value = bad ? value : value * 10 + (ch - '0');
			bad = bad || value > (1 << 20);
		}
		bad = bad || value <= 0;
		if (!bad)
		{
			sizes[count] = (int32_t)value;
			count += 1;
		}
	}
	if (bad)
	{
		char message[600];
		snprintf(message, sizeof message, "bad --hidden '%s'; expected positive widths such as 64,64", text);
		pa_cli_raise(c, message);
		return;
	}
	memcpy(dqn->hidden, sizes, (size_t)count * sizeof sizes[0]);
	dqn->hidden_count = count;
}

/* Seeds are unsigned; -1 would wrap to 18446744073709551615 and still look deliberate. */
static uint64_t pa_seed_from(pa_cli* c)
{
	const int64_t seed = pa_cli_number(c, "seed", 1);
	if (seed < 0)
	{
		pa_cli_raise(c, "--seed must be at least 0");
		return 1;
	}
	return (uint64_t)seed;
}

static void pa_config_from(pa_cli* c, pa_experiment_config* config)
{
	*config = pa_experiment_config_default();
	pa_cli_copy(c, config->bars_path, sizeof config->bars_path, "bars", pa_cli_text(c, "bars", "data/bars/bars.bin"));
	pa_cli_copy(c, config->agent, sizeof config->agent, "agent", pa_cli_text(c, "agent", "dqn"));
	pa_cli_copy(c, config->runs_root, sizeof config->runs_root, "out", pa_cli_text(c, "out", "runs"));

	config->train_bars = pa_cli_whole(c, "train", config->train_bars);
	config->valid_bars = pa_cli_whole(c, "valid", config->valid_bars);
	config->test_bars = pa_cli_whole(c, "test", config->test_bars);
	config->gap_bars = pa_cli_whole(c, "gap", config->gap_bars);
	config->episode_bars = pa_cli_whole(c, "episode", config->episode_bars);
	config->epochs = pa_cli_whole(c, "epochs", config->epochs);
	config->seeds = pa_cli_whole(c, "seeds", config->seeds);
	config->base_seed = pa_seed_from(c);

	config->cost_bps = pa_cli_real(c, "cost-bps", config->cost_bps);
	config->slippage_bps = pa_cli_real(c, "slippage-bps", config->slippage_bps);
	config->cost_activity = pa_cli_real(c, "cost-activity", config->cost_activity);
	config->hold_penalty = pa_cli_real(c, "hold-penalty", config->hold_penalty);

	pa_parse_hidden(c, pa_cli_text(c, "hidden", ""), &config->dqn);
	config->dqn.learning_rate = pa_cli_real(c, "lr", config->dqn.learning_rate);
	config->dqn.lr_decay = pa_cli_real(c, "lr-decay", config->dqn.lr_decay);
	config->dqn.discount = pa_cli_real(c, "gamma", config->dqn.discount);
	config->dqn.epsilon_decay_steps = pa_cli_number(c, "epsilon-decay", config->dqn.epsilon_decay_steps);
	config->dqn.batch_size = pa_cli_whole(c, "batch", config->dqn.batch_size);
	config->dqn.target_sync = pa_cli_whole(c, "target-sync", config->dqn.target_sync);
	config->dqn.switch_margin = pa_cli_real(c, "switch-margin", config->dqn.switch_margin);
	config->dqn.huber_delta = pa_cli_real(c, "huber-delta", config->dqn.huber_delta);

	config->tabular.learning_rate = pa_cli_real(c, "q-lr", config->tabular.learning_rate);
	config->tabular.discount = config->dqn.discount;
	config->tabular.epsilon_decay_steps = config->dqn.epsilon_decay_steps;
}

static int32_t pa_command_walk(pa_cli* c)
{
	pa_experiment_config config;
	pa_config_from(c, &config);
	if (c->failed)
	{
		return 2;
	}
	dd_error err = {DD_OK, ""};
	const int32_t code = pa_run_experiment(&config, c->alloc, &err, NULL);
	if (err.text[0] != '\0')
	{
		pa_print_error(&err);
	}
	return code;
}

static int32_t pa_command_fit(pa_cli* c)
{
	const char* input = pa_cli_text(c, "in", "");
	const char* output = pa_cli_text(c, "out", "");
	const int64_t interval = pa_parse_duration_ms(dd_string_cstr(pa_cli_text(c, "interval", "")));
	const int32_t percent = pa_cli_whole(c, "train-percent", 80);
	const char* fill = pa_cli_text(c, "fill", "next-open");
	const bool next_open = strcmp(fill, "next-open") == 0;
	if (!next_open && strcmp(fill, "same-close") != 0)
	{
		pa_cli_raise(c, "--fill must be next-open or same-close");
	}
	pa_series series;
	pa_series_init(&series, c->alloc);
	pa_csv_metadata(c, &series, pa_cli_text(c, "symbol", ""), interval);
	pa_experiment_config config = pa_experiment_config_default();
	config.base_seed = pa_seed_from(c);
	config.epochs = pa_cli_whole(c, "epochs", 1);
	config.episode_bars = pa_cli_whole(c, "episode", config.episode_bars);
	config.cost_bps = pa_cli_real(c, "cost-bps", config.cost_bps);
	config.slippage_bps = pa_cli_real(c, "slippage-bps", config.slippage_bps);
	pa_parse_hidden(c, pa_cli_text(c, "hidden", "16,16"), &config.dqn);
	config.dqn.replay_capacity = 20000;
	config.dqn.replay_warmup = 512;
	config.dqn.batch_size = pa_cli_whole(c, "batch", 16);
	config.dqn.target_sync = pa_cli_whole(c, "target-sync", 500);
	config.dqn.learning_rate = pa_cli_real(c, "lr", config.dqn.learning_rate);
	config.dqn.switch_margin = pa_cli_real(c, "switch-margin", config.dqn.switch_margin);
	config.dqn.epsilon_decay_steps = pa_cli_number(c, "epsilon-decay", config.dqn.epsilon_decay_steps);
	if (input[0] == 0 || output[0] == 0 || series.symbol[0] == 0 || series.market.calendar[0] == 0 ||
	    series.market.currency[0] == 0 || interval <= 0 || interval > INT64_C(365) * 86400000 || percent < 1 ||
	    percent > 100 || config.epochs < 1 || config.episode_bars < 3)
	{
		pa_cli_raise(c, "fit requires --in, --out, --symbol, --interval, --calendar and --currency; "
		                "--train-percent must be 1-100, --epochs positive and --episode at least 3");
	}
	dd_error err = {0};
	dd_status st = DD_INVALID_ARGUMENT;
	if (!c->failed)
	{
		st = pa_load_ohlcv_csv(input, &series, &err);
	}
	if (st == DD_OK)
	{
		const int32_t train_count = (int32_t)((uint64_t)series.count * (uint64_t)percent / 100);
		st = pa_ensure_parent(output, &err);
		if (st == DD_OK)
		{
			st = pa_model_train(&series, train_count, &config, next_open, output, &err);
		}
		if (st == DD_OK)
		{
			char cutoff[PA_TIME_TEXT];
			pa_format_time_ms(series.bars[train_count - 1].time, cutoff);
			char text[PA_PATH + 160];
			(void)snprintf(text, sizeof text,
			               "Saved %s (%s fills)\nTraining: %d of %zu bars through %s. Reserved: %zu bars.\n", output,
			               fill, train_count, series.count, cutoff, series.count - (size_t)train_count);
			pa_out(text);
		}
	}
	if (err.text[0] != 0)
	{
		pa_print_error(&err);
	}
	pa_series_free(&series);
	return st == DD_OK ? 0 : 2;
}

static int32_t pa_command_simulate(pa_cli* c)
{
	const char* path = pa_cli_text(c, "model", "");
	const char* data = pa_cli_text(c, "data", "");
	const char* baseline = pa_cli_has(c, "baseline") ? pa_cli_text(c, "baseline", "") : NULL;
	const bool all = pa_cli_has(c, "all");
	const bool controls = pa_cli_has(c, "controls");
	if (path[0] == 0 || data[0] == 0 || (all && !pa_cli_blank(c, "all")) || (controls && !pa_cli_blank(c, "controls")))
	{
		pa_cli_raise(c, "simulate requires --model and --data; --all and --controls take no value");
	}
	if (c->failed)
	{
		return 2;
	}
	pa_model model = {0};
	pa_series series;
	pa_series_init(&series, c->alloc);
	pa_trade_log log;
	pa_trade_log_init(&log, c->alloc);
	dd_error err = {0};
	dd_status st = pa_model_load(&model, path, c->alloc, &err);
	const double cost = pa_cli_real(c, "cost-bps", model.cost_bps);
	if (st == DD_OK && !c->failed)
	{
		st = pa_model_load_data(&model, data, &series, &err);
	}
	int32_t first = 0;
	if (st == DD_OK && !c->failed)
	{
		st = pa_model_replay(&model, &series, all, cost, baseline, &log, &first, &err);
	}
	if (st == DD_OK && !c->failed)
	{
		const pa_metrics m = pa_compute_metrics(&log, series.interval_ms);
		char from[PA_TIME_TEXT], to[PA_TIME_TEXT];
		pa_format_time_ms(log.time[0], from);
		pa_format_time_ms(series.bars[(size_t)first + log.count].time, to);
		char text[512];
		(void)snprintf(text, sizeof text,
		               "%s: %s to %s | %zu decisions | %d trades | %.4g bps round trip\n"
		               "Policy: %s | %s fills | %.4g bps one-way slippage\n"
		               "Net %.3f%% | Gross %.3f%% | Drawdown %.3f%% | Buy & hold %.3f%% | Flat 0%%\n",
		               all ? (baseline != NULL ? "All dates (untrained baseline)" : "All dates (may overlap training)")
		                   : "After training cutoff",
		               from, to, log.count, m.trades, cost, baseline != NULL ? baseline : "saved DQN",
		               model.next_open ? "next-open" : "same-close (optimistic)", model.slippage_bps,
		               100.0 * expm1(m.net_return), 100.0 * expm1(m.gross_return), 100.0 * -expm1(-m.max_drawdown),
		               100.0 * expm1(m.market_return - (cost + 2.0 * model.slippage_bps) / 10000.0));
		pa_out(text);
		if (controls)
		{
			double rotated, shuffled;
			st = pa_replay_controls(&log, &series, (size_t)first, &rotated, &shuffled, &err);
			if (st == DD_OK)
			{
				(void)snprintf(text, sizeof text,
				               "Timing controls, median net: rotated %+.3f%% | duration-matched shuffle %+.3f%%\n",
				               100.0 * expm1(rotated), 100.0 * expm1(shuffled));
				pa_out(text);
			}
		}
	}
	if (err.text[0] != 0)
	{
		pa_print_error(&err);
	}
	pa_trade_log_free(&log);
	pa_series_free(&series);
	pa_model_free(&model);
	return st == DD_OK && !c->failed ? 0 : 2;
}

/* ---- download ---------------------------------------------------------------------------------------------------- */

static int32_t pa_command_download(pa_cli* c)
{
	static const char* const allowed[] = {"symbol",        "market",  "kind",         "period",
	                                      "source",        "from",    "to",           "out",
	                                      "fixtures",      "force",   "skip-missing", "max-archive-bytes",
	                                      "max-csv-bytes", "max-rows"};
	const char* unknown = pa_cli_unknown(c, allowed, sizeof allowed / sizeof allowed[0]);
	char text[600];
	if (unknown != NULL)
	{
		snprintf(text, sizeof text, "unsupported download option --%s; checksum bypass is forbidden", unknown);
		pa_cli_raise(c, text);
	}
	/* Switches take no value: `--force false` once forced a replacement anyway. */
	static const char* const switches[] = {"force", "skip-missing"};
	for (size_t i = 0; i < 2; i += 1)
	{
		if (pa_cli_has(c, switches[i]) && !pa_cli_blank(c, switches[i]))
		{
			snprintf(text, sizeof text, "--%s takes no value", switches[i]);
			pa_cli_raise(c, text);
		}
	}
	pa_download_config config = pa_download_config_default();
	config.symbol = pa_cli_text(c, "symbol", config.symbol);
	config.market = pa_cli_text(c, "market", config.market);
	config.kind = pa_cli_text(c, "kind", config.kind);
	config.period = pa_cli_text(c, "period", config.period);
	config.interval = pa_cli_text(c, "source", config.interval);
	config.from = pa_cli_text(c, "from", config.from);
	config.to = pa_cli_text(c, "to", config.to);
	config.output = pa_cli_text(c, "out", "");
	if (pa_cli_blank(c, "fixtures"))
	{
		pa_cli_raise(c, "--fixtures requires a non-empty directory");
	}
	config.fixtures = pa_cli_text(c, "fixtures", "");
	config.force = pa_cli_has(c, "force");
	config.skip_missing = pa_cli_has(c, "skip-missing");
	const int64_t archive_limit = pa_cli_number(c, "max-archive-bytes", (int64_t)config.max_archive_bytes);
	const int64_t csv_limit = pa_cli_number(c, "max-csv-bytes", (int64_t)config.max_csv_bytes);
	if (archive_limit <= 0 || csv_limit <= 0)
	{
		pa_cli_raise(c, "download byte limits must be positive");
	}
	const int64_t row_limit = pa_cli_number(c, "max-rows", (int64_t)config.max_rows);
	if (row_limit <= 0)
	{
		pa_cli_raise(c, "--max-rows must be a positive integer within the supported range");
	}
	if (c->failed)
	{
		return 2;
	}
	config.max_archive_bytes = (size_t)archive_limit;
	config.max_csv_bytes = (size_t)csv_limit;
	config.max_rows = (size_t)row_limit;
	dd_error err = {DD_OK, ""};
	const int32_t code = pa_download_binance(&config, c->alloc, &err);
	if (err.text[0] != '\0')
	{
		pa_print_error(&err);
	}
	return code;
}

/* ---- audit ------------------------------------------------------------------------------------------------------- */

static bool pa_truncate(const pa_series* from, size_t keep, pa_series* to)
{
	to->interval_ms = from->interval_ms;
	memcpy(to->symbol, from->symbol, sizeof to->symbol);
	to->generic = from->generic;
	to->market = from->market;
	bool ok = true;
	for (size_t i = 0; i < keep && ok; i += 1)
	{
		ok = pa_series_push(to, &from->bars[i]) && (!from->generic || pa_series_push_session(to, from->sessions[i]));
	}
	return ok;
}

static int32_t pa_command_audit(pa_cli* c)
{
	const char* path = pa_cli_text(c, "bars", "data/bars/bars.bin");
	if (c->failed)
	{
		return 2;
	}
	pa_series series;
	pa_series_init(&series, c->alloc);
	dd_error err = {DD_OK, ""};
	if (pa_read_bars(path, &series, &err) != DD_OK)
	{
		pa_print_error(&err);
		pa_series_free(&series);
		return 2;
	}
	pa_features full;
	memset(&full, 0, sizeof full);
	if (pa_build_features(&series, &full, &err) != DD_OK)
	{
		pa_cli_raise(c, err.text);
		pa_series_free(&series);
		return 2;
	}
	const int32_t total = (int32_t)series.count;

	/* A causal feature computed over a truncated series must produce exactly the same value at t. Any look-ahead makes
	   the two disagree. */
	int32_t probes[8];
	int32_t probe_count = 0;
	for (int32_t fraction = 1; fraction <= 8; fraction += 1)
	{
		const int32_t t = full.warmup + (total - full.warmup - 1) * fraction / 9;
		if (t > full.warmup && t < total)
		{
			probes[probe_count] = t;
			probe_count += 1;
		}
	}
	if (probe_count == 0)
	{
		pa_err("not enough bars for a causal shift audit\n");
		pa_features_free(&full);
		pa_series_free(&series);
		return 2;
	}
	int64_t failures = 0;
	double worst = 0.0;
	const char* worst_name = NULL;
	int32_t code = 0;
	for (int32_t p = 0; p < probe_count && code == 0; p += 1)
	{
		const int32_t t = probes[p];
		pa_series truncated;
		pa_series_init(&truncated, c->alloc);
		pa_features partial;
		memset(&partial, 0, sizeof partial);
		if (!pa_truncate(&series, (size_t)t + 1, &truncated))
		{
			pa_cli_raise(c, "out of memory truncating the series");
			code = 2;
		}
		else if (pa_build_features(&truncated, &partial, &err) != DD_OK)
		{
			pa_cli_raise(c, err.text);
			code = 2;
		}
		else
		{
			const double* a = pa_features_row(&full, (size_t)t);
			const double* b = pa_features_row(&partial, (size_t)t);
			int32_t bad = 0;
			for (int32_t col = 0; col < full.columns; col += 1)
			{
				const double difference = fabs(a[col] - b[col]);
				if (difference > worst)
				{
					worst = difference;
					worst_name = full.names[col];
				}
				if (!isfinite(a[col]) || !isfinite(b[col]) || difference > 1e-12)
				{
					bad += 1;
				}
			}
			char line[64];
			snprintf(line, sizeof line, "  t=%-8" PRId32 " %s\n", t, bad == 0 ? "ok" : "LOOK-AHEAD");
			pa_out(line);
			failures += bad;
		}
		pa_features_free(&partial);
		pa_series_free(&truncated);
	}
	if (code == 0)
	{
		pa_text o;
		pa_text_init(&o, c->alloc);
		pa_text_cstr(&o, "\n");
		pa_text_i64(&o, probe_count);
		pa_text_cstr(&o, " probes, ");
		pa_text_i64(&o, full.columns);
		pa_text_cstr(&o, " features\nlargest disagreement ");
		pa_text_g(&o, worst);
		if (worst_name != NULL && worst_name[0] != '\0')
		{
			pa_text_cstr(&o, " in ");
			pa_text_cstr(&o, worst_name);
		}
		pa_text_char(&o, '\n');
		pa_say(&o);
		pa_text_free(&o);
		if (failures > 0)
		{
			pa_err("\nSHIFT AUDIT FAILED: a feature reads bars later than its own.\n");
			code = 1;
		}
		else
		{
			pa_out("shift audit passed: every feature at t depends only on bars up to t\n");
		}
	}
	pa_features_free(&full);
	pa_series_free(&series);
	return code;
}

/* ---- list, report ------------------------------------------------------------------------------------------------ */

static bool pa_run_file(const char* root, const char* id, const char* file, char out[PA_PATH])
{
	char run[PA_PATH];
	return pa_join(run, root, id) && pa_join(out, run, file);
}

static int32_t pa_command_list(pa_cli* c)
{
	const char* root = pa_cli_text(c, "root", "runs");
	if (c->failed)
	{
		return 2;
	}
	pa_names runs;
	pa_names_init(&runs, c->alloc);
	pa_list_runs(root, &runs);
	if (runs.count == 0)
	{
		pa_out("no runs under ");
		pa_out(root);
		pa_out("\n");
		pa_names_free(&runs);
		return 0;
	}
	pa_text o;
	pa_text_init(&o, c->alloc);
	for (size_t i = 0; i < runs.count; i += 1)
	{
		const char* id = pa_names_at(&runs, i);
		pa_manifest summary;
		pa_manifest_init(&summary, c->alloc);
		char path[PA_PATH];
		dd_error err;
		if (pa_run_file(root, id, "manifest.txt", path))
		{
			pa_read_manifest(path, &summary, &err);
		}
		pa_text_clear(&o);
		pa_text_cstr(&o, id);
		pa_text_cstr(&o, "  agent=");
		pa_text_cstr(&o, pa_manifest_get(&summary, "agent"));
		pa_text_cstr(&o, "  folds=");
		pa_text_cstr(&o, pa_manifest_get(&summary, "folds"));
		pa_text_cstr(&o, "  cost=");
		pa_text_cstr(&o, pa_manifest_get(&summary, "cost_bps"));
		pa_text_cstr(&o, "bps\n");
		pa_say(&o);
		pa_manifest_free(&summary);
	}
	pa_text_free(&o);
	pa_names_free(&runs);
	return 0;
}

/* Text padded to width bytes, on the left when right is set, as printf's %*s and %-*s pad. */
static void pa_text_pad(pa_text* t, const char* s, size_t width, bool right)
{
	const size_t len = strlen(s);
	if (!right)
	{
		pa_text_cstr(t, s);
	}
	for (size_t i = len; i < width; i += 1)
	{
		pa_text_char(t, ' ');
	}
	if (right)
	{
		pa_text_cstr(t, s);
	}
}

/* Reads the run's manifest, or says why not. */
static bool pa_load_summary(const char* root, const char* id, pa_manifest* summary)
{
	char path[PA_PATH];
	dd_error err = {DD_OK, ""};
	if (!pa_run_file(root, id, "manifest.txt", path))
	{
		pa_fail(&err, DD_INVALID_ARGUMENT, "run path too long");
	}
	else if (pa_read_manifest(path, summary, &err) == DD_OK)
	{
		return true;
	}
	pa_print_error(&err);
	return false;
}

#define PA_REPORT_COLUMNS 7

static int32_t pa_command_report(pa_cli* c)
{
	const char* root = pa_cli_text(c, "root", "runs");
	const char* id = pa_cli_text(c, "run", "");
	if (c->failed)
	{
		return 2;
	}
	if (id[0] == '\0')
	{
		pa_err("report needs --run <id>\n\n");
		return pa_usage(2);
	}
	pa_manifest summary;
	pa_manifest_init(&summary, c->alloc);
	if (!pa_load_summary(root, id, &summary))
	{
		pa_manifest_free(&summary);
		return 2;
	}
	pa_text o;
	pa_text_init(&o, c->alloc);
	pa_text_cstr(&o, id);
	pa_text_cstr(&o, "\n\n");

	/* Every column is as wide as its widest cell, so a long key or variant name cannot push the rest of its row out of
	   line. */
	size_t key_width = 0;
	for (size_t i = 0; i < summary.count; i += 1)
	{
		key_width = summary.p[i].key_len > key_width ? summary.p[i].key_len : key_width;
	}
	for (size_t i = 0; i < summary.count; i += 1)
	{
		pa_text_cstr(&o, "  ");
		pa_text_pad(&o, summary.p[i].key, key_width, false);
		pa_text_char(&o, ' ');
		pa_text_cstr(&o, summary.p[i].value);
		pa_text_char(&o, '\n');
	}
	pa_say(&o);
	pa_text_clear(&o);
	pa_manifest_free(&summary);

	char path[PA_PATH];
	pa_lines lines;
	dd_error err;
	if (!pa_run_file(root, id, "metrics.csv", path) || pa_lines_open(&lines, path, c->alloc, &err) != DD_OK)
	{
		pa_text_cstr(&o, "\nno metrics.csv in ");
		pa_text_cstr(&o, root);
		pa_text_char(&o, '/');
		pa_text_cstr(&o, id);
		pa_text_cstr(&o, "; the run has no results to report\n");
		pa_err(pa_text_c(&o));
		pa_text_free(&o);
		return 2;
	}
	pa_out("\npooled results (fold -1)\n");

	/* variant, seed, cost_bps, net_return, sharpe, max_drawdown, turnover */
	static const size_t picked[PA_REPORT_COLUMNS] = {0, 1, 2, 6, 11, 13, 14};
	static const char* const header[PA_REPORT_COLUMNS] = {"variant", "seed",  "cost",    "net_return",
	                                                      "sharpe",  "maxdd", "turnover"};
	pa_names table;
	pa_names_init(&table, c->alloc);
	for (size_t col = 0; col < PA_REPORT_COLUMNS; col += 1)
	{
		pa_names_add(&table, dd_string_cstr(header[col]));
	}
	char* line = NULL;
	size_t len = 0;
	bool got = false;
	bool first = true;
	while (pa_lines_next(&lines, &line, &len, &got, &err) == DD_OK && got)
	{
		if (first)
		{
			first = false;
			continue;
		}
		size_t starts[16];
		size_t ends[16];
		size_t cells = 0;
		size_t start = 0;
		for (size_t i = 0; i <= len; i += 1)
		{
			if (i == len || line[i] == ',')
			{
				if (cells < 16)
				{
					starts[cells] = start;
					ends[cells] = i;
				}
				cells += 1;
				start = i + 1;
			}
		}
		if (cells < 15 || ends[3] - starts[3] != 2 || memcmp(line + starts[3], "-1", 2) != 0)
		{
			continue;
		}
		for (size_t col = 0; col < PA_REPORT_COLUMNS; col += 1)
		{
			const size_t at = picked[col];
			pa_names_add(&table, dd_string_make((const uint8_t*)line + starts[at], ends[at] - starts[at]));
		}
	}
	pa_lines_close(&lines);

	size_t width[PA_REPORT_COLUMNS] = {0};
	for (size_t i = 0; i < table.count; i += 1)
	{
		const size_t n = strlen(pa_names_at(&table, i));
		const size_t col = i % PA_REPORT_COLUMNS;
		width[col] = n > width[col] ? n : width[col];
	}
	for (size_t row = 0; row < table.count / PA_REPORT_COLUMNS; row += 1)
	{
		pa_text_clear(&o);
		pa_text_cstr(&o, "  ");
		pa_text_pad(&o, pa_names_at(&table, row * PA_REPORT_COLUMNS), width[0], false);
		for (size_t col = 1; col < PA_REPORT_COLUMNS; col += 1)
		{
			pa_text_char(&o, ' ');
			pa_text_pad(&o, pa_names_at(&table, row * PA_REPORT_COLUMNS + col), width[col], true);
		}
		pa_text_char(&o, '\n');
		pa_say(&o);
	}
	pa_names_free(&table);
	pa_text_free(&o);
	return 0;
}

/* ---- verify ------------------------------------------------------------------------------------------------------ */

/* A recorded integer as strtoll reads it, unchecked; fallback when the key is missing. */
static int64_t pa_recorded_integer(const pa_manifest* m, const char* key, int64_t fallback)
{
	const char* value = pa_manifest_get(m, key);
	if (value[0] == '\0')
	{
		return fallback;
	}
	int64_t out = 0;
	pa_strtoll(value, false, &out);
	return out;
}

static double pa_recorded_real(const pa_manifest* m, const char* key, double fallback)
{
	const char* value = pa_manifest_get(m, key);
	double out = fallback;
	if (value[0] != '\0' && !pa_parse_real(dd_string_cstr(value), &out))
	{
		out = fallback;
	}
	return out;
}

static bool pa_differs(const pa_manifest* m, const char* key, const char* expected)
{
	return strcmp(pa_manifest_get(m, key), expected) != 0;
}

/* 0 when the recorded feature, prediction and market contracts hold for series, else 2 after saying which broke. */
static int32_t pa_check_contracts(pa_cli* c, const pa_manifest* summary, const pa_series* series)
{
	if (pa_differs(summary, "evaluation_contract", "disjoint-validation-matched-random-v3"))
	{
		pa_err("evaluation contract mismatch; use the recorded compatible revision; no implicit migration\n");
		return 2;
	}
	/* Only a learner trains on its reward. One recorded before every bar format's reward charged the episode-end
	   liquidation trained on a different reward, so its policy and numbers cannot be reproduced. */
	const char* agent = pa_manifest_get(summary, "agent");
	const bool learner = strcmp(agent, "dqn") == 0 || strcmp(agent, "qtable") == 0;
	if (learner && pa_differs(summary, "reward_costs", "entry-switch-and-terminal"))
	{
		pa_err("reward contract mismatch: this learner was recorded before its training reward charged the episode-end "
		       "liquidation; use the recorded compatible revision; no implicit migration\n");
		return 2;
	}
	if (!series->generic && pa_manifest_get(summary, "feature_profile")[0] == '\0')
	{
		return 0;
	}
	pa_features features;
	memset(&features, 0, sizeof features);
	dd_error err = {DD_OK, ""};
	if (pa_build_features(series, &features, &err) != DD_OK)
	{
		pa_cli_raise(c, err.text);
		return 2;
	}
	pa_text schema;
	pa_text_init(&schema, c->alloc);
	pa_features_schema(&features, &schema);
	char columns[24];
	char warmup[24];
	snprintf(columns, sizeof columns, "%" PRId32, features.columns);
	snprintf(warmup, sizeof warmup, "%" PRId32, features.warmup);
	const bool mismatch = pa_differs(summary, "feature_profile", features.profile) ||
	                      pa_differs(summary, "feature_schema", pa_text_c(&schema)) ||
	                      pa_differs(summary, "feature_columns", columns) ||
	                      pa_differs(summary, "warmup_bars", warmup) ||
	                      pa_differs(summary, "normalisation", "causal-expanding-clamped-v1") ||
	                      pa_differs(summary, "bar_format", pa_bar_format_name(series)) ||
	                      pa_differs(summary, "prediction", "short-flat-long") ||
	                      pa_differs(summary, "decision_time", "bar-close") ||
	                      pa_differs(summary, "horizon", "next-observed-bar") ||
	                      pa_differs(summary, "annualisation",
	                                 series->generic ? "scored-elapsed-time" : "continuous-interval");
	pa_text_free(&schema);
	pa_features_free(&features);
	if (mismatch)
	{
		pa_err("feature or prediction contract mismatch; use the recorded compatible revision\n");
		return 2;
	}
	const pa_market* market = &series->market;
	if (series->generic &&
	    (pa_differs(summary, "source", market->source) || pa_differs(summary, "currency", market->currency) ||
	     pa_differs(summary, "calendar", market->calendar) || pa_differs(summary, "price_basis", market->price_basis) ||
	     pa_differs(summary, "volume_available", market->volume_available ? "1" : "0") ||
	     pa_differs(summary, "flow_available", "0") || pa_differs(summary, "carry_costs", "not-modelled") ||
	     pa_differs(summary, "reward_costs", "entry-switch-and-terminal") ||
	     pa_differs(summary, "exposure_basis", "observed-bars") ||
	     pa_differs(summary, "execution", "decision-close-plus-slippage") ||
	     pa_differs(summary, "shuffled_control", "equal-elapsed-duration") ||
	     pa_differs(summary, "rotated_control", "bar-exposure-and-recorded-cost-matched")))
	{
		pa_err("market metadata mismatch; cannot reproduce the recorded experiment\n");
		return 2;
	}
	return 0;
}

/* Every field the run took from the command line has to come back, or the re-run is a different experiment wearing the
   same name. 0, or 2 after saying why the run cannot be re-run. */
static int32_t pa_recorded_config(pa_cli* c, const pa_manifest* summary, const char* root, pa_experiment_config* config)
{
	*config = pa_experiment_config_default();
	pa_cli_copy(c, config->bars_path, sizeof config->bars_path, "bars", pa_manifest_get(summary, "bars"));
	pa_cli_copy(c, config->agent, sizeof config->agent, "agent", pa_manifest_get(summary, "agent"));
	const bool dqn = strcmp(config->agent, "dqn") == 0;
	if (dqn && pa_differs(summary, "dqn_numerics", PA_DQN_NUMERICS))
	{
		pa_err("DQN numerical version mismatch: legacy runs require crypto-app 0a1bae3; no implicit migration\n");
		return 2;
	}
	/* The manifest key is fixed (see experiment.c). Its value is the pinned revision of libnncpu, whose mlp library
	   the DQN runs on. */
	if (dqn && pa_differs(summary, "libcmlp_revision", PRICE_MLP_REVISION))
	{
		pa_err("mlp library (libnncpu) revision mismatch: use the recorded compatible application/library revision; "
		       "no implicit migration\n");
		return 2;
	}
	if (!pa_join(config->runs_root, root, "verify"))
	{
		pa_cli_raise(c, "--root is too long");
	}
	config->base_seed = (uint64_t)pa_recorded_integer(summary, "base_seed", 1);
	config->seeds = (int32_t)pa_recorded_integer(summary, "seeds", config->seeds);
	config->train_bars = (int32_t)pa_recorded_integer(summary, "train_bars", config->train_bars);
	config->valid_bars = (int32_t)pa_recorded_integer(summary, "valid_bars", config->valid_bars);
	config->test_bars = (int32_t)pa_recorded_integer(summary, "test_bars", config->test_bars);
	config->gap_bars = (int32_t)pa_recorded_integer(summary, "gap_bars", config->gap_bars);
	config->episode_bars = (int32_t)pa_recorded_integer(summary, "episode_bars", config->episode_bars);
	config->epochs = (int32_t)pa_recorded_integer(summary, "epochs", config->epochs);

	config->cost_bps = pa_recorded_real(summary, "cost_bps", config->cost_bps);
	config->slippage_bps = pa_recorded_real(summary, "slippage_bps", config->slippage_bps);
	config->cost_activity = pa_recorded_real(summary, "cost_activity", config->cost_activity);
	config->hold_penalty = pa_recorded_real(summary, "hold_penalty", config->hold_penalty);

	pa_parse_hidden(c, pa_manifest_get(summary, "hidden"), &config->dqn);
	config->dqn.learning_rate = pa_recorded_real(summary, "lr", config->dqn.learning_rate);
	config->dqn.lr_decay = pa_recorded_real(summary, "lr_decay", config->dqn.lr_decay);
	config->dqn.discount = pa_recorded_real(summary, "gamma", config->dqn.discount);
	config->dqn.epsilon_decay_steps = pa_recorded_integer(summary, "epsilon_decay", config->dqn.epsilon_decay_steps);
	config->dqn.batch_size = (int32_t)pa_recorded_integer(summary, "batch", config->dqn.batch_size);
	config->dqn.target_sync = (int32_t)pa_recorded_integer(summary, "target_sync", config->dqn.target_sync);
	config->dqn.switch_margin = pa_recorded_real(summary, "switch_margin", config->dqn.switch_margin);
	config->dqn.huber_delta = pa_recorded_real(summary, "huber_delta", config->dqn.huber_delta);

	config->tabular.learning_rate = pa_recorded_real(summary, "q_lr", config->tabular.learning_rate);
	config->tabular.discount = config->dqn.discount;
	config->tabular.epsilon_decay_steps = config->dqn.epsilon_decay_steps;
	return c->failed ? 2 : 0;
}

/* Completing is not reproducing: the same configuration on the same bars must write the same bytes, or the recorded
   numbers cannot be trusted. */
static int32_t pa_compare_runs(pa_cli* c, const char* recorded_run, const char* rerun, int32_t code)
{
	pa_text o;
	pa_text_init(&o, c->alloc);
	pa_text_cstr(&o, "\ncompared with ");
	pa_text_cstr(&o, recorded_run);
	pa_text_char(&o, '\n');
	static const char* const names[] = {"metrics.csv", "equity.csv", "learning.csv", "policy.csv", "weights.bin"};
	int32_t compared = 0;
	int32_t differing = 0;
	for (size_t i = 0; i < sizeof names / sizeof names[0]; i += 1)
	{
		char recorded[PA_PATH];
		char fresh[PA_PATH];
		if (!pa_join(recorded, recorded_run, names[i]) || !pa_path_exists(recorded))
		{
			continue;
		}
		const bool same = pa_join(fresh, rerun, names[i]) && pa_same_bytes(recorded, fresh, c->alloc);
		compared += 1;
		differing += same ? 0 : 1;
		pa_text_cstr(&o, "  ");
		pa_text_cstr(&o, names[i]);
		pa_text_cstr(&o, same ? "  identical\n" : "  DIFFERS\n");
	}
	pa_say(&o);
	pa_text_clear(&o);
	if (differing > 0)
	{
		pa_text_cstr(&o, "\nNOT REPRODUCED: ");
		pa_text_i64(&o, differing);
		pa_text_cstr(&o, " of ");
		pa_text_i64(&o, compared);
		pa_text_cstr(&o, " recorded artifacts differ; use the recorded compatible revision\n");
		pa_err(pa_text_c(&o));
		pa_text_free(&o);
		return 1;
	}
	pa_text_cstr(&o, "reproduced: ");
	pa_text_i64(&o, compared);
	pa_text_cstr(&o, " recorded artifacts byte-identical\n");
	pa_say(&o);
	pa_text_free(&o);
	return code;
}

static int32_t pa_command_verify(pa_cli* c)
{
	const char* root = pa_cli_text(c, "root", "runs");
	const char* id = pa_cli_text(c, "run", "");
	if (c->failed)
	{
		return 2;
	}
	if (id[0] == '\0')
	{
		pa_err("verify needs --run <id>\n\n");
		return pa_usage(2);
	}
	pa_manifest summary;
	pa_manifest_init(&summary, c->alloc);
	pa_series series;
	pa_series_init(&series, c->alloc);
	int32_t code = pa_load_summary(root, id, &summary) ? 0 : 2;
	dd_error err = {DD_OK, ""};
	if (code == 0 && pa_read_bars(pa_manifest_get(&summary, "bars"), &series, &err) != DD_OK)
	{
		pa_print_error(&err);
		code = 2;
	}
	if (code == 0)
	{
		const char* recorded = pa_manifest_get(&summary, "data_hash");
		char actual[17];
		pa_hex64(pa_hash_bars(&series), actual);
		pa_text o;
		pa_text_init(&o, c->alloc);
		pa_text_cstr(&o, "data_hash recorded ");
		pa_text_cstr(&o, recorded);
		pa_text_cstr(&o, "\ndata_hash actual   ");
		pa_text_cstr(&o, actual);
		pa_text_char(&o, '\n');
		pa_say(&o);
		pa_text_free(&o);
		if (strcmp(recorded, actual) != 0)
		{
			pa_err("\nDATA CHANGED since the run; the result cannot be reproduced.\n");
			code = 1;
		}
	}
	if (code == 0)
	{
		code = pa_check_contracts(c, &summary, &series);
	}
	pa_experiment_config* config = NULL;
	if (code == 0)
	{
		config = (pa_experiment_config*)dd_alloc(c->alloc, sizeof *config);
		if (config == NULL)
		{
			pa_cli_raise(c, "out of memory");
			code = 2;
		}
		else
		{
			code = pa_recorded_config(c, &summary, root, config);
		}
	}
	char recorded_run[PA_PATH];
	char metrics[PA_PATH];
	recorded_run[0] = '\0';
	if (code == 0 && (!pa_join(recorded_run, root, id) || !pa_join(metrics, recorded_run, "metrics.csv") ||
	                  !pa_path_exists(metrics)))
	{
		pa_complain("no metrics.csv in ", recorded_run, "; there is no recorded result to reproduce\n");
		code = 2;
	}
	if (code == 0)
	{
		pa_out("\nre-running ");
		pa_out(config->agent);
		pa_out(" ...\n");
		char rerun[PA_PATH];
		rerun[0] = '\0';
		code = pa_run_experiment(config, c->alloc, &err, rerun);
		if (err.text[0] != '\0')
		{
			pa_print_error(&err);
		}
		if (code != 2)
		{
			code = pa_compare_runs(c, recorded_run, rerun, code);
		}
	}
	if (config != NULL)
	{
		dd_free(c->alloc, config, sizeof *config);
	}
	pa_series_free(&series);
	pa_manifest_free(&summary);
	return code;
}

/* ---- patterns ---------------------------------------------------------------------------------------------------- */

static int32_t pa_command_patterns(pa_cli* c)
{
	pa_patterns_config config = pa_patterns_config_default();
	pa_cli_copy(c, config.bars_path, sizeof config.bars_path, "bars", pa_cli_text(c, "bars", "data/bars/bars.bin"));
	config.bucket_width = pa_cli_real(c, "width", config.bucket_width);
	config.shuffles = pa_cli_whole(c, "shuffles", config.shuffles);
	config.block = pa_cli_whole(c, "block", config.block);
	config.cost_bps = pa_cli_real(c, "cost-bps", config.cost_bps);
	config.seed = pa_seed_from(c);
	if (c->failed)
	{
		return 2;
	}
	if (config.bucket_width <= 0.0)
	{
		pa_err("--width must be positive\n");
		return 2;
	}
	/* The threshold is the 95th percentile of the shuffled maxima: fewer than 20 draws cannot place it, and against a
	   single draw noise survives half the time. */
	if (config.shuffles < 20)
	{
		pa_err("--shuffles must be at least 20 to place a 95% threshold\n");
		return 2;
	}
	if (config.block < 0 || config.cost_bps < 0.0)
	{
		pa_err("--block and --cost-bps must be at least 0 (--block 0 is one day of bars)\n");
		return 2;
	}
	dd_error err = {DD_OK, ""};
	const int32_t code = pa_run_patterns(&config, c->alloc, &err);
	if (err.text[0] != '\0')
	{
		pa_print_error(&err);
	}
	return code;
}

/* ---- main -------------------------------------------------------------------------------------------------------- */

#define PA_KNOWN(c, list) pa_cli_require_known(c, list, sizeof(list) / sizeof((list)[0]))

static int32_t pa_dispatch(pa_cli* c, const char* command)
{
	if (strcmp(command, "bars") == 0)
	{
		static const char* const known[] = {"in",       "out",      "interval",    "symbol",     "format",
		                                    "calendar", "currency", "source-name", "price-basis"};
		PA_KNOWN(c, known);
		return c->failed ? 2 : pa_command_bars(c);
	}
	if (strcmp(command, "download") == 0)
	{
		/* Its own allow-list names the forbidden checksum bypass explicitly. */
		pa_cli_reject_stray(c);
		return c->failed ? 2 : pa_command_download(c);
	}
	if (strcmp(command, "walk") == 0)
	{
		static const char* const known[] = {"bars",         "agent",    "seeds",         "train",
		                                    "test",         "valid",    "gap",           "episode",
		                                    "epochs",       "cost-bps", "slippage-bps",  "cost-activity",
		                                    "hold-penalty", "lr",       "lr-decay",      "switch-margin",
		                                    "hidden",       "gamma",    "epsilon-decay", "batch",
		                                    "target-sync",  "q-lr",     "seed",          "out",
		                                    "huber-delta"};
		PA_KNOWN(c, known);
		return c->failed ? 2 : pa_command_walk(c);
	}
	if (strcmp(command, "fit") == 0)
	{
		static const char* const known[] = {"in",       "out",         "symbol",      "interval",      "calendar",
		                                    "currency", "source-name", "price-basis", "train-percent", "seed",
		                                    "epochs",   "episode",     "cost-bps",    "slippage-bps",  "hidden",
		                                    "batch",    "target-sync", "lr",          "switch-margin", "epsilon-decay",
		                                    "fill"};
		PA_KNOWN(c, known);
		return c->failed ? 2 : pa_command_fit(c);
	}
	if (strcmp(command, "simulate") == 0)
	{
		static const char* const known[] = {"model", "data", "all", "cost-bps", "baseline", "controls"};
		PA_KNOWN(c, known);
		return c->failed ? 2 : pa_command_simulate(c);
	}
	if (strcmp(command, "audit") == 0)
	{
		static const char* const known[] = {"bars"};
		PA_KNOWN(c, known);
		return c->failed ? 2 : pa_command_audit(c);
	}
	if (strcmp(command, "patterns") == 0)
	{
		static const char* const known[] = {"bars", "width", "shuffles", "block", "cost-bps", "seed"};
		PA_KNOWN(c, known);
		return c->failed ? 2 : pa_command_patterns(c);
	}
	if (strcmp(command, "list") == 0)
	{
		static const char* const known[] = {"root"};
		PA_KNOWN(c, known);
		return c->failed ? 2 : pa_command_list(c);
	}
	if (strcmp(command, "report") == 0 || strcmp(command, "verify") == 0)
	{
		static const char* const known[] = {"run", "root"};
		PA_KNOWN(c, known);
		if (c->failed)
		{
			return 2;
		}
		return command[0] == 'r' ? pa_command_report(c) : pa_command_verify(c);
	}
	pa_complain("unknown command '", command, "'\n\n");
	return pa_usage(2);
}

static int32_t pa_cli_main(int32_t argc, const char* const* argv, const dd_allocator* alloc)
{
	if (argc < 2)
	{
		return pa_usage(2);
	}
	const char* command = argv[1];
	if (strcmp(command, "help") == 0 || strcmp(command, "--help") == 0 || strcmp(command, "-h") == 0)
	{
		return pa_usage(0);
	}
	pa_cli c;
	memset(&c, 0, sizeof c);
	c.alloc = alloc;
	const size_t slots = (size_t)argc;
	c.keys = (const char**)dd_alloc(alloc, slots * sizeof *c.keys);
	c.values = (const char**)dd_alloc(alloc, slots * sizeof *c.values);
	int32_t code = 2;
	if (c.keys == NULL || c.values == NULL)
	{
		pa_cli_raise(&c, "out of memory");
	}
	else
	{
		pa_cli_parse(&c, argc, argv);
		code = pa_dispatch(&c, command);
	}
	if (c.failed)
	{
		pa_complain("error: ", c.error, "\n");
		code = 2;
	}
	if (c.keys != NULL)
	{
		dd_free(alloc, c.keys, slots * sizeof *c.keys);
	}
	if (c.values != NULL)
	{
		dd_free(alloc, c.values, slots * sizeof *c.values);
	}
	return code;
}

int main(int argc, char** argv)
{
	const dd_allocator* alloc = sys_heap_allocator();
	dd_arena arena;
	dd_arena_init_growable(&arena, alloc, 0);
	/* The system's own arguments, UTF-8 whatever the code page; the C runtime's when it has none to give. */
	dd_view_string args;
	const char** list = NULL;
	int32_t count = 0;
	if (sys_command_line(&arena, &args) == DD_OK && args.len > 0 && args.len < (size_t)INT32_MAX)
	{
		list = (const char**)dd_arena_array(&arena, args.len, sizeof *list, 8);
		for (size_t i = 0; list != NULL && i < args.len; i += 1)
		{
			char* copy = (char*)dd_arena_alloc(&arena, args.p[i].len + 1, 1);
			if (copy == NULL)
			{
				list = NULL;
				break;
			}
			if (args.p[i].len > 0)
			{
				memcpy(copy, args.p[i].p, args.p[i].len);
			}
			copy[args.p[i].len] = '\0';
			list[i] = copy;
		}
		count = (int32_t)args.len;
	}
	int32_t code = 0;
	if (list != NULL)
	{
		code = pa_cli_main(count, list, alloc);
	}
	else
	{
		code = pa_cli_main((int32_t)argc, (const char* const*)argv, alloc);
	}
	dd_arena_free(&arena);
	return (int)code;
}
