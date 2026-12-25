/* network_tests.c - the DQN's network against libnncpu's mlp: seeds, the checked binary32 boundary, exact parity with
   the C API over clipped and unclipped Adam steps, refusals that leave the network as it was, and checkpoints. The
   files go in a folder of the test's own, under the folder --out names. */

#include "network.h"

#include "pa_test.h"

#include "libdesktop/sys/file.h"

#include <float.h>
#include <math.h>
#include <zlib.h>

static const int32_t layers[3] = {2, 8, 3};
static const double sample[2] = {0.25, -2};

/* The network's output for the sample, copied: the network's own row lasts only until its next call. */
static bool forward(dd_test* t, pa_network* n, double out[3])
{
	const double* row = NULL;
	dd_error err = {DD_OK, {0}};
	if (!DD_EXPECT_OK(t, pa_network_forward(n, sample, 2, &row, &err)))
	{
		memset(out, 0, 3 * sizeof(double));
		return false;
	}
	memcpy(out, row, 3 * sizeof(double));
	return true;
}

static bool same(const double a[3], const double b[3])
{
	return memcmp(a, b, 3 * sizeof(double)) == 0;
}

static void network_seeds(dd_test* t)
{
	static const uint64_t seeds[5] = {0, 1, 7, UINT64_C(0x100000007), UINT64_MAX};
	dd_error err = {DD_OK, {0}};
	DD_EXPECT_EQ_U64(t, 8, sizeof(double));
	for (size_t i = 0; i < 5; ++i)
	{
		pa_network a;
		pa_network b;
		double out_a[3];
		double out_b[3];
		DD_EXPECT(t, pa_network_seed(seeds[i]) != 0);
		pa_network_init(&a, t->alloc);
		pa_network_init(&b, t->alloc);
		if (DD_EXPECT_OK(t, pa_network_build(&a, layers, 3, seeds[i], &err)) &&
		    DD_EXPECT_OK(t, pa_network_build(&b, layers, 3, seeds[i], &err)) && forward(t, &a, out_a) &&
		    forward(t, &b, out_b))
		{
			/* The same seed gives exactly the same output. */
			DD_EXPECT(t, same(out_a, out_b));
		}
		pa_network_free(&a);
		pa_network_free(&b);
	}
	/* The seed's upper half is used. */
	DD_EXPECT(t, pa_network_seed(7) != pa_network_seed(UINT64_C(0x100000007)));
}

static void network_checked_float(dd_test* t)
{
	const double invalid[4] = {INFINITY, NAN, DBL_MAX, nextafter(0.0, 1.0)};
	float f = 0.0f;
	for (size_t i = 0; i < 4; ++i)
	{
		DD_EXPECT(t, !pa_checked_float(invalid[i], &f));
	}
	DD_EXPECT(t, pa_checked_float(1.25, &f) && f == 1.25f);
}

static bool to_floats(const double* from, float* to, size_t len)
{
	for (size_t i = 0; i < len; ++i)
	{
		if (!pa_checked_float(from[i], &to[i]))
		{
			return false;
		}
	}
	return true;
}

static bool copy_file(const char* from, const char* to, const dd_allocator* alloc)
{
	uint8_t* bytes = NULL;
	size_t size = 0;
	dd_error err = {DD_OK, {0}};
	bool ok = false;
	if (pa_read_file(from, alloc, &bytes, &size, &err) != DD_OK)
	{
		return false;
	}
	ok = pa_write_file(to, (dd_view_u8){bytes, size}, &err) == DD_OK;
	dd_free(alloc, bytes, size + 1);
	return ok;
}

static bool overwrite_first_byte(const char* path)
{
	const sys_open_mode mode = {SYS_ACCESS_WRITE, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, false};
	sys_file file = {0};
	size_t done = 0;
	dd_error err = {DD_OK, {0}};
	bool ok = false;
	if (sys_file_open(dd_string_cstr(path), mode, &file, &err) != DD_OK)
	{
		return false;
	}
	ok = sys_file_write_at(&file, 0, pa_bytes("X", 1), &done, &err) == DD_OK && done == 1;
	sys_file_close(&file);
	return ok;
}

static bool any_temporary(const dd_allocator* alloc, const char* folder)
{
	pa_names names;
	bool found = false;
	pa_names_init(&names, alloc);
	pa_list_entries(folder, false, &names);
	for (size_t i = 0; i < names.count && !found; ++i)
	{
		const char* name = pa_names_at(&names, i);
		const size_t len = strlen(name);
		found = len >= 4 && strcmp(name + len - 4, ".tmp") == 0;
	}
	pa_names_free(&names);
	return found;
}

