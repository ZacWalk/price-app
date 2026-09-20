/* run.c - the run directory: its manifest, equity curve, metrics and learning curve. */

#include "run.h"

#include "publication.h"

#include <inttypes.h>
#include <stdio.h>

#include <libdesktop/sys.h>

/* ---- The manifest ------------------------------------------------------------------------------------------------ */

void pa_manifest_init(pa_manifest* m, const dd_allocator* alloc)
{
	memset(m, 0, sizeof *m);
	m->alloc = alloc;
}

static char* pa_manifest_copy(pa_manifest* m, dd_string s)
{
	char* p = (char*)dd_alloc(m->alloc, s.len + 1);
	if (p == NULL)
	{
		m->failed = true;
		return NULL;
	}
	if (s.len != 0)
	{
		memcpy(p, s.p, s.len);
	}
	p[s.len] = '\0';
	return p;
}

void pa_manifest_free(pa_manifest* m)
{
	for (size_t i = 0; i < m->count; i += 1)
	{
		dd_free(m->alloc, m->p[i].key, m->p[i].key_len + 1);
		dd_free(m->alloc, m->p[i].value, m->p[i].value_len + 1);
	}
	if (m->p != NULL)
	{
		dd_free(m->alloc, m->p, m->cap * sizeof(pa_manifest_entry));
	}
	pa_manifest_init(m, m->alloc);
}

static void pa_manifest_put(pa_manifest* m, dd_string key, dd_string value)
{
	char* v = pa_manifest_copy(m, value);
	if (v == NULL)
	{
		return;
	}
	for (size_t i = 0; i < m->count; i += 1)
	{
		if (m->p[i].key_len == key.len && memcmp(m->p[i].key, key.p, key.len) == 0)
		{
			dd_free(m->alloc, m->p[i].value, m->p[i].value_len + 1);
			m->p[i].value = v;
			m->p[i].value_len = value.len;
			return;
		}
	}
	void* p = m->p;
	char* k = pa_manifest_copy(m, key);
	if (k == NULL || !pa_reserve(m->alloc, &p, &m->cap, m->count + 1, sizeof(pa_manifest_entry)))
	{
		if (k != NULL)
		{
			dd_free(m->alloc, k, key.len + 1);
		}
		dd_free(m->alloc, v, value.len + 1);
		m->failed = true;
		return;
	}
	m->p = (pa_manifest_entry*)p;
	const pa_manifest_entry e = {k, key.len, v, value.len};
	m->p[m->count] = e;
	m->count += 1;
}

void pa_manifest_set(pa_manifest* m, const char* key, const char* value)
{
	pa_manifest_put(m, dd_string_cstr(key), dd_string_cstr(value));
}

void pa_manifest_set_i64(pa_manifest* m, const char* key, int64_t value)
{
	char buf[32];
	snprintf(buf, sizeof buf, "%" PRId64, value);
	pa_manifest_set(m, key, buf);
}

void pa_manifest_set_real(pa_manifest* m, const char* key, double value)
{
	char buf[64];
	snprintf(buf, sizeof buf, "%.17g", value);
	pa_manifest_set(m, key, buf);
}

const char* pa_manifest_get(const pa_manifest* m, const char* key)
{
	for (size_t i = 0; i < m->count; i += 1)
	{
		if (strcmp(m->p[i].key, key) == 0)
		{
			return m->p[i].value;
		}
	}
	return "";
}

