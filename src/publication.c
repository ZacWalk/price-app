/* publication.c - publishing a verified download on sys, around the fenced reservation. */

#include "publication.h"

#include <stdio.h>

#include <libdesktop/sys.h>

/* "operation: what the system said", replacing err's text. */
static dd_status pa_failed(dd_error* err, dd_status status, const char* operation)
{
	char text[512];
	snprintf(text, sizeof text, "%s: %s", operation, err->text);
	return pa_fail(err, status != DD_OK ? status : DD_IO, text);
}

static dd_status pa_notify(pa_publication_observer observer, void* context, pa_publication_phase phase, dd_error* err)
{
	return observer != NULL ? observer(context, phase, err) : DD_OK;
}

/* The entry at path, itself and not what a link reaches: false when there is none. */
static dd_status pa_occupied(const char* path, bool* occupied, sys_kind* kind, dd_error* err)
{
	sys_file_info info;
	const dd_status st = sys_path_info(dd_string_cstr(path), &info, err);
	*occupied = st == DD_OK;
	*kind = st == DD_OK ? info.kind : SYS_KIND_OTHER;
	return st == DD_OK || st == DD_NOT_FOUND ? DD_OK : st;
}

static dd_status pa_stage(const char* stage, dd_view_u8 bytes, dd_error* err)
{
	sys_open_mode mode;
	memset(&mode, 0, sizeof mode);
	mode.access = SYS_ACCESS_READ | SYS_ACCESS_WRITE;
	mode.disposition = SYS_CREATE_NEW;
	mode.share = 0;
	sys_file file;
	memset(&file, 0, sizeof file);
	dd_status st = sys_file_open(dd_string_cstr(stage), mode, &file, err);
	if (st != DD_OK)
	{
		return pa_failed(err, st, "exclusive stage creation failed");
	}
	sys_file_info info;
	st = sys_file_get_info(&file, &info, err);
	if (st == DD_OK && info.kind != SYS_KIND_FILE)
	{
		st = pa_fail(err, DD_REFUSED, "publication files must be regular files, not links");
	}
	else if (st != DD_OK)
	{
		st = pa_fail(err, st, "publication files must be regular files, not links");
	}
	size_t offset = 0;
	while (st == DD_OK && offset < bytes.len)
	{
		size_t done = 0;
		st = sys_file_write_at(&file, (uint64_t)offset, dd_view_u8_make(bytes.p + offset, bytes.len - offset), &done,
		                       err);
		if (st != DD_OK)
		{
			st = pa_failed(err, st, "stage write failed");
		}
		else if (done == 0)
		{
			st = pa_fail(err, DD_IO, "stage write made no progress");
		}
		offset += done;
	}
	if (st == DD_OK)
	{
		st = sys_file_flush(&file, err);
		if (st != DD_OK)
		{
			st = pa_failed(err, st, "stage flush failed");
		}
	}
	sys_file_close(&file);
	return st;
}

static dd_status pa_publish_reserved(const char* path, const char* stage, const char* previous, dd_view_u8 bytes,
                                     bool force, pa_publication_observer observer, void* context, dd_error* err)
{
	dd_status st = pa_notify(observer, context, PA_PUBLICATION_RESERVED, err);
	bool replacing = false;
	sys_kind kind = SYS_KIND_OTHER;
	if (st == DD_OK)
	{
		st = pa_occupied(path, &replacing, &kind, err);
	}
	if (st != DD_OK)
	{
		return st;
	}
	if (replacing && !force)
	{
		return pa_fail(err, DD_EXISTS, "output appeared during download; refusing to replace it");
	}
	if (replacing && kind != SYS_KIND_FILE)
	{
		return pa_fail(err, DD_REFUSED, "refusing to replace a non-regular destination");
	}
	bool kept = false;
	sys_kind previous_kind = SYS_KIND_OTHER;
	st = pa_occupied(previous, &kept, &previous_kind, err);
	if (st != DD_OK)
	{
		return st;
	}
	if (kept)
	{
		return pa_fail(err, DD_EXISTS, "preserving existing .previous file; inspect it before retrying");
	}
	st = pa_stage(stage, bytes, err);
	if (st == DD_OK)
	{
		st = pa_notify(observer, context, PA_PUBLICATION_STAGED, err);
	}
	if (st == DD_OK && replacing)
	{
		/* A rename never replaces a name that is taken, so a file that appeared at .previous is never lost. */
		st = sys_path_rename(dd_string_cstr(path), dd_string_cstr(previous), err);
		if (st != DD_OK)
		{
			st = pa_failed(err, st, "no-replace publication move failed");
		}
	}
	if (st == DD_OK)
	{
		st = pa_notify(observer, context, PA_PUBLICATION_BACKED_UP, err);
	}
	if (st != DD_OK)
	{
		return st;
	}
	st = sys_path_rename(dd_string_cstr(stage), dd_string_cstr(path), err);
	if (st != DD_OK)
	{
		char text[PA_PATH * 2 + 512];
		if (replacing)
		{
			snprintf(text, sizeof text,
			         "no-replace publication move failed: %s; staged data retained at %s; "
			         "original retained at %s",
			         err->text, stage, previous);
		}
		else
		{
			snprintf(text, sizeof text, "no-replace publication move failed: %s; staged data retained at %s", err->text,
			         stage);
		}
		return pa_fail(err, st, text);
	}
	return DD_OK;
}