/* The C API's own model, configured as the network configures it but for its hidden activation. */
static bool reference_model_with(dd_test* t, mlp_activation hidden, mlp_model** out)
{
	mlp_config config = mlp_default_config();
	dd_error err = {DD_OK, {0}};
	config.layers = (dd_view_i32){layers, 3};
	config.max_batch = 2;
	config.hidden_activation = hidden;
	config.output_activation = MLP_LINEAR;
	config.optimizer = MLP_ADAM;
	config.learning_rate = 1e-3f;
	config.gradient_clip = 10.0f;
	config.seed = pa_network_seed(7);
	return DD_EXPECT_OK(t, mlp_model_create(&config, t->alloc, out, &err));
}

static bool reference_model(dd_test* t, mlp_model** out)
{
	return reference_model_with(t, MLP_RELU, out);
}

/* Five steps of the network beside the reference; true when every output and rate matched exactly. */
static bool train_beside_reference(dd_test* t, pa_network* model, mlp_model* reference, const double batch[4],
                                   double gradient[6])
{
	static const double large_gradient[6] = {100, -500, 800, 1, -300, 2000};
	float batch32[4];
	float gradient32[6];
	dd_error err = {DD_OK, {0}};
	if (!DD_EXPECT(t, to_floats(batch, batch32, 4)))
	{
		return false;
	}
	for (int32_t step = 0; step < 5; ++step)
	{
		float output[6];
		bool parity = true;
		/* Alternating clipped and unclipped updates defeat Adam's constant-scale invariance. */
		for (size_t i = 0; i < 6; ++i)
		{
			gradient[i] = large_gradient[i] * (step % 2 != 0 ? 0.00001 : 1.0);
		}
		if (!DD_EXPECT(t, to_floats(gradient, gradient32, 6)) ||
		    !DD_EXPECT_OK(t, pa_network_forward_batch(model, batch, 2, &err)) ||
		    !DD_EXPECT_OK(t, mlp_forward(reference, (dd_view_f32){batch32, 4}, (dd_slice_f32){output, 6}, &err)))
		{
			return false;
		}
		for (int32_t i = 0; i < 6; ++i)
		{
			const double* row = pa_network_output_row(model, i / 3);
			parity = parity && row != NULL && row[i % 3] == (double)output[i];
		}
		/* Exact parity with the C API's batch and configuration. */
		if (!DD_EXPECT(t, parity) || !DD_EXPECT_OK(t, pa_network_accumulate_batch(model, gradient, 2, &err)) ||
		    !DD_EXPECT_OK(t, mlp_backward(reference, (dd_view_f32){gradient32, 6}, &err)) ||
		    !DD_EXPECT_OK(t, pa_network_step(model, &err)) || !DD_EXPECT_OK(t, mlp_step(reference, &err)) ||
		    !DD_EXPECT_OK(t, pa_network_scale_learning_rate(model, 0.95, &err)) ||
		    !DD_EXPECT_OK(t, mlp_scale_learning_rate(reference, 0.95f)) ||
		    !DD_EXPECT(t, pa_network_learning_rate(model) == (double)mlp_learning_rate(reference)))
		{
			return false;
		}
	}
	return true;
}

static void network_refusals(dd_test* t)
{
	pa_network model;
	pa_network other;
	static const int32_t wider[3] = {2, 9, 3};
	const double* row = NULL;
	dd_error err = {DD_OK, {0}};
	pa_network_init(&model, t->alloc);
	pa_network_init(&other, t->alloc);
	if (DD_EXPECT_OK(t, pa_network_build(&model, layers, 3, 7, &err)) &&
	    DD_EXPECT_OK(t, pa_network_build(&other, wider, 3, 7, &err)) &&
	    DD_EXPECT_OK(t, pa_network_forward_batch(&model, sample, 1, &err)))
	{
		DD_EXPECT(t, pa_network_output_row(&model, 0) != NULL);
		DD_EXPECT(t, pa_network_forward(&model, sample, 1, &row, &err) != DD_OK);
		DD_EXPECT(t, pa_network_forward_batch(&model, NULL, 1, &err) != DD_OK);
		DD_EXPECT(t, pa_network_forward_batch(&model, sample, 0, &err) != DD_OK);
		/* A failed forward leaves no output. */
		DD_EXPECT(t, pa_network_output_row(&model, 0) == NULL);
		DD_EXPECT(t, pa_network_set_learning_rate(&model, -1.0, &err) != DD_OK);
		DD_EXPECT(t, pa_network_scale_learning_rate(&model, 0.0, &err) != DD_OK);
		/* A copy between shapes is refused. */
		DD_EXPECT(t, pa_network_copy_from(&other, &model, &err) != DD_OK);
	}
	pa_network_free(&model);
	pa_network_free(&other);
}