dd_status pa_read_manifest(const char* path, pa_manifest* m, dd_error* err)
{
	pa_lines r;
	dd_status st = pa_lines_open(&r, path, m->alloc, err);
	if (st != DD_OK)
	{
		char text[sizeof err->text];
		snprintf(text, sizeof text, "cannot open %s", path);
		return pa_fail(err, st, text);
	}
	for (;;)
	{
		char* line = NULL;
		size_t len = 0;
		bool got = false;
		st = pa_lines_next(&r, &line, &len, &got, err);
		if (st != DD_OK || !got)
		{
			break;
		}
		const char* eq = memchr(line, '=', len);
		if (eq == NULL)
		{
			continue;
		}
		const size_t at = (size_t)(eq - line);
		const dd_string key = pa_trim((dd_string){(const uint8_t*)line, at});
		const dd_string value = pa_trim((dd_string){(const uint8_t*)eq + 1, len - at - 1});
		/* The writer keeps one entry per key, so a repeated key is a damaged or edited manifest, and reading either
		   value would replay against an ambiguous record (a second data_hash, say). */
		bool repeated = false;
		for (size_t i = 0; i < m->count && !repeated; i += 1)
		{
			repeated = m->p[i].key_len == key.len && memcmp(m->p[i].key, key.p, key.len) == 0;
		}
		if (repeated)
		{
			char text[sizeof err->text];
			snprintf(text, sizeof text, "%s repeats the key %.*s", path, (int)(key.len < 64 ? key.len : 64),
			         (const char*)key.p);
			st = pa_fail(err, DD_MALFORMED, text);
			break;
		}
		void* p = m->p;
		char* k = pa_manifest_copy(m, key);
		char* v = pa_manifest_copy(m, value);
		if (k == NULL || v == NULL || !pa_reserve(m->alloc, &p, &m->cap, m->count + 1, sizeof(pa_manifest_entry)))
		{
			if (k != NULL)
			{
				dd_free(m->alloc, k, key.len + 1);
			}
			if (v != NULL)
			{
				dd_free(m->alloc, v, value.len + 1);
			}
			st = pa_fail(err, DD_NO_MEMORY, "out of memory reading a manifest");
			break;
		}
		m->p = (pa_manifest_entry*)p;
		const pa_manifest_entry e = {k, key.len, v, value.len};
		m->p[m->count] = e;
		m->count += 1;
	}
	pa_lines_close(&r);
	return st;
}

static dd_status pa_equity_rows(pa_lines* lines, const pa_series* series, double* equity, int8_t* position,
                                dd_error* err)
{
	size_t row = 0;
	int64_t previous_time = -1;
	for (;;)
	{
		char* line = NULL;
		size_t len = 0;
		bool got = false;
		dd_status st = pa_lines_next(lines, &line, &len, &got, err);
		if (st != DD_OK)
		{
			return st;
		}
		if (!got)
		{
			return row > 1 ? DD_OK : pa_fail(err, DD_MALFORMED, "equity.csv has no run rows");
		}
		row += 1;
		const dd_string text = pa_trim(dd_string_make((const uint8_t*)line, len));
		if (row == 1)
		{
			if (!pa_eq(text, "time,price,position,gross,cost,equity"))
			{
				return pa_fail(err, DD_MALFORMED, "invalid equity.csv header");
			}
			continue;
		}
		dd_string cells[6];
		size_t count = 0;
		int64_t time = 0;
		int64_t side = 0;
		double price = 0.0;
		double gross = 0.0;
		double cost = 0.0;
		double value = 0.0;
		if (!pa_split_cells(text, ',', cells, 6, &count) || count != 6 || !pa_parse_i64(cells[0], &time) || time < 0 ||
		    !pa_parse_i64(cells[2], &side) || side < -1 || side > 1 || !pa_parse_real(cells[1], &price) ||
		    !isfinite(price) || price <= 0.0 || !pa_parse_real(cells[3], &gross) || !isfinite(gross) ||
		    !pa_parse_real(cells[4], &cost) || !isfinite(cost) || cost < 0.0 || !pa_parse_real(cells[5], &value) ||
		    !isfinite(value))
		{
			char message[128];
			snprintf(message, sizeof message, "invalid equity.csv row %zu", row);
			return pa_fail(err, DD_MALFORMED, message);
		}
		const size_t index = pa_bar_index_at_time(series, time);
		if (time <= previous_time || index == series->count)
		{
			return pa_fail(err, DD_MALFORMED, "equity.csv timestamps must increase and match the loaded bars");
		}
		equity[index] = value;
		position[index] = (int8_t)side;
		previous_time = time;
	}
}

