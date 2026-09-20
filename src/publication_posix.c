/* publication_posix.c - the publication's reservation: fenced, as sys has no open that refuses a link and POSIX
   enforces no sharing, so the lock is flock's. */

#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif
#if !defined(_GNU_SOURCE) && !defined(_DARWIN_C_SOURCE) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "publication.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

static dd_status pa_reservation_failed(dd_error* err, int code)
{
	char text[256];
	snprintf(text, sizeof text, "destination reservation unavailable: %s", strerror(code));
	return pa_fail(err, DD_IO, text);
}

dd_status pa_reservation_open(const char* path, pa_reservation* out, dd_error* err)
{
	out->native = 0;
	out->open = false;
	const int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0)
	{
		return pa_reservation_failed(err, errno);
	}
	struct stat info;
	if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode))
	{
		close(fd);
		return pa_fail(err, DD_REFUSED, "publication files must be regular files, not links");
	}
	if (flock(fd, LOCK_EX | LOCK_NB) != 0)
	{
		const int code = errno;
		close(fd);
		return pa_reservation_failed(err, code);
	}
	out->native = (intptr_t)fd;
	out->open = true;
	return DD_OK;
}

void pa_reservation_close(pa_reservation* r)
{
	if (r->open)
	{
		close((int)r->native);
	}
	r->native = 0;
	r->open = false;
}
