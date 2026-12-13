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

	/* random: the never played first; filters; nothing to pick; usage */
	g_assert_cmpint(cli(&out, NULL, "random", "--format=tsv", NULL), ==, 0);
	g_assert_nonnull(strstr(out, "\tOther\tapp\t"));
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(cli(&out, NULL, "random", "--kind", "game", "--format=tsv", NULL), ==, 0);
	g_assert_nonnull(strstr(out, "\tTest Game\t"));
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(cli(NULL, &err, "random", "--tag", "nothing-has-this", NULL), ==, 3);
	g_clear_pointer(&err, g_free);
	g_assert_cmpint(cli(NULL, &err, "random", "--kind", "bogus", NULL), ==, 2);
	g_clear_pointer(&err, g_free);
	g_assert_cmpint(cli(NULL, &err, "random", "extra", NULL), ==, 2);
	g_clear_pointer(&err, g_free);

	/* stats: org for notes, json, usage */
	g_assert_cmpint(cli(&out, NULL, "stats", "--format", "org", NULL), ==, 0);
	g_assert_true(g_str_has_prefix(out, "* Playtime ["));
	g_assert_nonnull(strstr(out, "** By week"));
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(cli(&out, NULL, "stats", "--format=json", "--weeks", "4", NULL), ==, 0);
	g_assert_nonnull(strstr(out, "\"weeks\""));
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(cli(NULL, &err, "stats", "--weeks", "0", NULL), ==, 2);
	g_clear_pointer(&err, g_free);

	/* health: nothing wrong with the games' launches; no covers; usage */
	g_assert_cmpint(cli(&out, NULL, "health", "--format=tsv", NULL), ==, 0);
	g_assert_nonnull(strstr(out, "no-cover\t"));
	g_assert_null(strstr(out, "cannot-launch"));
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(cli(&out, &err, "health", "--kind", "duplicate", NULL), ==, 0);
	g_assert_cmpstr(out, ==, "");
	g_assert_nonnull(strstr(err, "No problems found."));
	g_clear_pointer(&out, g_free);
	g_clear_pointer(&err, g_free);
	g_assert_cmpint(cli(NULL, &err, "health", "--kind", "bogus", NULL), ==, 2);
	g_clear_pointer(&err, g_free);

	/* art: a local file becomes the cover; usage (no listing: no network here) */
	{
		g_autofree gchar *image = g_build_filename(dir, "cover.png", NULL);

		g_assert_true(g_file_set_contents(image, "png", -1, NULL));
		g_assert_cmpint(cli(&out, NULL, "art", "Test Game", "--set", image, NULL), ==, 0);
		g_assert_cmpstr(g_strstrip(out), ==, image);
		g_clear_pointer(&out, g_free);
		g_assert_cmpint(cli(&out, NULL, "health", "--kind", "no-cover", "--format=tsv", NULL), ==, 0);
		g_assert_null(strstr(out, "Test Game"));
		g_clear_pointer(&out, g_free);
	}
	g_assert_cmpint(cli(NULL, &err, "art", "Test Game", "--kind", "bogus", NULL), ==, 2);
	g_clear_pointer(&err, g_free);
	g_assert_cmpint(cli(NULL, &err, "art", "Test Game", "--set", "not a thing", NULL), ==, 2);
	g_clear_pointer(&err, g_free);
	g_assert_cmpint(cli(NULL, &err, "art", "No Such Game", NULL), ==, 3);
	g_clear_pointer(&err, g_free);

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