dd_status pa_read_run_equity(const char* directory, const pa_series* series, double* equity, int8_t* position,
                             dd_error* err)
{
	char path[PA_PATH];
	if (!pa_join(path, directory, "manifest.txt"))
	{
		return pa_fail(err, DD_TOO_LARGE, "run path is too long");
	}
	pa_manifest manifest;
	pa_manifest_init(&manifest, series->alloc);
	dd_status st = pa_read_manifest(path, &manifest, err);
	if (st == DD_OK)
	{
		char hash[17];
		pa_hex64(pa_hash_bars(series), hash);
		if (strcmp(pa_manifest_get(&manifest, "data_hash"), hash) != 0)
		{
			st = pa_fail(err, DD_CHANGED, "run data hash does not match the loaded bars");
		}
	}
	pa_manifest_free(&manifest);
	if (st != DD_OK)
	{
		return st;
	}
	if (!pa_join(path, directory, "equity.csv"))
	{
		return pa_fail(err, DD_TOO_LARGE, "run path is too long");
	}
	pa_lines lines;
	st = pa_lines_open(&lines, path, series->alloc, err);
	if (st != DD_OK)
	{
		return st;
	}
	for (size_t i = 0; i < series->count; i += 1)
	{
		equity[i] = NAN;
		position[i] = -2;
	}
	st = pa_equity_rows(&lines, series, equity, position, err);
	pa_lines_close(&lines);
	return st;
}

/* ---- The writer -------------------------------------------------------------------------------------------------- */

void pa_run_writer_init(pa_run_writer* w, const dd_allocator* alloc)
{
	memset(w, 0, sizeof *w);
	w->alloc = alloc;
	pa_manifest_init(&w->manifest, alloc);
}

void pa_run_writer_free(pa_run_writer* w)
{
	pa_manifest_free(&w->manifest);
}

dd_status pa_ensure_directory(const char* path, dd_error* err)
{
	const dd_status st = pa_create_directories(path, err);
	/* An existing file is not a directory: `walk --out file.txt` once reported "refusing to overwrite run directory
	   file.txt/<id>". */
	if (st != DD_OK && !pa_is_directory(path))
	{
		char text[PA_PATH + 512];
		snprintf(text, sizeof text, "cannot create %s: %s", path, err->text);
		return pa_fail(err, st, text);
	}
	return DD_OK;
}

dd_status pa_run_writer_open(pa_run_writer* w, const char* root, const char* id, dd_error* err)
{
	if (!pa_join(w->directory, root, id))
	{
		return pa_fail(err, DD_LIMIT, "run directory path too long");
	}
	dd_status st = pa_ensure_directory(root, err);
	if (st != DD_OK)
	{
		return st;
	}
	st = sys_dir_create(dd_string_cstr(w->directory), err);
	if (st != DD_OK)
	{
		char text[PA_PATH + 512];
		snprintf(text, sizeof text, "refusing to overwrite run directory %s: %s", w->directory, err->text);
		return pa_fail(err, st, text);
	}
	return DD_OK;
}

bool pa_run_writer_path(const pa_run_writer* w, const char* file, char out[PA_PATH])
{
	return pa_join(out, w->directory, file);
}

static bool pa_run_writer_track(pa_run_writer* w, bool written)
{
	if (!written)
	{
		w->failed = true;
	}
	return written;
}

/* Writes or appends the text as the file in the run directory, and frees it. */
static bool pa_run_writer_emit(pa_run_writer* w, const char* file, pa_text* t, bool append)
{
	char path[PA_PATH];
	bool ok = !t->failed && pa_run_writer_path(w, file, path);
	if (ok)
	{
		dd_error e;
		const dd_view_u8 bytes = pa_bytes(t->p, t->len);
		ok = (append ? pa_append_file(path, bytes, &e) : pa_write_file(path, bytes, &e)) == DD_OK;
	}
	pa_text_free(t);
	return pa_run_writer_track(w, ok);
}

/* list, report and verify take a run as complete by its manifest, so the manifest is published whole, once, and last: the
   experiment writes it only after everything else the run holds is written and checked. */
bool pa_run_writer_write_manifest(pa_run_writer* w)
{
	pa_text t;
	pa_text_init(&t, w->alloc);
	if (w->manifest.failed)
	{
		t.failed = true;
	}
	for (size_t i = 0; i < w->manifest.count; i += 1)
	{
		pa_text_cstr(&t, w->manifest.p[i].key);
		pa_text_char(&t, '=');
		pa_text_cstr(&t, w->manifest.p[i].value);
		pa_text_char(&t, '\n');
	}
	char path[PA_PATH];
	dd_error e = {DD_OK, {0}};
	const bool ok = !t.failed && pa_run_writer_path(w, "manifest.txt", path) &&
	                pa_publish_new(path, pa_bytes(t.p, t.len), &e) == DD_OK;
	pa_text_free(&t);
	return pa_run_writer_track(w, ok);
}

