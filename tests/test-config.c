/* test-config.c - LaunchConfig: schema, YAML, write-back, config.c
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "launch-test-util.h"

/* writes @text to DIR/NAME and returns the path */
static gchar *
write_tmp(
	const gchar *dir,
	const gchar *name,
	const gchar *text
){
	g_autoptr(GError) error = NULL;
	gchar *path;

	path = g_build_filename(dir, name, NULL);
	g_file_set_contents(path, text, -1, &error);
	g_assert_no_error(error);
	return path;
}

/* the struct starts at the schema defaults; getters agree with members */
static void
test_defaults(
	void
){
	g_autoptr(LaunchConfig) config = NULL;
	g_auto(GStrv) warnings = NULL;

	config = launch_config_new();
	g_assert_cmpstr(config->ui.frontend, ==, "gtk");
	g_assert_cmpstr(config->keys.profile, ==, "doom");
	g_assert_cmpint(config->ui.card_size, ==, 180);
	g_assert_true(config->providers.steam_enabled);
	g_assert_false(config->ui.show_hidden);
	g_assert_cmpuint(g_strv_length(config->plugins.enable), ==, 0);
	g_assert_cmpstr(config->providers.appimage_dirs[0], ==, "~/Applications");
	g_assert_cmpstr(config->metadata.sources[0], ==, "steamgriddb");

	g_assert_cmpstr(launch_config_get_string(config, "ui.theme"), ==, config->ui.theme);
	g_assert_cmpint(launch_config_get_int(config, "ui.card_size"), ==, 180);
	g_assert_true(launch_config_get_boolean(config, "library.scan_on_start"));
	g_assert_cmpstr(launch_config_get_string_list(config, "metadata.sources")[1], ==, "steam");

	warnings = launch_config_get_warnings(config);
	g_assert_cmpuint(g_strv_length(warnings), ==, 0);
	g_assert_null(launch_config_get_path(config));
}

/* a file overrides defaults; bad values warn and keep defaults */
static void
test_load_and_warnings(
	void
){
	g_autofree gchar *dir = NULL;
	g_autofree gchar *path = NULL;
	g_autoptr(LaunchConfig) config = NULL;
	g_autoptr(GError) error = NULL;
	g_auto(GStrv) warnings = NULL;
	g_autofree gchar *joined = NULL;

	dir = launch_test_tmpdir();
	path = write_tmp(dir, "config.yaml",
		"ui:\n"
		"  theme: nord\n"
		"  card_size: 9000\n"           /* out of range */
		"  view: carousel\n"            /* not a choice */
		"  show_hidden: true\n"
		"keys:\n"
		"  profile: vim\n"
		"  bindings: not-a-list\n"      /* wrong shape */
		"providers:\n"
		"  appimage:\n"
		"    dirs: [/opt/apps, ~/games]\n"
		"future_section:\n"             /* unknown, kept */
		"  anything: 1\n");
	config = launch_config_load(path, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(launch_config_get_path(config), ==, path);

	g_assert_cmpstr(config->ui.theme, ==, "nord");
	g_assert_cmpint(config->ui.card_size, ==, 180);
	g_assert_cmpstr(config->ui.view, ==, "grid");
	g_assert_true(config->ui.show_hidden);
	g_assert_cmpstr(config->keys.profile, ==, "vim");
	g_assert_cmpuint(g_strv_length(config->keys.bindings), ==, 0);
	g_assert_cmpstr(config->providers.appimage_dirs[0], ==, "/opt/apps");
	g_assert_cmpstr(config->providers.appimage_dirs[1], ==, "~/games");

	warnings = launch_config_get_warnings(config);
	joined = g_strjoinv("\n", warnings);
	g_assert_nonnull(strstr(joined, "ui.card_size"));
	g_assert_nonnull(strstr(joined, "ui.view"));
	g_assert_nonnull(strstr(joined, "keys.bindings"));
	g_assert_nonnull(strstr(joined, "unknown option \"future_section\""));

	/* a document that is not a mapping, or does not parse, is an error */
	g_clear_object(&config);
	g_free(path);
	path = write_tmp(dir, "bad.yaml", "- just\n- a list\n");
	config = launch_config_load(path, &error);
	g_assert_null(config);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG);
	g_clear_error(&error);

	/* an explicit file must exist */
	config = launch_config_load("/nonexistent/librelaunch.yaml", &error);
	g_assert_null(config);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND);
	launch_test_rmdir(dir);
}

/* records the detail of every ::changed emission */
static void
on_changed(
	LaunchConfig *config,
	const gchar  *key,
	gpointer      user_data
){
	(void)config;
	g_ptr_array_add(user_data, g_strdup(key));
}

