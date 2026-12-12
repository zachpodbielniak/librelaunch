/* test-cli.c - the CLI frontend, driven through the real binary
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * `make tests` gives every run a private HOME and XDG tree, so the binary
 * uses a fresh library database here.
 */

#include "launch-test-util.h"

/* runs `librelaunch ARGS...`, returns the exit status */
static gint
cli(
	gchar       **out,
	gchar       **err,
	const gchar  *first,
	...
) G_GNUC_NULL_TERMINATED;

static gint
cli(
	gchar       **out,
	gchar       **err,
	const gchar  *first,
	...
){
	GPtrArray *argv;
	const gchar *arg;
	va_list args;
	gint status;

	argv = g_ptr_array_new();
	g_ptr_array_add(argv, (gpointer)g_getenv("LAUNCH_TEST_BIN"));
	va_start(args, first);
	for (arg = first; arg != NULL; arg = va_arg(args, const gchar *))
		g_ptr_array_add(argv, (gpointer)arg);
	va_end(args);
	g_ptr_array_add(argv, NULL);
	status = launch_test_run((const gchar * const *)argv->pdata, out, err);
	g_ptr_array_free(argv, TRUE);
	return status;
}

static void
test_cli_flow(
	void
){
	g_autofree gchar *dir = NULL;
	g_autofree gchar *script = NULL;
	g_autofree gchar *out = NULL;
	g_autofree gchar *err = NULL;
	g_autofree gchar *export_path = NULL;

	if (g_getenv("LAUNCH_TEST_BIN") == NULL)
	{
		g_test_skip("LAUNCH_TEST_BIN is not set");
		return;
	}
	dir = launch_test_tmpdir();
	script = g_build_filename(dir, "game.sh", NULL);
	g_assert_true(g_file_set_contents(script, "#!/bin/sh\nexit 0\n", -1, NULL));
	g_assert_cmpint(g_chmod(script, 0755), ==, 0);

	/* add and list */
	g_assert_cmpint(cli(&out, NULL, "add", script, "--title", "Test Game", NULL), ==, 0);
	g_assert_cmpuint(strlen(out), ==, 37); /* a UUID and a newline */
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(cli(NULL, NULL, "add", "/bin/true", "--title", "Other", "--kind", "app", NULL), ==, 0);
	g_assert_cmpint(cli(NULL, NULL, "tag", "Test Game", "rpg", "co-op", NULL), ==, 0);
	g_assert_cmpint(cli(NULL, NULL, "edit", "Test Game", "--favorite", "--rating", "7", NULL), ==, 0);

	g_assert_cmpint(cli(&out, NULL, "list", "--format=fzf", NULL), ==, 0);
	g_assert_nonnull(strstr(out, "\tTest Game\t[path]\t#co-op #rpg\n"));
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(cli(&out, NULL, "list", "--format=tsv", "--kind", "app", NULL), ==, 0);
	g_assert_nonnull(strstr(out, "\tOther\tapp\tpath\t"));
	g_assert_null(strstr(out, "Test Game"));
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(cli(&out, NULL, "list", "--format=json", "--favorites", NULL), ==, 0);
	g_assert_nonnull(strstr(out, "\"rating\" : 7"));
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(cli(&out, NULL, "list", "--format=yaml", NULL), ==, 0);
	g_assert_nonnull(strstr(out, "- id: "));
	g_assert_nonnull(strstr(out, "  title: Test Game\n"));
	g_clear_pointer(&out, g_free);

	/* profiles, previews, a real launch */
	g_assert_cmpint(cli(NULL, NULL, "profile", "add", "Test Game", "hud", "-e", "DXVK_HUD=fps", "-w", "gamemode",
	                    "-a", "--fast", NULL), ==, 0);
	g_assert_cmpint(cli(&out, NULL, "launch", "Test Game", "-p", "hud", "--dry-run", NULL), ==, 0);
	g_assert_nonnull(strstr(out, "DXVK_HUD=fps gamemoderun "));
	g_assert_nonnull(strstr(out, "game.sh --fast"));
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(cli(NULL, &err, "launch", "test game", NULL), ==, 0);
	g_assert_nonnull(strstr(err, "exited with status 0"));
	g_clear_pointer(&err, g_free);
	g_assert_cmpint(cli(&out, NULL, "sessions", NULL), ==, 0);
	g_assert_nonnull(strstr(out, "exit 0\tTest Game"));
	g_clear_pointer(&out, g_free);

	/* search, query, collections */
	g_assert_cmpint(cli(&out, NULL, "search", "co-op", "--format=tsv", NULL), ==, 0);
	g_assert_nonnull(strstr(out, "Test Game"));
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(cli(NULL, NULL, "search", "zzzznothing", NULL), ==, 3);
	g_assert_cmpint(cli(&out, NULL, "query", "--format=tsv", "items | filter \"rpg\" in tags | fields title", NULL), ==,
	                0);
	g_assert_cmpstr(out, ==, "Test Game\n");
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(cli(NULL, &err, "query", "items | nope", NULL), ==, 2);
	g_clear_pointer(&err, g_free);
	g_assert_cmpint(cli(NULL, NULL, "collection", "create", "Faves", "--query", "items | filter favorite", NULL), ==, 0);
	g_assert_cmpint(cli(&out, NULL, "collection", "items", "Faves", NULL), ==, 0);
	g_assert_nonnull(strstr(out, "Test Game"));
	g_clear_pointer(&out, g_free);

	/* notes, links, metadata, show */
	g_assert_cmpint(cli(NULL, NULL, "note", "Test Game", "beat", "the", "boss", NULL), ==, 0);
	g_assert_cmpint(cli(NULL, NULL, "link", "Test Game", "https://example.org/guide", "--kind", "guide", NULL), ==, 0);
	g_assert_cmpint(cli(NULL, &err, "link", "Test Game", "javascript:alert(1)", NULL), ==, 2);
	g_clear_pointer(&err, g_free);
	g_assert_cmpint(cli(NULL, NULL, "meta", "Test Game", "developer", "Me", NULL), ==, 0);
	g_assert_cmpint(cli(&out, NULL, "meta", "Test Game", "developer", NULL), ==, 0);
	g_assert_cmpstr(out, ==, "Me\n");
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(cli(&out, NULL, "show", "Test Game", NULL), ==, 0);
	g_assert_nonnull(strstr(out, "beat the boss"));
	g_assert_nonnull(strstr(out, "tags: co-op, rpg"));
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(cli(&out, NULL, "show", "Test Game", "--command", "-p", "hud", NULL), ==, 0);
	g_assert_true(g_str_has_prefix(out, "DXVK_HUD=fps gamemoderun"));
	g_clear_pointer(&out, g_free);

	/* export, remove, import */
	export_path = g_build_filename(dir, "export.yaml", NULL);
	g_assert_cmpint(cli(NULL, NULL, "export", export_path, NULL), ==, 0);
	g_assert_cmpint(cli(NULL, &err, "remove", "Test Game", NULL), ==, 2); /* no terminal to confirm */
	g_clear_pointer(&err, g_free);
	g_assert_cmpint(cli(NULL, NULL, "remove", "Test Game", "--yes", NULL), ==, 0);
	g_assert_cmpint(cli(NULL, &err, "show", "Test Game", NULL), ==, 3);
	g_clear_pointer(&err, g_free);
	g_assert_cmpint(cli(&out, NULL, "import", export_path, NULL), ==, 0);
	g_assert_cmpstr(out, ==, "1 added, 1 updated\n");
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(cli(&out, NULL, "meta", "Test Game", "developer", NULL), ==, 0);
	g_assert_cmpstr(out, ==, "Me\n");
	g_clear_pointer(&out, g_free);

	/* usage errors and help */
	g_assert_cmpint(cli(NULL, &err, "launch", NULL), ==, 2);
	g_clear_pointer(&err, g_free);
	g_assert_cmpint(cli(&out, NULL, "help", NULL), ==, 0);
	g_assert_nonnull(strstr(out, "pick"));
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(cli(&out, NULL, "launch", "--help", NULL), ==, 0);
	g_assert_nonnull(strstr(out, "Examples:"));
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(cli(&out, NULL, "providers", NULL), ==, 0);
	g_assert_nonnull(strstr(out, "appimage"));
	launch_test_rmdir(dir);
}

gint
main(
	gint    argc,
	gchar **argv
){
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/cli/flow", test_cli_flow);
	return g_test_run();
}
