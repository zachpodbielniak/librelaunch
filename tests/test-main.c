/* test-main.c - the `librelaunch` binary's global options
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Drives the real binary ($LAUNCH_TEST_BIN, set by `make tests`).  No
 * display is available in the test sandbox, so nothing here opens a
 * window.
 */

#include "launch-test-util.h"

static const gchar *
bin(
	void
){
	const gchar *path;

	path = g_getenv("LAUNCH_TEST_BIN");
	g_assert_nonnull(path);
	return path;
}

/* --help documents usage examples and the config search order */
static void
test_help(
	void
){
	g_autofree gchar *out = NULL;
	const gchar *argv[3];

	argv[0] = bin();
	argv[1] = "--help";
	argv[2] = NULL;
	g_assert_cmpint(launch_test_run(argv, &out, NULL), ==, 0);
	g_assert_nonnull(strstr(out, "Examples:"));
	g_assert_nonnull(strstr(out, "--generate-yaml-config"));
	g_assert_nonnull(strstr(out, "librelaunchctl"));
}

/* --license prints the AGPL notice */
static void
test_license(
	void
){
	g_autofree gchar *out = NULL;
	const gchar *argv[3];

	argv[0] = bin();
	argv[1] = "--license";
	argv[2] = NULL;
	g_assert_cmpint(launch_test_run(argv, &out, NULL), ==, 0);
	g_assert_nonnull(strstr(out, "GNU Affero General Public License"));
}

/* --version matches the library the binary was built from */
static void
test_version(
	void
){
	g_autofree gchar *out = NULL;
	g_autofree gchar *expected = NULL;
	const gchar *argv[3];

	argv[0] = bin();
	argv[1] = "--version";
	argv[2] = NULL;
	g_assert_cmpint(launch_test_run(argv, &out, NULL), ==, 0);
	expected = g_strdup_printf("librelaunch %s ", launch_get_version_string());
	g_assert_true(g_str_has_prefix(out, expected));
	g_assert_nonnull(strstr(out, "features:"));
}

/* an unknown verb is a usage error (exit 2), never a silent GUI start */
static void
test_unknown_verb(
	void
){
	g_autofree gchar *err = NULL;
	const gchar *argv[3];

	argv[0] = bin();
	argv[1] = "frobnicate";
	argv[2] = NULL;
	g_assert_cmpint(launch_test_run(argv, NULL, &err), ==, 2);
	g_assert_nonnull(strstr(err, "unknown command"));
}

/* the binary carries the library: nothing of ours is linked dynamically */
static void
test_static_link(
	void
){
	g_autofree gchar *out = NULL;
	g_autofree gchar *ldd = NULL;
	const gchar *argv[3];

	ldd = g_find_program_in_path("ldd");
	if (ldd == NULL)
	{
		g_test_skip("ldd is not installed");
		return;
	}
	argv[0] = ldd;
	argv[1] = bin();
	argv[2] = NULL;
	launch_test_run(argv, &out, NULL);
	g_assert_null(strstr(out, "librelaunch-"));
	g_assert_null(strstr(out, "liborm-glib"));
	g_assert_null(strstr(out, "libyaml-glib"));
	g_assert_null(strstr(out, "liblql"));
	g_assert_null(strstr(out, "libcrispy"));
}

/* --generate-yaml-config prints exactly the embedded default file */
static void
test_generate_config(
	void
){
	g_autofree gchar *out = NULL;
	g_autofree gchar *out_c = NULL;
	const gchar *argv[3];

	argv[0] = bin();
	argv[1] = "--generate-yaml-config";
	argv[2] = NULL;
	g_assert_cmpint(launch_test_run(argv, &out, NULL), ==, 0);
	g_assert_cmpstr(out, ==, launch_config_get_default_yaml());

	argv[1] = "--generate-c-config";
	g_assert_cmpint(launch_test_run(argv, &out_c, NULL), ==, 0);
	g_assert_cmpstr(out_c, ==, launch_config_get_default_c());
}

/* a missing --config file is fatal; bad values in a file only warn */
static void
test_config_option(
	void
){
	g_autofree gchar *err = NULL;
	g_autofree gchar *dir = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *out = NULL;
	const gchar *argv[6];

	argv[0] = bin();
	argv[1] = "--config";
	argv[2] = "/nonexistent/config.yaml";
	argv[3] = "--list-frontends";
	argv[4] = NULL;
	g_assert_cmpint(launch_test_run(argv, NULL, &err), ==, 1);
	g_assert_nonnull(strstr(err, "no such configuration file"));

	dir = launch_test_tmpdir();
	path = g_build_filename(dir, "c.yaml", NULL);
	g_assert_true(g_file_set_contents(path, "ui:\n  view: carousel\n", -1, NULL));
	argv[2] = path;
	g_clear_pointer(&err, g_free);
	g_assert_cmpint(launch_test_run(argv, &out, &err), ==, 0);
	g_assert_nonnull(strstr(err, "ui.view"));
	launch_test_rmdir(dir);
}

gint
main(
	gint    argc,
	gchar **argv
){
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/main/help", test_help);
	g_test_add_func("/main/license", test_license);
	g_test_add_func("/main/version", test_version);
	g_test_add_func("/main/unknown-verb", test_unknown_verb);
	g_test_add_func("/main/static-link", test_static_link);
	g_test_add_func("/main/generate-config", test_generate_config);
	g_test_add_func("/main/config-option", test_config_option);
	return g_test_run();
}
