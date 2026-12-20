/* no_network_transport.c - the download's transport replaced at link time: even a broken CLI cannot reach the
   network through it. */

#include "download.h"

dd_status pa_transport_open(const dd_allocator* alloc, fg_transport* out, dd_error* err)
{
	(void)alloc;
	memset(out, 0, sizeof *out);
	pa_err("DEFAULT_NETWORK_TRANSPORT_BLOCKED\n");
	return pa_fail(err, DD_INVALID_ARGUMENT, "DEFAULT_NETWORK_TRANSPORT_BLOCKED");
}

void pa_transport_close(fg_transport* transport, const dd_allocator* alloc)
{
	(void)alloc;
	memset(transport, 0, sizeof *transport);
}