dd_status pa_publish_download(const char* destination, dd_view_u8 bytes, bool force, pa_publication_observer observer,
                              void* context, dd_error* err)
{
	if (bytes.p == NULL && bytes.len != 0)
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "null publication data");
	}
	const size_t n = strlen(destination);
	size_t cut = n;
	while (cut > 0 && destination[cut - 1] != '/' && destination[cut - 1] != '\\')
	{
		cut -= 1;
	}
	char parent[PA_PATH];
	if (cut == 0)
	{
		snprintf(parent, sizeof parent, "%s", ".");
	}
	else if (!pa_copy(parent, sizeof parent, dd_string_make((const uint8_t*)destination, cut)))
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "publication path too long");
	}
	char resolved[PA_PATH];
	dd_string folder;
	dd_status st = sys_path_canonical(dd_string_cstr(parent), (dd_slice_u8){(uint8_t*)resolved, sizeof resolved},
	                                  &folder, err);
	if (st != DD_OK)
	{
		return pa_failed(err, st, "cannot resolve the publication folder");
	}
	char path[PA_PATH];
	char stage[PA_PATH];
	char previous[PA_PATH];
	char lock[PA_PATH];
	if (!pa_join(path, resolved, destination + cut) || snprintf(stage, sizeof stage, "%s.part", path) >= PA_PATH ||
	    snprintf(previous, sizeof previous, "%s.previous", path) >= PA_PATH ||
	    snprintf(lock, sizeof lock, "%s.lock", path) >= PA_PATH)
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "publication path too long");
	}
	/* Never unlink the lock: persistent lock names prevent lock-splitting races. */
	pa_reservation reservation;
	st = pa_reservation_open(lock, &reservation, err);
	if (st != DD_OK)
	{
		return st;
	}
	st = pa_publish_reserved(path, stage, previous, bytes, force, observer, context, err);
	pa_reservation_close(&reservation);
	return st;
}

dd_status pa_publish_new(const char* path, dd_view_u8 bytes, dd_error* err)
{
	if (bytes.p == NULL && bytes.len != 0)
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "null publication data");
	}
	char stage[PA_PATH];
	if (snprintf(stage, sizeof stage, "%s.part", path) >= (int)sizeof stage)
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "publication path too long");
	}
	bool occupied = false;
	sys_kind kind = SYS_KIND_OTHER;
	dd_status st = pa_occupied(path, &occupied, &kind, err);
	if (st == DD_OK && occupied)
	{
		st = pa_fail(err, DD_EXISTS, "refusing to replace an existing file");
	}
	if (st == DD_OK)
	{
		st = pa_occupied(stage, &occupied, &kind, err);
		if (st == DD_OK && occupied)
		{
			st = pa_fail(err, DD_EXISTS, "a staged publication file is already present; inspect it before retrying");
		}
	}
	if (st != DD_OK)
	{
		return st;
	}
	st = pa_stage(stage, bytes, err);
	if (st == DD_OK)
	{
		/* A rename never replaces a name that is taken, so a file that appeared since the check is kept. A stage whose
		   write failed is kept for inspection, as a download's is. */
		st = sys_path_rename(dd_string_cstr(stage), dd_string_cstr(path), err);
		if (st != DD_OK)
		{
			dd_error ignored = {DD_OK, {0}};
			(void)sys_path_delete(dd_string_cstr(stage), &ignored);
			st = pa_failed(err, st, "publication move failed");
		}
	}
	return st;
}