/* saves: paths by hand, backups of several items, list, restore, prune, delete */
static void
test_cli_saves(
	void
){
	g_autofree gchar *dir = NULL;
	g_autofree gchar *saves_a = NULL;
	g_autofree gchar *saves_b = NULL;
	g_autofree gchar *slot = NULL;
	g_autofree gchar *out = NULL;
	g_autofree gchar *err = NULL;
	g_autofree gchar *text = NULL;

	if (g_getenv("LAUNCH_TEST_BIN") == NULL)
	{
		g_test_skip("LAUNCH_TEST_BIN is not set");
		return;
	}
	dir = launch_test_tmpdir();
	saves_a = g_build_filename(dir, "alpha-saves", NULL);
	saves_b = g_build_filename(dir, "beta-saves", NULL);
	slot = g_build_filename(saves_a, "slot.sav", NULL);
	g_assert_cmpint(g_mkdir_with_parents(saves_a, 0700), ==, 0);
	g_assert_cmpint(g_mkdir_with_parents(saves_b, 0700), ==, 0);
	g_assert_true(g_file_set_contents(slot, "first", -1, NULL));
	{
		g_autofree gchar *b = g_build_filename(saves_b, "b.dat", NULL);

		g_assert_true(g_file_set_contents(b, "beta", -1, NULL));
	}
	/* a local (empty) manifest: nothing is downloaded */
	{
		g_autofree gchar *manifest = g_build_filename(dir, "manifest.yaml", NULL);
		g_autofree gchar *config = g_build_filename(dir, "config.yaml", NULL);
		g_autofree gchar *yaml = g_strdup_printf("saves:\n  manifest: %s\n", manifest);

		g_assert_true(g_file_set_contents(manifest, "{}\n", -1, NULL));
		g_assert_true(g_file_set_contents(config, yaml, -1, NULL));
		g_setenv("LAUNCH_CONFIG", config, TRUE);
	}
	g_assert_cmpint(cli(NULL, NULL, "add", "/bin/sleep", "--title", "Save Alpha", NULL), ==, 0);
	g_assert_cmpint(cli(NULL, NULL, "add", "/bin/cat", "--title", "Save Beta", NULL), ==, 0);

	/* no location: not found, with a hint */
	g_assert_cmpint(cli(NULL, &err, "saves", "backup", "Save Alpha", NULL), ==, 3);
	g_clear_pointer(&err, g_free);
	g_assert_cmpint(cli(NULL, &err, "saves", "path", "Save Alpha", "add", "relative", NULL), ==, 2);
	g_clear_pointer(&err, g_free);
	g_assert_cmpint(cli(NULL, NULL, "saves", "path", "Save Alpha", "add", saves_a, NULL), ==, 0);
	g_assert_cmpint(cli(NULL, NULL, "saves", "path", "Save Beta", "add", saves_b, NULL), ==, 0);
	g_assert_cmpint(cli(&out, NULL, "saves", "locate", "Save Alpha", "Save Beta", NULL), ==, 0);
	g_assert_nonnull(strstr(out, saves_a));
	g_assert_nonnull(strstr(out, saves_b));
	g_clear_pointer(&out, g_free);

	/* both at once, as zip */
	g_assert_cmpint(cli(&out, NULL, "saves", "backup", "Save Alpha", "Save Beta", "--format=zip", NULL), ==, 0);
	g_assert_nonnull(strstr(out, "Save Alpha\tbacked up\t1 file"));
	g_assert_nonnull(strstr(out, ".zip"));
	g_clear_pointer(&out, g_free);
	/* --all --changed: nothing changed */
	g_assert_cmpint(cli(&out, NULL, "saves", "backup", "--all", "--changed", NULL), ==, 0);
	g_assert_nonnull(strstr(out, "unchanged"));
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(cli(&out, NULL, "saves", "list", NULL), ==, 0);
	g_assert_nonnull(strstr(out, "Save Alpha"));
	g_assert_nonnull(strstr(out, "Save Beta"));
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(cli(&out, NULL, "query", "backups | filter format == \"zip\"", "--format=tsv", NULL), ==, 0);
	{
		g_auto(GStrv) rows = g_strsplit(out, "\n", -1);

		g_assert_cmpuint(g_strv_length(rows), >=, 3);
	}
	g_clear_pointer(&out, g_free);

	/* restore (dry run, then for real without the safety backup) */
	g_assert_true(g_file_set_contents(slot, "second", -1, NULL));
	g_assert_cmpint(cli(&out, NULL, "saves", "restore", "Save Alpha", "--dry-run", NULL), ==, 0);
	g_assert_nonnull(strstr(out, "would restore"));
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(cli(&out, NULL, "saves", "restore", "Save Alpha", "--no-safety", NULL), ==, 0);
	g_assert_true(g_file_get_contents(slot, &text, NULL, NULL));
	g_assert_cmpstr(text, ==, "first");
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(cli(NULL, &err, "saves", "restore", "Save Alpha", "--backup", "99999", NULL), ==, 3);
	g_clear_pointer(&err, g_free);

	/* delete and unknown actions */
	g_assert_cmpint(cli(NULL, &err, "saves", "delete", "99999", NULL), ==, 3);
	g_clear_pointer(&err, g_free);
	g_assert_cmpint(cli(NULL, &err, "saves", "nonsense", NULL), ==, 2);
	g_clear_pointer(&err, g_free);
	g_unsetenv("LAUNCH_CONFIG");
	launch_test_rmdir(dir);
}

/* gowl: status and an item's rule */
static void
test_cli_gowl(
	void
){
	g_autofree gchar *out = NULL;
	g_autofree gchar *err = NULL;

	if (g_getenv("LAUNCH_TEST_BIN") == NULL)
	{
		g_test_skip("LAUNCH_TEST_BIN is not set");
		return;
	}
	g_assert_cmpint(cli(NULL, NULL, "add", "/bin/date", "--title", "Window Game", "--kind", "game", NULL), ==, 0);
	g_assert_cmpint(cli(&out, NULL, "gowl", "status", NULL), ==, 0);
	g_assert_nonnull(strstr(out, "socket\t"));
	/* the test run's runtime directory has no gowl */
	g_assert_nonnull(strstr(out, "running\tno"));
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(cli(&out, NULL, "gowl", "rule", "Window Game", "tag=9", "fullscreen=yes", "monitor=DP-2", NULL), ==, 0);
	g_assert_nonnull(strstr(out, "rule\ttag=9\tmonitor=DP-2\tfullscreen=yes\tfloating=default"));
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(cli(&out, NULL, "gowl", "rules", NULL), ==, 0);
	g_assert_nonnull(strstr(out, "Window Game\ttag=9"));
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(cli(NULL, &err, "gowl", "rule", "Window Game", "tag=99", NULL), ==, 2);
	g_clear_pointer(&err, g_free);
	g_assert_cmpint(cli(NULL, &err, "gowl", "rule", "Window Game", "colour=blue", NULL), ==, 2);
	g_clear_pointer(&err, g_free);
	g_assert_cmpint(cli(&out, NULL, "gowl", "rule", "Window Game", "--clear", NULL), ==, 0);
	g_assert_nonnull(strstr(out, "rule\ttag=0\tmonitor=-\tfullscreen=default"));
}

gint
main(
	gint    argc,
	gchar **argv
){
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/cli/flow", test_cli_flow);
	g_test_add_func("/cli/saves", test_cli_saves);
	g_test_add_func("/cli/gowl", test_cli_gowl);
	return g_test_run();
}
