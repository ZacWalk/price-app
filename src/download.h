/* download.h - cli download: Binance public archives, each checked against its SHA-256 sidecar and published beside
   what is already there. */

#ifndef PA_DOWNLOAD_H
#define PA_DOWNLOAD_H

#include "common.h"

#include <fg.h>

/* Every text is borrowed and NUL-terminated. */
typedef struct pa_download_config
{
	const char* symbol;
	const char* market;
	const char* kind;
	const char* period;
	const char* interval;
	const char* from;
	const char* to;
	const char* output;   /* empty: data/klines/SYMBOL/INTERVAL, data/raw for trades, else data/KIND/SYMBOL */
	const char* fixtures; /* empty: the network, through pa_transport_open */
	bool force;
	bool skip_missing;
	size_t max_archive_bytes;
	size_t max_csv_bytes;
	size_t max_rows;
} pa_download_config;

pa_download_config pa_download_config_default(void);

/* 0 when something was downloaded or already present, else 2: with err's text, "error: ...", when a step failed, and
   empty when every archive was unavailable. */
int32_t pa_download_binance(const pa_download_config* config, const dd_allocator* alloc, dd_error* err);

/* ---- The network: the seam the offline probe replaces ------------------------------------------------------------ */

/* The transport the client sends through when there are no fixtures: libdesktop's web client, in transport.c. The
   download tests link tests/no_network_transport.c in its place, so a test cannot reach the network. */
dd_status pa_transport_open(const dd_allocator* alloc, fg_transport* out, dd_error* err);
void pa_transport_close(fg_transport* transport, const dd_allocator* alloc);

#endif
