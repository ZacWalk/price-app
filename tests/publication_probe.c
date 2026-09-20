/* publication_probe.c - one publication, paused at a phase until tests/publication.ps1 releases it, so a second writer
   and a late intruder meet it there. */

#include "common.h"
#include "publication.h"

#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"

typedef struct barrier
{
	const char* directory;
	pa_publication_phase pause;
	bool any;
} barrier;

static dd_status observe(void* context, pa_publication_phase phase, dd_error* err)
{
	const barrier* state = (const barrier*)context;
	char ready[PA_PATH];
	char release[PA_PATH];
	uint64_t deadline = 0;
	dd_status status = DD_OK;
	if (!state->any || phase != state->pause)
	{
		return DD_OK;
	}
	if (!pa_join(ready, state->directory, "ready") || !pa_join(release, state->directory, "release"))
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "barrier directory too long");
	}
	status = pa_write_file(ready, pa_bytes("ready\n", 6), err);
	if (status != DD_OK)
	{
		return status;
	}
	deadline = sys_monotonic_ns() + UINT64_C(20000000000);
	while (!pa_path_exists(release))
	{
		if (sys_monotonic_ns() >= deadline)
		{
			return pa_fail(err, DD_TIMEOUT, "publication barrier timeout");
		}
		sys_sleep_ms(5);
	}
	return DD_OK;
}

int main(int argc, char** argv)
{
	barrier state = {NULL, PA_PUBLICATION_RESERVED, true};
	dd_error err = {DD_OK, {0}};
	const char* phase = NULL;
	if (argc != 5)
	{
		pa_err("publication_probe destination payload barrier-directory phase\n");
		return 2;
	}
	state.directory = argv[3];
	phase = argv[4];
	if (strcmp(phase, "staged") == 0)
	{
		state.pause = PA_PUBLICATION_STAGED;
	}
	else if (strcmp(phase, "backed_up") == 0)
	{
		state.pause = PA_PUBLICATION_BACKED_UP;
	}
	else if (strcmp(phase, "none") == 0)
	{
		state.any = false;
	}
	else if (strcmp(phase, "reserved") != 0)
	{
		pa_err("invalid barrier phase\n");
		return 2;
	}
	if (pa_publish_download(argv[1], pa_bytes(argv[2], strlen(argv[2])), true, state.any ? observe : NULL, &state,
	                        &err) != DD_OK)
	{
		pa_err(err.text);
		pa_err("\n");
		return 2;
	}
	pa_out("published\n");
	return 0;
}
