/* launch-test-util.h - small helpers shared by the GTest suites
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Header-only so each test stays one self-contained binary.  `make tests`
 * runs every suite in a private HOME/XDG tree; these helpers never touch
 * anything outside $TMPDIR.
 */

#ifndef LAUNCH_TEST_UTIL_H
#define LAUNCH_TEST_UTIL_H

#include <librelaunch.h>
#include <glib/gstdio.h>

/*
 * launch_test_tmpdir:
 *
 * A fresh directory under $TMPDIR for one test; the caller removes it with
 * launch_test_rmdir().
 */
static inline gchar *
launch_test_tmpdir(
	void
){
	g_autoptr(GError) error = NULL;
	gchar *dir;

	dir = g_dir_make_tmp("launch-test-XXXXXX", &error);
	g_assert_no_error(error);
	return dir;
}

/*
 * launch_test_rmdir:
 *
 * Recursively removes a directory made by launch_test_tmpdir().  Refuses
 * anything outside $TMPDIR so a bug can never delete real data.
 */
static inline void
launch_test_rmdir(
	const gchar *dir
){
	g_autofree gchar *argv_dir = NULL;
	const gchar *tmp;
	gchar *argv[4];

	tmp = g_get_tmp_dir();
	g_assert_true(g_str_has_prefix(dir, tmp));
	argv_dir = g_strdup(dir);
	argv[0] = (gchar *)"rm";
	argv[1] = (gchar *)"-rf";
	argv[2] = argv_dir;
	argv[3] = NULL;
	g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL);
}

/*
 * launch_test_run:
 *
 * Runs a program (argv, NULL-terminated) and returns its exit status, with
 * stdout and stderr captured into the optional out parameters.
 */
static inline gint
launch_test_run(
	const gchar * const  *argv,
	gchar               **out,
	gchar               **err
){
	g_autoptr(GError) error = NULL;
	gint status;

	status = -1;
	g_spawn_sync(NULL, (gchar **)argv, NULL, G_SPAWN_DEFAULT, NULL, NULL, out, err, &status, &error);
	g_assert_no_error(error);
	return g_spawn_check_wait_status(status, NULL) ? 0 : (WIFEXITED(status) ? WEXITSTATUS(status) : -1);
}

#endif /* LAUNCH_TEST_UTIL_H */