bool pa_run_writer_write_equity(pa_run_writer* w, const pa_trade_log* log)
{
	pa_text t;
	pa_text_init(&t, w->alloc);
	if (log->failed)
	{
		t.failed = true;
	}
	pa_text_cstr(&t, "time,price,position,gross,cost,equity\n");
	for (size_t i = 0; i < log->count; i += 1)
	{
		char buf[192];
		if (log->elapsed_ms[i] > 0)
		{
			snprintf(buf, sizeof buf, "%" PRId64 ",%.17g,%" PRId32 ",%.10f,%.10f,%.10f\n", log->time[i], log->price[i],
			         log->position[i], log->gross[i], log->cost[i], log->equity[i]);
		}
		else
		{
			snprintf(buf, sizeof buf, "%" PRId64 ",%.8f,%" PRId32 ",%.10f,%.10f,%.10f\n", log->time[i], log->price[i],
			         log->position[i], log->gross[i], log->cost[i], log->equity[i]);
		}
		pa_text_cstr(&t, buf);
	}
	return pa_run_writer_emit(w, "equity.csv", &t, false);
}

bool pa_run_writer_write_metrics_header(pa_run_writer* w)
{
	pa_text t;
	pa_text_init(&t, w->alloc);
	pa_text_cstr(&t, "variant,seed,cost_bps,fold,");
	pa_text_cstr(&t, pa_metrics_header());
	pa_text_char(&t, '\n');
	w->metrics_started = true;
	return pa_run_writer_emit(w, "metrics.csv", &t, false);
}

bool pa_run_writer_append_metrics(pa_run_writer* w, const char* variant, int32_t seed, double cost_bps, int32_t fold,
                                  const pa_metrics* m)
{
	if (!w->metrics_started && !pa_run_writer_write_metrics_header(w))
	{
		return false;
	}
	pa_text t;
	pa_text_init(&t, w->alloc);
	char prefix[160];
	snprintf(prefix, sizeof prefix, "%s,%" PRId32 ",%.2f,%" PRId32 ",", variant, seed, cost_bps, fold);
	pa_text_cstr(&t, prefix);
	pa_metrics_row(m, &t);
	pa_text_char(&t, '\n');
	return pa_run_writer_emit(w, "metrics.csv", &t, true);
}

bool pa_run_writer_append_learning(pa_run_writer* w, int32_t episode, double mean_reward, double epsilon, double loss)
{
	const bool first = !w->learning_started;
	pa_text t;
	pa_text_init(&t, w->alloc);
	if (first)
	{
		pa_text_cstr(&t, "episode,mean_reward,epsilon,loss\n");
		w->learning_started = true;
	}
	char buf[128];
	snprintf(buf, sizeof buf, "%" PRId32 ",%.10f,%.6f,%.10f\n", episode, mean_reward, epsilon, loss);
	pa_text_cstr(&t, buf);
	return pa_run_writer_emit(w, "learning.csv", &t, !first);
}

/* ---- Listing and naming runs ------------------------------------------------------------------------------------- */

void pa_list_runs(const char* root, pa_names* out)
{
	pa_names folders;
	pa_names_init(&folders, out->text.alloc);
	pa_list_entries(root, true, &folders);
	for (size_t i = 0; i < folders.count; i += 1)
	{
		char dir[PA_PATH];
		char manifest[PA_PATH];
		if (pa_join(dir, root, pa_names_at(&folders, i)) && pa_join(manifest, dir, "manifest.txt") &&
		    pa_path_exists(manifest))
		{
			pa_names_add(out, dd_string_cstr(pa_names_at(&folders, i)));
		}
	}
	pa_names_free(&folders);
	pa_names_sort(out);
}

void pa_make_run_id(const char* agent, uint64_t seed, char out[PA_PATH])
{
	const int64_t ms = pa_now_ms();
	char when[PA_TIME_TEXT];
	pa_format_time_ms(ms, when);
	char stamp[PA_TIME_TEXT];
	size_t n = 0;
	for (size_t i = 0; when[i] != '\0'; i += 1)
	{
		if (when[i] != ':')
		{
			stamp[n] = when[i] == ' ' ? '-' : when[i];
			n += 1;
		}
	}
	stamp[n] = '\0';
	snprintf(out, PA_PATH, "%.128s-%s-m%" PRId64 "-s%" PRIu64, agent, stamp, ms % 1000, seed);
}