/* setters validate, emit detailed signals, and only touch what they set */
static void
test_setters(
	void
){
	g_autoptr(LaunchConfig) config = NULL;
	g_autoptr(GPtrArray) changes = NULL;
	g_autoptr(GError) error = NULL;
	const gchar *list[] = { "gamemode", "mangohud", NULL };

	config = launch_config_new();
	changes = g_ptr_array_new_with_free_func(g_free);
	g_signal_connect(config, "changed::ui.theme", G_CALLBACK(on_changed), changes);
	g_signal_connect(config, "changed::launch.default_wrappers", G_CALLBACK(on_changed), changes);

	g_assert_true(launch_config_set_string(config, "ui.theme", "dracula", &error));
	g_assert_no_error(error);
	g_assert_cmpstr(config->ui.theme, ==, "dracula");
	g_assert_true(launch_config_set_string_list(config, "launch.default_wrappers", list, &error));
	g_assert_cmpstr(config->launch.default_wrappers[1], ==, "mangohud");
	g_assert_true(launch_config_set_boolean(config, "ui.animations", FALSE, &error));
	g_assert_false(config->ui.animations);
	g_assert_cmpuint(changes->len, ==, 2); /* only the connected details */

	/* invalid values change nothing */
	g_assert_false(launch_config_set_int(config, "ui.card_size", 5, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG);
	g_clear_error(&error);
	g_assert_cmpint(config->ui.card_size, ==, 180);
	g_assert_false(launch_config_set_string(config, "ui.view", "carousel", &error));
	g_clear_error(&error);
	g_assert_false(launch_config_set_string(config, "ui.card_size", "big", &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
	g_clear_error(&error);
	g_assert_false(launch_config_set_from_text(config, "no.such.key", "1", &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND);
	g_clear_error(&error);
	g_assert_false(launch_config_set_string(config, "ui.font", "bad\001font", &error));
	g_clear_error(&error);

	/* text setter for the control socket and CLI */
	g_assert_true(launch_config_set_from_text(config, "ui.card_size", "240", &error));
	g_assert_cmpint(config->ui.card_size, ==, 240);
	g_assert_true(launch_config_set_from_text(config, "plugins.dirs", "/a, /b", &error));
	g_assert_cmpstr(config->plugins.dirs[1], ==, "/b");
	g_assert_true(launch_config_set_from_text(config, "plugins.dirs", "", &error));
	g_assert_cmpuint(g_strv_length(config->plugins.dirs), ==, 0);

	g_assert_true(launch_config_needs_confirmation("plugins.enable"));
	g_assert_false(launch_config_needs_confirmation("ui.theme"));
}

/* a save keeps the user's comments and unknown keys; reload round-trips */
static void
test_save_preserves(
	void
){
	g_autofree gchar *dir = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *text = NULL;
	g_autoptr(LaunchConfig) config = NULL;
	g_autoptr(LaunchConfig) again = NULL;
	g_autoptr(GError) error = NULL;

	dir = launch_test_tmpdir();
	path = write_tmp(dir, "config.yaml",
		"# my launcher settings\n"
		"ui:\n"
		"  # I like nord\n"
		"  theme: nord\n"
		"custom_plugin_data:\n"
		"  keep: me\n");
	config = launch_config_load(path, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(launch_config_get_save_path(config), ==, path);

	g_assert_true(launch_config_set_string(config, "ui.theme", "gruvbox-dark", &error));
	g_assert_true(launch_config_set_string(config, "keys.profile", "emacs", &error));
	g_assert_true(launch_config_save(config, &error));
	g_assert_no_error(error);

	g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
	g_assert_nonnull(strstr(text, "my launcher settings"));
	g_assert_nonnull(strstr(text, "I like nord"));
	g_assert_nonnull(strstr(text, "theme: gruvbox-dark"));
	g_assert_nonnull(strstr(text, "keep: me"));
	/* a newly written key carries its schema documentation */
	g_assert_nonnull(strstr(text, "Keybinding profile"));

	again = launch_config_load(path, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(again->ui.theme, ==, "gruvbox-dark");
	g_assert_cmpstr(again->keys.profile, ==, "emacs");

	/* a file edited on disk since loading is not overwritten */
	g_free(text);
	text = g_strdup("ui:\n  theme: light\n");
	g_assert_true(g_file_set_contents(path, text, -1, NULL));
	g_assert_true(launch_config_set_string(config, "ui.theme", "dark", &error));
	g_assert_false(launch_config_save(config, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFLICT);
	launch_test_rmdir(dir);
}

/* defaults save to the user's file, created with its directory */
static void
test_save_creates_user_file(
	void
){
	g_autoptr(LaunchConfig) config = NULL;
	g_autoptr(LaunchConfig) again = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *user = NULL;
	GStatBuf st;

	user = launch_config_get_user_path();
	g_assert_false(g_file_test(user, G_FILE_TEST_EXISTS));
	config = launch_config_load(NULL, &error);
	g_assert_no_error(error);
	g_assert_null(launch_config_get_path(config));
	g_assert_cmpstr(launch_config_get_save_path(config), ==, user);

	g_assert_true(launch_config_set_string(config, "ui.view", "list", &error));
	g_assert_true(launch_config_save(config, &error));
	g_assert_no_error(error);
	g_assert_cmpint(g_stat(user, &st), ==, 0);
	g_assert_cmpint(st.st_mode & 0777, ==, 0600);

	/* now found by the search path */
	again = launch_config_load(NULL, &error);
	g_assert_cmpstr(launch_config_get_path(again), ==, user);
	g_assert_cmpstr(again->ui.view, ==, "list");
	g_assert_cmpstr(again->ui.theme, ==, "catppuccin-mocha");
	g_assert_cmpint(g_remove(user), ==, 0);
}

/* $LAUNCH_CONFIG wins over the user file */
static void
test_search_path(
	void
){
	g_autofree gchar *dir = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *found = NULL;

	dir = launch_test_tmpdir();
	path = write_tmp(dir, "env.yaml", "ui:\n  theme: light\n");
	g_setenv("LAUNCH_CONFIG", path, TRUE);
	found = launch_config_find_path();
	g_assert_cmpstr(found, ==, path);
	g_unsetenv("LAUNCH_CONFIG");
	launch_test_rmdir(dir);
}

/* the checked-in generated files match the schema, and are embedded */
static void
test_no_drift(
	void
){
	const gchar *srcdir;
	struct { const gchar *file; gchar *(*render)(void); } files[] = {
		{ "data/default-config.yaml", launch_config_schema_render_yaml },
		{ "data/default-config.c", launch_config_schema_render_c },
		{ "docs/configuration/options.org", launch_config_schema_render_org },
	};
	guint i;

	srcdir = g_getenv("LAUNCH_TEST_SRCDIR");
	if (srcdir == NULL)
	{
		g_test_skip("LAUNCH_TEST_SRCDIR is not set");
		return;
	}
	for (i = 0; i < G_N_ELEMENTS(files); i++)
	{
		g_autofree gchar *path = NULL;
		g_autofree gchar *on_disk = NULL;
		g_autofree gchar *rendered = NULL;

		path = g_build_filename(srcdir, files[i].file, NULL);
		g_assert_true(g_file_get_contents(path, &on_disk, NULL, NULL));
		rendered = files[i].render();
		if (g_strcmp0(on_disk, rendered) != 0)
			g_error("%s is out of date with the schema: run `make config-files`", files[i].file);
	}

	/* what --generate-yaml-config prints is exactly the generated file */
	{
		g_autofree gchar *rendered = launch_config_schema_render_yaml();
		g_autofree gchar *rendered_c = launch_config_schema_render_c();

		g_assert_cmpstr(launch_config_get_default_yaml(), ==, rendered);
		g_assert_cmpstr(launch_config_get_default_c(), ==, rendered_c);
	}
}

/* every key round-trips through the generic text accessors */
static void
test_every_key(
	void
){
	g_autoptr(LaunchConfig) config = NULL;
	g_auto(GStrv) keys = NULL;
	guint i;

	config = launch_config_new();
	keys = launch_config_schema_list_keys();
	g_assert_cmpuint(g_strv_length(keys), >, 40);
	for (i = 0; keys[i] != NULL; i++)
	{
		g_autoptr(GError) error = NULL;
		g_autofree gchar *text = NULL;
		g_autofree gchar *after = NULL;

		text = launch_config_get_value_text(config, keys[i]);
		g_assert_nonnull(text);
		if (!launch_config_set_from_text(config, keys[i], text, &error))
			g_error("%s: default \"%s\" does not set back: %s", keys[i], text, error->message);
		after = launch_config_get_value_text(config, keys[i]);
		g_assert_cmpstr(text, ==, after);
	}
	g_assert_cmpuint(launch_config_validate(config), ==, 0);
}

/* a real config.c, compiled by crispy, edits the shared struct */
static void
test_c_config(
	void
){
	g_autofree gchar *dir = NULL;
	g_autofree gchar *good = NULL;
	g_autofree gchar *no_entry = NULL;
	g_autofree gchar *broken = NULL;
	g_autofree gchar *gcc = NULL;
	g_autoptr(LaunchConfig) config = NULL;
	g_autoptr(GError) error = NULL;
	g_auto(GStrv) warnings = NULL;

	gcc = g_find_program_in_path("gcc");
	if (gcc == NULL)
	{
		g_test_skip("gcc is not installed");
		return;
	}
	dir = launch_test_tmpdir();
	good = write_tmp(dir, "config.c",
		"#include <librelaunch.h>\n"
		"#include <gmodule.h>\n"
		"G_MODULE_EXPORT gboolean\n"
		"launch_config_init(LaunchConfig *config)\n"
		"{\n"
		"\tLAUNCH_CONFIG_SET_STRING(config->ui.theme, \"tokyo-night\");\n"
		"\tLAUNCH_CONFIG_SET_STRV(config->launch.default_wrappers, \"gamemode\", NULL);\n"
		"\tconfig->ui.card_size = 99999;\n"   /* invalid: reset by validate */
		"\tconfig->providers.steam_enabled = FALSE;\n"
		"\treturn TRUE;\n"
		"}\n");
	config = launch_config_new();
	g_assert_true(launch_config_apply_c_file(config, good, FALSE, &error));
	g_assert_no_error(error);
	g_assert_cmpstr(config->ui.theme, ==, "tokyo-night");
	g_assert_cmpstr(config->launch.default_wrappers[0], ==, "gamemode");
	g_assert_false(config->providers.steam_enabled);
	g_assert_cmpint(config->ui.card_size, ==, 180);
	warnings = launch_config_get_warnings(config);
	g_assert_cmpuint(g_strv_length(warnings), ==, 1);

	/* C changes never reach the YAML document */
	{
		g_autofree gchar *yaml = launch_config_to_yaml(config, NULL);
		g_assert_null(strstr(yaml, "theme: tokyo-night"));
		g_assert_nonnull(strstr(yaml, "theme: catppuccin-mocha"));
	}

	/* the cache is reused: a second apply needs no compiler run */
	g_assert_true(launch_config_apply_c_file(config, good, FALSE, &error));

	/* a file without the entry point leaves the config alone */
	no_entry = write_tmp(dir, "no-entry.c", "int launch_something_else(void) { return 1; }\n");
	g_assert_false(launch_config_apply_c_file(config, no_entry, FALSE, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG);
	g_clear_error(&error);

	/* a compile error is reported, with the compiler's message */
	broken = write_tmp(dir, "broken.c", "this is not C\n");
	g_assert_false(launch_config_apply_c_file(config, broken, FALSE, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG);
	g_assert_nonnull(strstr(error->message, "does not compile"));
	g_assert_cmpstr(config->ui.theme, ==, "tokyo-night");
	launch_test_rmdir(dir);
}

/* the generated template itself compiles and changes nothing */
static void
test_c_template_compiles(
	void
){
	g_autofree gchar *dir = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *gcc = NULL;
	g_autoptr(LaunchConfig) config = NULL;
	g_autoptr(LaunchConfig) pristine = NULL;
	g_autoptr(GError) error = NULL;
	g_auto(GStrv) keys = NULL;
	guint i;

	gcc = g_find_program_in_path("gcc");
	if (gcc == NULL)
	{
		g_test_skip("gcc is not installed");
		return;
	}
	dir = launch_test_tmpdir();
	path = write_tmp(dir, "config.c", launch_config_get_default_c());
	config = launch_config_new();
	pristine = launch_config_new();
	g_assert_true(launch_config_apply_c_file(config, path, FALSE, &error));
	g_assert_no_error(error);
	keys = launch_config_schema_list_keys();
	for (i = 0; keys[i] != NULL; i++)
	{
		g_autofree gchar *a = launch_config_get_value_text(config, keys[i]);
		g_autofree gchar *b = launch_config_get_value_text(pristine, keys[i]);
		g_assert_cmpstr(a, ==, b);
	}
	launch_test_rmdir(dir);
}

gint
main(
	gint    argc,
	gchar **argv
){
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/config/defaults", test_defaults);
	g_test_add_func("/config/load-and-warnings", test_load_and_warnings);
	g_test_add_func("/config/setters", test_setters);
	g_test_add_func("/config/save-preserves", test_save_preserves);
	g_test_add_func("/config/save-creates-user-file", test_save_creates_user_file);
	g_test_add_func("/config/search-path", test_search_path);
	g_test_add_func("/config/no-drift", test_no_drift);
	g_test_add_func("/config/every-key", test_every_key);
	g_test_add_func("/config/c-config", test_c_config);
	g_test_add_func("/config/c-template-compiles", test_c_template_compiles);
	return g_test_run();
}
