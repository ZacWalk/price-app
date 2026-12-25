/* network.c - the DQN's network on libnncpu's mlp. */

#include "network.h"

#include <float.h>
#include <stdio.h>

#include <libdesktop/sys.h>

void pa_network_init(pa_network* n, const dd_allocator* alloc)
{
	memset(n, 0, sizeof *n);
	n->alloc = alloc;
}

static void pa_network_drop_buffers(pa_network* n)
{
	if (n->inputs != NULL)
	{
		dd_free(n->alloc, n->inputs, n->inputs_cap * sizeof(float));
	}
	if (n->outputs != NULL)
	{
		dd_free(n->alloc, n->outputs, n->outputs_cap * sizeof(float));
	}
	if (n->gradients != NULL)
	{
		dd_free(n->alloc, n->gradients, n->gradients_cap * sizeof(float));
	}
	if (n->result != NULL)
	{
		dd_free(n->alloc, n->result, n->result_cap * sizeof(double));
	}
	n->inputs = NULL;
	n->outputs = NULL;
	n->gradients = NULL;
	n->result = NULL;
	n->inputs_cap = 0;
	n->outputs_cap = 0;
	n->gradients_cap = 0;
	n->result_cap = 0;
}

void pa_network_free(pa_network* n)
{
	mlp_model_destroy(n->model, n->alloc);
	pa_network_drop_buffers(n);
	pa_network_init(n, n->alloc);
}

bool pa_checked_float(double value, float* out)
{
	if (!pa_finite(value) || fabs(value) > (double)FLT_MAX)
	{
		return false;
	}
	const float converted = (float)value;
	if (value != 0.0 && converted == 0.0f)
	{
		return false;
	}
	*out = converted;
	return true;
}

uint32_t pa_network_seed(uint64_t seed)
{
	/* Mix both halves. A zero result becomes one, as every recorded run was seeded. */
	seed ^= seed >> 30;
	seed *= UINT64_C(0xbf58476d1ce4e5b9);
	seed ^= seed >> 27;
	seed *= UINT64_C(0x94d049bb133111eb);
	seed ^= seed >> 31;
	const uint32_t result = (uint32_t)(seed ^ (seed >> 32));
	return result == 0 ? 1 : result;
}

static dd_status pa_network_ready(const pa_network* n, dd_error* err)
{
	return n->model != NULL ? DD_OK : pa_fail(err, DD_INVALID_ARGUMENT, "the network has not been built");
}

dd_status pa_network_build(pa_network* n, const int32_t* sizes, size_t count, uint64_t seed, dd_error* err)
{
	mlp_config config = mlp_default_config();
	config.layers.p = sizes;
	config.layers.len = count;
	config.hidden_activation = MLP_RELU;
	config.output_activation = MLP_LINEAR;
	config.optimizer = MLP_ADAM;
	config.learning_rate = 1e-3f;
	config.beta1 = 0.9f;
	config.beta2 = 0.999f;
	config.epsilon = 1e-8f;
	config.gradient_clip = 10.0f;
	config.seed = pa_network_seed(seed);
	config.max_batch = 1;
	mlp_model* model = NULL;
	const dd_status st = mlp_model_create(&config, n->alloc, &model, err);
	if (st != DD_OK)
	{
		return st;
	}
	mlp_model_destroy(n->model, n->alloc);
	n->model = model;
	n->samples = 0;
	return DD_OK;
}

static dd_status pa_elements(int32_t samples, size_t width, size_t* out, dd_error* err)
{
	if (samples <= 0 || width == 0 || (size_t)samples > SIZE_MAX / width)
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "invalid network batch shape");
	}
	*out = (size_t)samples * width;
	return DD_OK;
}

static dd_status pa_floats(pa_network* n, float** p, size_t* cap, size_t need, dd_error* err)
{
	void* v = *p;
	if (!pa_reserve(n->alloc, &v, cap, need, sizeof(float)))
	{
		return pa_fail(err, DD_NO_MEMORY, "out of memory for the network batch");
	}
	*p = (float*)v;
	return DD_OK;
}

