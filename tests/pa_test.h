/* pa_test.h - what price-app's C tests share beyond dd_test.h: a folder of each test's own under the folder --out
   names, removed when the test ends, and removed first when a killed run left it. */

#ifndef PA_TEST_H
#define PA_TEST_H

#include "common.h"
#include "dd_test.h"

#include "libdesktop/sys/path.h"

/* Removes path and what it holds, at most depth folders down; best effort. */
static inline void pa_test_remove_tree(const dd_allocator* alloc, const char* path, int depth)
{
	pa_names names;
	char child[PA_PATH];
	if (depth > 0)
	{
		pa_names_init(&names, alloc);
		pa_list_entries(path, true, &names);
		for (size_t i = 0; i < names.count; ++i)
		{
			if (pa_join(child, path, pa_names_at(&names, i)))
			{
				pa_test_remove_tree(alloc, child, depth - 1);
			}
		}
		pa_names_free(&names);
	}
	pa_names_init(&names, alloc);
	pa_list_entries(path, false, &names);
	for (size_t i = 0; i < names.count; ++i)
	{
		if (pa_join(child, path, pa_names_at(&names, i)))
		{
			(void)sys_path_set_attributes(dd_string_cstr(child), 0, NULL);
			(void)sys_path_delete(dd_string_cstr(child), NULL);
		}
	}
	pa_names_free(&names);
	(void)sys_dir_remove(dd_string_cstr(path), NULL);
}

/* <root>/<suite>.<case>, made empty; false, with the test failed, when it cannot be. */
static inline bool pa_test_folder(dd_test* t, char out[PA_PATH])
{
	char name[256];
	dd_error err = {DD_OK, {0}};
	(void)snprintf(name, sizeof name, "%s.%s", t->suite, t->name);
	if (!DD_EXPECT(t, pa_join(out, t->out_dir != NULL ? t->out_dir : "build/test-artifacts", name)))
	{
		return false;
	}
	pa_test_remove_tree(t->alloc, out, 4);
	return DD_EXPECT_OK(t, pa_create_directories(out, &err));
}

static inline void pa_test_folder_remove(dd_test* t, const char* folder)
{
	pa_test_remove_tree(t->alloc, folder, 4);
	DD_EXPECT(t, !pa_path_exists(folder));
}

/* folder/name in out. */
static inline bool pa_test_path(dd_test* t, const char* folder, const char* name, char out[PA_PATH])
{
	return DD_EXPECT(t, pa_join(out, folder, name));
}

#endif
