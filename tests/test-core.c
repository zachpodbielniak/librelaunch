/* test-core.c - version, error domain and enum helpers
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "launch-test-util.h"

/* the runtime numbers match the headers they were compiled from */
static void
test_version_numbers(
	void
){
	g_autofree gchar *expected = NULL;
	g_autofree gchar *features = NULL;

	expected = g_strdup_printf("%u.%u.%u", launch_get_major_version(), launch_get_minor_version(),
	                           launch_get_micro_version());
	g_assert_cmpstr(launch_get_version_string(), ==, expected);
	g_assert_true(LAUNCH_CHECK_VERSION(0, 0, 0));
	g_assert_false(LAUNCH_CHECK_VERSION(LAUNCH_MAJOR_VERSION + 1, 0, 0));
	g_assert_nonnull(launch_get_git_sha());

	/* every optional feature is listed, built or not */
	features = launch_get_features_string();
	g_assert_nonnull(strstr(features, "lua"));
	g_assert_nonnull(strstr(features, "+crispy"));
}

/* the error domain is stable and its enum round-trips through nicks */
static void
test_error_domain(
	void
){
	gint value;

	g_assert_cmpstr(g_quark_to_string(LAUNCH_ERROR), ==, "launch-error-quark");
	g_assert_cmpstr(launch_enum_to_nick(LAUNCH_TYPE_ERROR, LAUNCH_ERROR_CONFLICT), ==, "conflict");
	g_assert_true(launch_enum_from_nick(LAUNCH_TYPE_ERROR, "no-instance", &value));
	g_assert_cmpint(value, ==, LAUNCH_ERROR_NO_INSTANCE);

	/* untrusted nicks are reported, never asserted */
	g_assert_false(launch_enum_from_nick(LAUNCH_TYPE_ERROR, "bogus", &value));
	g_assert_false(launch_enum_from_nick(LAUNCH_TYPE_ERROR, NULL, &value));
	g_assert_null(launch_enum_to_nick(LAUNCH_TYPE_ERROR, 9999));
}

gint
main(
	gint    argc,
	gchar **argv
){
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/core/version", test_version_numbers);
	g_test_add_func("/core/error-domain", test_error_domain);
	return g_test_run();
}