/* A model holds one sample when it is made or loaded; mlp_model_grow moves it into a block that holds the batch. */
static dd_status pa_network_reserve_batch(pa_network* n, size_t samples, dd_error* err)
{
	if (samples <= mlp_max_batch(n->model))
	{
		return DD_OK;
	}
	const dd_slice_u8 none = {NULL, 0};
	return mlp_model_grow(&n->model, samples, n->alloc, none, err);
}

dd_status pa_network_forward_batch(pa_network* n, const double* input, int32_t samples, dd_error* err)
{
	n->samples = 0;
	dd_status st = pa_network_ready(n, err);
	if (st != DD_OK)
	{
		return st;
	}
	if (input == NULL)
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "null network input");
	}
	size_t in_count = 0;
	size_t out_count = 0;
	st = pa_elements(samples, mlp_input_size(n->model), &in_count, err);
	if (st == DD_OK)
	{
		st = pa_elements(samples, mlp_output_size(n->model), &out_count, err);
	}
	if (st == DD_OK)
	{
		st = pa_floats(n, &n->inputs, &n->inputs_cap, in_count, err);
	}
	if (st == DD_OK)
	{
		st = pa_floats(n, &n->outputs, &n->outputs_cap, out_count, err);
	}
	if (st == DD_OK)
	{
		void* v = n->result;
		if (!pa_reserve(n->alloc, &v, &n->result_cap, out_count, sizeof(double)))
		{
			st = pa_fail(err, DD_NO_MEMORY, "out of memory for the network batch");
		}
		n->result = (double*)v;
	}
	if (st != DD_OK)
	{
		return st;
	}
	for (size_t i = 0; i < in_count; i += 1)
	{
		if (!pa_checked_float(input[i], &n->inputs[i]))
		{
			return pa_fail(err, DD_INVALID_ARGUMENT, "network conversion requires finite binary32-range values");
		}
	}
	st = pa_network_reserve_batch(n, (size_t)samples, err);
	if (st != DD_OK)
	{
		return st;
	}
	const dd_view_f32 in = {n->inputs, in_count};
	const dd_slice_f32 out = {n->outputs, out_count};
	st = mlp_forward(n->model, in, out, err);
	if (st != DD_OK)
	{
		return st;
	}
	for (size_t i = 0; i < out_count; i += 1)
	{
		if (!isfinite(n->outputs[i]))
		{
			return pa_fail(err, DD_MALFORMED, "the network produced an output that is not finite");
		}
		n->result[i] = (double)n->outputs[i];
	}
	n->samples = samples;
	return DD_OK;
}

dd_status pa_network_forward(pa_network* n, const double* input, size_t len, const double** out, dd_error* err)
{
	*out = NULL;
	dd_status st = pa_network_ready(n, err);
	if (st != DD_OK)
	{
		return st;
	}
	if (len != mlp_input_size(n->model))
	{
		n->samples = 0;
		return pa_fail(err, DD_INVALID_ARGUMENT, "network input width mismatch");
	}
	st = pa_network_forward_batch(n, input, 1, err);
	if (st == DD_OK)
	{
		*out = n->result;
	}
	return st;
}

const double* pa_network_output_row(const pa_network* n, int32_t sample)
{
	if (sample < 0 || sample >= n->samples)
	{
		return NULL;
	}
	return n->result + (size_t)sample * mlp_output_size(n->model);
}

dd_status pa_network_accumulate_batch(pa_network* n, const double* gradient, int32_t samples, dd_error* err)
{
	if (gradient == NULL || samples != n->samples || samples <= 0)
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "network backward requires its retained forward batch");
	}
	size_t count = 0;
	dd_status st = pa_elements(samples, mlp_output_size(n->model), &count, err);
	if (st == DD_OK)
	{
		st = pa_floats(n, &n->gradients, &n->gradients_cap, count, err);
	}
	if (st != DD_OK)
	{
		return st;
	}
	for (size_t i = 0; i < count; i += 1)
	{
		if (!pa_checked_float(gradient[i], &n->gradients[i]))
		{
			return pa_fail(err, DD_INVALID_ARGUMENT, "network conversion requires finite binary32-range values");
		}
	}
	const dd_view_f32 g = {n->gradients, count};
	st = mlp_backward(n->model, g, err);
	n->samples = 0;
	return st;
}

