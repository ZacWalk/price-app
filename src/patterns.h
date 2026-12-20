/* patterns.h - measures whether calendar and previous-day levels carry forward return, before any of it is
   offered to an agent. */

#ifndef PA_PATTERNS_H
#define PA_PATTERNS_H

#include "common.h"

typedef struct pa_patterns_config
{
	char bars_path[PA_PATH];
	double bucket_width; /* level buckets, in previous-day ranges */
	int32_t shuffles;
	int32_t block;   /* permutation block, 0 means one day of bars */
	double cost_bps; /* round trip, for the tradeable verdict */
	uint64_t seed;
} pa_patterns_config;

/* data/bars/bars.bin, 0.25, 200 shuffles, block 0, 5 bps, seed 1. */
pa_patterns_config pa_patterns_config_default(void);

/* 0 on success, 2 with err on failure. */
int32_t pa_run_patterns(const pa_patterns_config* config, const dd_allocator* alloc, dd_error* err);

#endif
