/* publication.h - publishing a verified download: reserved, staged, backed up and moved into place, never replacing a
   file it was not told to. */

#ifndef PA_PUBLICATION_H
#define PA_PUBLICATION_H

#include "common.h"

typedef enum pa_publication_phase
{
	PA_PUBLICATION_RESERVED,
	PA_PUBLICATION_STAGED,
	PA_PUBLICATION_BACKED_UP
} pa_publication_phase;

/* An internal test seam; the CLI never installs one. A failure stops the publication where it stands. */
typedef dd_status (*pa_publication_observer)(void* context, pa_publication_phase phase, dd_error* err);

/* Writes bytes to destination through destination.lock (held, never deleted), destination.part (created exclusively
   and flushed) and, when force replaces a file, destination.previous, which must not already exist. */
dd_status pa_publish_download(const char* destination, dd_view_u8 bytes, bool force, pa_publication_observer observer,
                              void* context, dd_error* err);

/* Publishes bytes as a file that does not exist yet: staged at path.part (created exclusively and flushed), then moved
   into place, which never replaces a name that is taken. A reader finds the whole file or none of it. */
dd_status pa_publish_new(const char* path, dd_view_u8 bytes, dd_error* err);

/* ---- The reservation, fenced in publication_win.c and publication_posix.c ---------------------------------------- */

/* sys has no exclusive lock that holds on POSIX, and no open that refuses a link: an exclusive, link-refusing open of a
   regular file, locked while it is held. */
typedef struct pa_reservation
{
	intptr_t native;
	bool open;
} pa_reservation;

dd_status pa_reservation_open(const char* path, pa_reservation* out, dd_error* err);
void pa_reservation_close(pa_reservation* r);

#endif