dd_status pa_network_step(pa_network* n, dd_error* err)
{
	const dd_status st = pa_network_ready(n, err);
	return st != DD_OK ? st : mlp_step(n->model, err);
}

dd_status pa_network_copy_from(pa_network* n, const pa_network* source, dd_error* err)
{
	dd_status st = pa_network_ready(n, err);
	if (st == DD_OK)
	{
		st = pa_network_ready(source, err);
	}
	if (st != DD_OK)
	{
		return st;
	}
	n->samples = 0;
	return mlp_copy_from(n->model, source->model, err);
}

dd_status pa_network_set_learning_rate(pa_network* n, double rate, dd_error* err)
{
	float r = 0.0f;
	if (n->model == NULL || !pa_checked_float(rate, &r) || mlp_set_learning_rate(n->model, r) != DD_OK)
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "invalid network learning rate");
	}
	return DD_OK;
}

dd_status pa_network_scale_learning_rate(pa_network* n, double factor, dd_error* err)
{
	float f = 0.0f;
	if (n->model == NULL || !pa_checked_float(factor, &f) || mlp_scale_learning_rate(n->model, f) != DD_OK)
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "invalid network learning-rate factor");
	}
	return DD_OK;
}

double pa_network_learning_rate(const pa_network* n)
{
	return (double)mlp_learning_rate(n->model);
}

int32_t pa_network_parameter_count(const pa_network* n)
{
	const size_t count = mlp_parameter_count(n->model);
	return count > (size_t)INT32_MAX ? INT32_MAX : (int32_t)count;
}

/* What was being done, then the system's or the library's words. */
static dd_status pa_fail_with(dd_error* err, dd_status status, const char* action, const char* path)
{
	char text[PA_PATH + 512];
	snprintf(text, sizeof text, "%s %s: %s", action, path, err->text);
	return pa_fail(err, status, text);
}

dd_status pa_network_save(const pa_network* n, const char* path, dd_error* err)
{
	return pa_network_save_prefixed(n, path, (dd_view_u8){0}, err);
}

dd_status pa_network_save_prefixed(const pa_network* n, const char* path, dd_view_u8 prefix, dd_error* err)
{
	dd_status st = pa_network_ready(n, err);
	if (st != DD_OK)
	{
		return st;
	}
	if (pa_path_exists(path))
	{
		char text[sizeof err->text];
		snprintf(text, sizeof text, "refusing to replace checkpoint: %s", path);
		return pa_fail(err, DD_EXISTS, text);
	}
	const size_t size = mlp_save_size(n->model);
	uint8_t* bytes = (uint8_t*)dd_alloc(n->alloc, size);
	if (bytes == NULL)
	{
		return pa_fail(err, DD_NO_MEMORY, "out of memory saving the network");
	}
	const dd_slice_u8 out = {bytes, size};
	st = mlp_save(n->model, out, NULL, err);
	if (st != DD_OK)
	{
		dd_free(n->alloc, bytes, size);
		return st;
	}

	/* A new file beside the checkpoint, flushed to the disk, then moved over the path in one step. A save that fails
	   removes its file. */
	uint8_t storage[PA_PATH + 64];
	const dd_slice_u8 names = {storage, sizeof storage};
	dd_string temp = {NULL, 0};
	sys_file file = {0};
	st = sys_temp_file_beside(dd_string_cstr(path), dd_string_cstr(".tmp"), names, &temp, &file, err);
	if (st != DD_OK)
	{
		dd_free(n->alloc, bytes, size);
		return pa_fail_with(err, st, "cannot create a checkpoint beside", path);
	}
	size_t done = 0;
	const dd_view_u8 view = {bytes, size};
	if (prefix.len != 0)
	{
		st = sys_file_write_at(&file, 0, prefix, &done, err);
		if (st == DD_OK && done != prefix.len)
		{
			st = pa_fail(err, DD_IO, "short header write");
		}
	}
	if (st == DD_OK)
	{
		st = sys_file_write_at(&file, prefix.len, view, &done, err);
	}
	if (st == DD_OK && done != size)
	{
		st = pa_fail(err, DD_IO, "short write");
	}
	if (st == DD_OK)
	{
		st = sys_file_flush(&file, err);
	}
	sys_file_close(&file);
	if (st == DD_OK)
	{
		st = sys_path_replace(temp, dd_string_cstr(path), err);
	}
	dd_free(n->alloc, bytes, size);
	if (st != DD_OK)
	{
		dd_error ignored = {DD_OK, {0}};
		(void)sys_path_delete(temp, &ignored); /* best effort: the failure above is the one reported */
		return pa_fail_with(err, st, "cannot write checkpoint", path);
	}
	return DD_OK;
}