static void network_training(dd_test* t)
{
	static const double batch[4] = {0.25, -2, 4, 1};
	double gradient[6] = {0};
	pa_network model;
	pa_network target;
	mlp_model* reference = NULL;
	double initial[3];
	double now[3];
	double copied[3];
	dd_error err = {DD_OK, {0}};
	pa_network_init(&model, t->alloc);
	pa_network_init(&target, t->alloc);
	if (DD_EXPECT_OK(t, pa_network_build(&model, layers, 3, 7, &err)) &&
	    DD_EXPECT_OK(t, pa_network_build(&target, layers, 3, 9, &err)) &&
	    DD_EXPECT_OK(t, pa_network_copy_from(&target, &model, &err)) && forward(t, &model, initial) &&
	    forward(t, &target, copied) && DD_EXPECT(t, same(initial, copied)) && reference_model(t, &reference) &&
	    train_beside_reference(t, &model, reference, batch, gradient) && forward(t, &model, now) &&
	    forward(t, &target, copied))
	{
		/* The weights really update, and the target stays frozen until it is synced. */
		DD_EXPECT(t, !same(now, initial));
		DD_EXPECT(t, same(copied, initial));
		if (DD_EXPECT_OK(t, pa_network_copy_from(&target, &model, &err)) && forward(t, &target, copied))
		{
			DD_EXPECT(t, same(copied, now));
		}
		/* A backward pass needs the forward batch it answers. */
		DD_EXPECT(t, pa_network_accumulate_batch(&model, gradient, 2, &err) != DD_OK);
	}
	if (reference != NULL)
	{
		mlp_model_destroy(reference, t->alloc);
	}
	pa_network_free(&model);
	pa_network_free(&target);
}

/* Trains one batch on both networks, so the Adam state has to resume for them to agree. */
static bool train_once(dd_test* t, pa_network* n, const double batch[4], const double gradient[6])
{
	dd_error err = {DD_OK, {0}};
	return DD_EXPECT_OK(t, pa_network_forward_batch(n, batch, 2, &err)) &&
	       DD_EXPECT_OK(t, pa_network_accumulate_batch(n, gradient, 2, &err)) &&
	       DD_EXPECT_OK(t, pa_network_step(n, &err));
}

static void network_checkpoints(dd_test* t)
{
	static const double batch[4] = {0.25, -2, 4, 1};
	static const double gradient[6] = {100, -500, 800, 1, -300, 2000};
	char folder[PA_PATH];
	char checkpoint[PA_PATH];
	char legacy[PA_PATH];
	char empty[PA_PATH];
	char missing[PA_PATH];
	char corrupt[PA_PATH];
	pa_network model;
	pa_network loaded;
	double a[3];
	double b[3];
	double before[3];
	dd_error err = {DD_OK, {0}};
	if (!pa_test_folder(t, folder) || !pa_test_path(t, folder, "weights.bin", checkpoint) ||
	    !pa_test_path(t, folder, "legacy.bin", legacy) || !pa_test_path(t, folder, "empty.bin", empty) ||
	    !pa_test_path(t, folder, "missing.bin", missing) || !pa_test_path(t, folder, "corrupt.bin", corrupt))
	{
		return;
	}
	pa_network_init(&model, t->alloc);
	pa_network_init(&loaded, t->alloc);
	if (DD_EXPECT_OK(t, pa_network_build(&model, layers, 3, 7, &err)) && train_once(t, &model, batch, gradient) &&
	    DD_EXPECT_OK(t, pa_network_scale_learning_rate(&model, 0.95, &err)) &&
	    DD_EXPECT_OK(t, pa_network_save(&model, checkpoint, &err)))
	{
		/* No temporary checkpoint is left behind. */
		DD_EXPECT(t, !any_temporary(t->alloc, folder));
		if (DD_EXPECT_OK(t, pa_network_load(&loaded, checkpoint, &err)) && forward(t, &loaded, a) &&
		    forward(t, &model, b))
		{
			DD_EXPECT(t, same(a, b));
			DD_EXPECT(t, pa_network_learning_rate(&loaded) == pa_network_learning_rate(&model));
		}
		/* A checkpoint is never overwritten. */
		DD_EXPECT_STATUS(t, DD_EXISTS, pa_network_save(&model, checkpoint, &err));
		if (train_once(t, &loaded, batch, gradient) && train_once(t, &model, batch, gradient) &&
		    forward(t, &loaded, a) && forward(t, &model, b))
		{
			/* The Adam state resumes exactly. */
			DD_EXPECT(t, same(a, b));
		}

		if (forward(t, &loaded, before))
		{
			uint8_t* bytes = NULL;
			size_t size = 0;
			/* A legacy checkpoint is refused explicitly, and neither the file nor the model changes. */
			if (DD_EXPECT_OK(t, pa_write_file(legacy, pa_bytes("SPQN\1", 5), &err)))
			{
				DD_EXPECT(t, pa_network_load(&loaded, legacy, &err) != DD_OK);
				if (forward(t, &loaded, a) && DD_EXPECT_OK(t, pa_read_file(legacy, t->alloc, &bytes, &size, &err)))
				{
					DD_EXPECT(t, same(a, before) && size == 5);
					dd_free(t->alloc, bytes, size + 1);
				}
			}
			if (DD_EXPECT_OK(t, pa_write_file(empty, pa_bytes("", 0), &err)))
			{
				DD_EXPECT(t, pa_network_load(&loaded, empty, &err) != DD_OK);
			}
			DD_EXPECT(t, pa_network_load(&loaded, missing, &err) != DD_OK);
			if (DD_EXPECT(t, copy_file(checkpoint, corrupt, t->alloc)) && DD_EXPECT(t, overwrite_first_byte(corrupt)))
			{
				DD_EXPECT(t, pa_network_load(&loaded, corrupt, &err) != DD_OK);
			}
			/* A failed load is transactional. */
			if (forward(t, &loaded, a))
			{
				DD_EXPECT(t, same(a, before));
			}
		}
	}
	pa_network_free(&model);
	pa_network_free(&loaded);
	pa_test_folder_remove(t, folder);
}

