/* network.h - the DQN's network: libnncpu's mlp behind a binary64 boundary.
 *
 * The experiment remains binary64. Only the network's input and output cross into binary32, through a checked
 * conversion that refuses a value that is not finite, lies outside binary32's range or would underflow to zero. */

#ifndef PA_NETWORK_H
#define PA_NETWORK_H

#include "common.h"

#include <mlp.h>

/* Run manifests record this and `verify` compares it, so its text is fixed: its "cmlp" is libnncpu's mlp. */
#define PA_DQN_NUMERICS "cmlp-f32-scalar-he-splitmix64-v1"

typedef struct pa_network
{
	mlp_model* model;
	const dd_allocator* alloc;
	float* inputs;
	size_t inputs_cap;
	float* outputs;
	size_t outputs_cap;
	float* gradients;
	size_t gradients_cap;
	double* result;
	size_t result_cap;
	int32_t samples; /* the rows of the kept forward batch; 0 when there is none */
} pa_network;

void pa_network_init(pa_network* n, const dd_allocator* alloc);
void pa_network_free(pa_network* n);

/* A fresh network of the layer widths, inputs first: ReLU hidden layers, linear outputs, Adam clipped at 10. */
dd_status pa_network_build(pa_network* n, const int32_t* sizes, size_t count, uint64_t seed, dd_error* err);

/* One sample: len must be the input width. *out holds the output row until the next call. */
dd_status pa_network_forward(pa_network* n, const double* input, size_t len, const double** out, dd_error* err);

/* Rows of samples; the batch is kept for pa_network_accumulate_batch. */
dd_status pa_network_forward_batch(pa_network* n, const double* input, int32_t samples, dd_error* err);

/* A row of the kept batch, or NULL when there is no such row. */
const double* pa_network_output_row(const pa_network* n, int32_t sample);

/* The loss's gradient for every output of the kept batch, which it uses up. */
dd_status pa_network_accumulate_batch(pa_network* n, const double* gradient, int32_t samples, dd_error* err);

dd_status pa_network_step(pa_network* n, dd_error* err);
dd_status pa_network_copy_from(pa_network* n, const pa_network* source, dd_error* err);
dd_status pa_network_set_learning_rate(pa_network* n, double rate, dd_error* err);
dd_status pa_network_scale_learning_rate(pa_network* n, double factor, dd_error* err);
double pa_network_learning_rate(const pa_network* n);
int32_t pa_network_parameter_count(const pa_network* n);

/* Stores a checkpoint as a new file beside path, flushed, then moved over it, so a reader finds no checkpoint or the
   whole one. Refuses a path that exists: a new run owns a new checkpoint. */
dd_status pa_network_save(const pa_network* n, const char* path, dd_error* err);
dd_status pa_network_save_prefixed(const pa_network* n, const char* path, dd_view_u8 prefix, dd_error* err);

/* Replaces the network with a checkpoint's; on failure the network is unchanged. */
dd_status pa_network_load(pa_network* n, const char* path, dd_error* err);
dd_status pa_network_decode(pa_network* n, dd_view_u8 bytes, dd_error* err);

/* The 32-bit mlp seed of a run's seed: both halves mixed, never zero. */
uint32_t pa_network_seed(uint64_t seed);

/* value as binary32, or false when it is not finite, outside binary32's range, or would underflow to zero. */
bool pa_checked_float(double value, float* out);

#endif
