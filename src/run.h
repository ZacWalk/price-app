/* run.h - one experiment writes one directory of plain text plus the policy weights. Text first, so results stay
 * diffable and readable without this program. */

#ifndef PA_RUN_H
#define PA_RUN_H

#include "common.h"
#include "bars.h"
#include "metrics.h"

typedef struct pa_manifest_entry
{
	char* key;
	size_t key_len;
	char* value;
	size_t value_len;
} pa_manifest_entry;

/* Keys and values in the order first set. */
typedef struct pa_manifest
{
	pa_manifest_entry* p;
	size_t count;
	size_t cap;
	bool failed;
	const dd_allocator* alloc;
} pa_manifest;

void pa_manifest_init(pa_manifest* m, const dd_allocator* alloc);
void pa_manifest_free(pa_manifest* m);
/* Replaces the value of a key already set, keeping its place. */
void pa_manifest_set(pa_manifest* m, const char* key, const char* value);
void pa_manifest_set_i64(pa_manifest* m, const char* key, int64_t value);
/* Round-trip-safe binary64 precision. */
void pa_manifest_set_real(pa_manifest* m, const char* key, double value);
/* The value of key, or "" when it is not set. */
const char* pa_manifest_get(const pa_manifest* m, const char* key);

/* Reads key=value lines, each side trimmed; lines without '=' are skipped. */
dd_status pa_read_manifest(const char* path, pa_manifest* m, dd_error* err);

/* Validates the run's data hash and all equity rows against series. Output arrays have series->count entries;
   absent bars are NaN / -2. Outputs are unspecified on failure and must not be displayed. */
dd_status pa_read_run_equity(const char* directory, const pa_series* series, double* equity, int8_t* position,
                             dd_error* err);

typedef struct pa_run_writer
{
	char directory[PA_PATH];
	pa_manifest manifest;
	bool metrics_started;
	bool learning_started;
	/* Set once any artifact write has failed. Appends are not checked one by one, so this is what keeps a truncated
	   metrics.csv from reporting success. */
	bool failed;
	const dd_allocator* alloc;
} pa_run_writer;

void pa_run_writer_init(pa_run_writer* w, const dd_allocator* alloc);
void pa_run_writer_free(pa_run_writer* w);
/* Creates root/id, refusing one that exists. */
dd_status pa_run_writer_open(pa_run_writer* w, const char* root, const char* id, dd_error* err);
/* directory/file in out; false when it does not fit. */
bool pa_run_writer_path(const pa_run_writer* w, const char* file, char out[PA_PATH]);
bool pa_run_writer_write_manifest(pa_run_writer* w);
bool pa_run_writer_write_equity(pa_run_writer* w, const pa_trade_log* log);
bool pa_run_writer_write_metrics_header(pa_run_writer* w);
bool pa_run_writer_append_metrics(pa_run_writer* w, const char* variant, int32_t seed, double cost_bps, int32_t fold,
                                  const pa_metrics* m);
bool pa_run_writer_append_learning(pa_run_writer* w, int32_t episode, double mean_reward, double epsilon, double loss);

static inline bool pa_run_writer_ok(const pa_run_writer* w)
{
	return !w->failed;
}

/* The runs under root, sorted: each a folder holding manifest.txt. */
void pa_list_runs(const char* root, pa_names* out);

/* agent-YYYY-MM-DD-hhmmss-mN-sSEED. */
void pa_make_run_id(const char* agent, uint64_t seed, char out[PA_PATH]);

/* Creates path and its parents; an existing file is not a directory. */
dd_status pa_ensure_directory(const char* path, dd_error* err);

#endif