dd_status pa_network_load(pa_network* n, const char* path, dd_error* err)
{
	uint8_t* bytes = NULL;
	size_t size = 0;
	dd_status st = pa_read_file(path, n->alloc, &bytes, &size, err);
	if (st != DD_OK)
	{
		return pa_fail_with(err, st, "cannot read checkpoint", path);
	}
	st = pa_network_decode(n, (dd_view_u8){bytes, size}, err);
	dd_free(n->alloc, bytes, size + 1);
	return st;
}

static uint32_t pa_u32le(const uint8_t* p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* What the library's loader leaves to its caller: a structurally valid checkpoint is only this network when its
   activations and optimizer are the ones pa_network_build makes, and every binary32 after the widths (the parameters
   and the optimizer's moments) is finite. Read at the offsets libnncpu's design.md documents for checkpoint version 1,
   which mlp_model_load has already checked, so the header and the widths are all there. */
static dd_status pa_network_check(dd_view_u8 bytes, dd_error* err)
{
	enum
	{
		header = 64,
		crc = 4
	};
	const uint32_t layers = pa_u32le(bytes.p + 8);
	if (pa_u32le(bytes.p + 12) != (uint32_t)MLP_RELU || pa_u32le(bytes.p + 16) != (uint32_t)MLP_LINEAR)
	{
		return pa_fail(err, DD_MALFORMED, "the checkpoint's activations are not ReLU hidden units and linear outputs");
	}
	if (pa_u32le(bytes.p + 20) != (uint32_t)MLP_ADAM)
	{
		return pa_fail(err, DD_MALFORMED, "the checkpoint's optimizer is not Adam");
	}
	const size_t first = header + (size_t)layers * 4;
	for (size_t at = first; at + 4 <= bytes.len - crc; at += 4)
	{
		const uint32_t word = pa_u32le(bytes.p + at);
		float value = 0.0f;
		memcpy(&value, &word, sizeof value);
		if (!isfinite(value))
		{
			return pa_fail(err, DD_MALFORMED, "a parameter or optimizer state in the checkpoint is not finite");
		}
	}
	return DD_OK;
}

dd_status pa_network_decode(pa_network* n, dd_view_u8 bytes, dd_error* err)
{
	if (bytes.len >= 4 && memcmp(bytes.p, "SPQN", 4) == 0)
	{
		return pa_fail(err, DD_UNSUPPORTED,
		               "legacy SPQN v1 binary64 checkpoint: use crypto-app 0a1bae3; no implicit migration");
	}
	if (bytes.len == 0)
	{
		return pa_fail(err, DD_MALFORMED, "not an mlp checkpoint, the file is empty");
	}
	mlp_model* model = NULL;
	dd_status st = mlp_model_load(bytes, 1, n->alloc, &model, err);
	if (st == DD_OK)
	{
		st = pa_network_check(bytes, err);
	}
	if (st != DD_OK)
	{
		mlp_model_destroy(model, n->alloc);
		return st;
	}
	mlp_model_destroy(n->model, n->alloc);
	n->model = model;
	n->samples = 0;
	return DD_OK;
}
