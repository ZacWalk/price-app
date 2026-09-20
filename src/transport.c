/* transport.c - libfindata's transport, filled from libdesktop's web client: the network the download sends through.
   The client follows no redirect, and every request passes fg_request_check before it is sent. */

#include "download.h"

#include "libdesktop/web/client.h"

typedef struct pa_web_transport
{
	const dd_allocator* alloc;
} pa_web_transport;

static dd_status pa_web_get(void* context, const fg_request* request, fg_response* response, dd_error* err)
{
	const pa_web_transport* transport = (const pa_web_transport*)context;
	dd_status s = fg_request_check(request, err);
	if (s != DD_OK)
	{
		return s;
	}
	dd_arena scratch;
	dd_arena_init_growable(&scratch, transport->alloc, 0);
	web_param* headers = NULL;
	if (request->headers.len > 0)
	{
		headers = (web_param*)dd_arena_array(&scratch, request->headers.len, sizeof *headers, 8);
		if (headers == NULL)
		{
			dd_arena_free(&scratch);
			return pa_fail(err, DD_NO_MEMORY, "out of memory for a request's headers");
		}
		for (size_t i = 0; i < request->headers.len; ++i)
		{
			headers[i].name = request->headers.p[i].name;
			headers[i].value = request->headers.p[i].value;
		}
	}
	web_request w;
	memset(&w, 0, sizeof w);
	w.verb = WEB_GET;
	w.headers.p = headers;
	w.headers.len = request->headers.len;
	w.no_redirects = true;
	w.max_response_bytes = request->max_bytes;
	w.max_header_bytes = request->max_bytes;
	w.timeout_ms = request->timeout_ms;
	dd_pack pack = dd_pack_alloc(transport->alloc);
	const web_response* answer = NULL;
	s = web_fetch(request->url, &w, &scratch, &pack, &answer, err);
	if (s == DD_OK)
	{
		response->http_status = answer->status;
		s = fg_response_append(&response->headers, dd_string_bytes(web_response_headers(answer)), request->max_bytes,
		                       err);
		if (s == DD_OK)
		{
			s = fg_response_append(&response->body, web_response_body(answer), request->max_bytes, err);
		}
		if (pack.allocated)
		{
			dd_block_free(&answer->block, transport->alloc);
		}
	}
	dd_arena_free(&scratch);
	return s;
}

dd_status pa_transport_open(const dd_allocator* alloc, fg_transport* out, dd_error* err)
{
	memset(out, 0, sizeof *out);
	pa_web_transport* transport = (pa_web_transport*)dd_alloc(alloc, sizeof *transport);
	if (transport == NULL)
	{
		return pa_fail(err, DD_NO_MEMORY, "out of memory for the transport");
	}
	transport->alloc = alloc;
	out->get = pa_web_get;
	out->ctx = transport;
	return DD_OK;
}

void pa_transport_close(fg_transport* transport, const dd_allocator* alloc)
{
	if (transport->ctx != NULL)
	{
		dd_free(alloc, transport->ctx, sizeof(pa_web_transport));
	}
	memset(transport, 0, sizeof *transport);
}