/* Saves the C API's model with this hidden activation into out; true when it fits. */
static bool reference_checkpoint(dd_test* t, mlp_activation hidden, uint8_t* out, size_t cap, size_t* size)
{
	mlp_model* reference = NULL;
	dd_error err = {DD_OK, {0}};
	bool saved = false;
	if (reference_model_with(t, hidden, &reference) && DD_EXPECT(t, mlp_save_size(reference) <= cap))
	{
		saved = DD_EXPECT_OK(t, mlp_save(reference, (dd_slice_u8){out, cap}, size, &err));
	}
	if (reference != NULL)
	{
		mlp_model_destroy(reference, t->alloc);
	}
	return saved;
}

/* A well-formed checkpoint of another network is refused: tanh hidden units would decode to the same shape but not
   the same function, and a parameter that is not finite (its CRC made to match) would poison every decision. */
static void network_foreign_checkpoints(dd_test* t)
{
	uint8_t bytes[1024];
	size_t size = 0;
	pa_network model;
	double before[3];
	double after[3];
	dd_error err = {DD_OK, {0}};
	pa_network_init(&model, t->alloc);
	if (DD_EXPECT_OK(t, pa_network_build(&model, layers, 3, 7, &err)) && forward(t, &model, before))
	{
		if (reference_checkpoint(t, MLP_RELU, bytes, sizeof bytes, &size))
		{
			pa_network relu;
			pa_network_init(&relu, t->alloc);
			DD_EXPECT_OK(t, pa_network_decode(&relu, (dd_view_u8){bytes, size}, &err));
			pa_network_free(&relu);

			const float nan = NAN;
			const size_t first = 64 + 3 * 4;
			memcpy(bytes + first, &nan, sizeof nan);
			const uint32_t crc = (uint32_t)crc32_z(0, bytes, size - 4);
			for (size_t i = 0; i < 4; ++i)
			{
				bytes[size - 4 + i] = (uint8_t)(crc >> (8 * i));
			}
			DD_EXPECT_STATUS(t, DD_MALFORMED, pa_network_decode(&model, (dd_view_u8){bytes, size}, &err));
		}
		if (reference_checkpoint(t, MLP_TANH, bytes, sizeof bytes, &size))
		{
			DD_EXPECT_STATUS(t, DD_MALFORMED, pa_network_decode(&model, (dd_view_u8){bytes, size}, &err));
		}
		/* Both refusals leave the network as it was. */
		if (forward(t, &model, after))
		{
			DD_EXPECT(t, same(after, before));
		}
	}
	pa_network_free(&model);
}

static const dd_test_case network_cases[] = {
	{"seeds", network_seeds},
	{"checked_float", network_checked_float},
	{"refusals", network_refusals},
	{"training", network_training},
	{"checkpoints", network_checkpoints},
	{"foreign_checkpoints", network_foreign_checkpoints},
};

extern const dd_test_suite pa_network_suite;
const dd_test_suite pa_network_suite = {"network", network_cases, sizeof network_cases / sizeof network_cases[0]};
