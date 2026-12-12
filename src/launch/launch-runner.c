/* launch-runner.c - Wine, Proton and umu-launcher runners
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A runner turns a Windows program's command into one that runs it:
 *
 *   wine, wine:NAME     WINEPREFIX=PREFIX  WINE EXE ARGS
 *   proton:NAME         STEAM_COMPAT_DATA_PATH=PREFIX ... PROTON run EXE ARGS
 *   umu, umu:PROTON     WINEPREFIX=PREFIX GAMEID=umu-default [PROTONPATH=...] umu-run EXE ARGS
 *
 * Every item gets its own prefix under `providers.wine.prefixes` (default
 * $XDG_DATA_HOME/librelaunch/prefixes/ITEM-ID), created on first use.
 * Wine builds are found in `providers.wine.runner_dirs` (NAME/bin/wine),
 * Proton builds there and in every Steam library (NAME/proton).
 */

#include <string.h>

#include "librelaunch.h"

G_DEFINE_ENUM_TYPE(LaunchRunnerKind, launch_runner_kind,
	G_DEFINE_ENUM_VALUE(LAUNCH_RUNNER_WINE, "wine"),
	G_DEFINE_ENUM_VALUE(LAUNCH_RUNNER_PROTON, "proton"),
	G_DEFINE_ENUM_VALUE(LAUNCH_RUNNER_UMU, "umu"))

G_DEFINE_BOXED_TYPE(LaunchRunner, launch_runner, launch_runner_copy, launch_runner_free)

static LaunchRunner *
runner_new(
	const gchar      *id,
	LaunchRunnerKind  kind,
	const gchar      *name,
	const gchar      *path
){
	LaunchRunner *runner = g_new0(LaunchRunner, 1);

	runner->id = g_strdup(id);
	runner->kind = kind;
	runner->name = g_strdup(name);
	runner->path = g_strdup(path);
	return runner;
}

/**
 * launch_runner_copy:
 * @runner: a runner
 *
 * Returns: (transfer full): a copy
 */
LaunchRunner *
launch_runner_copy(
	const LaunchRunner *runner
){
	g_return_val_if_fail(runner != NULL, NULL);
	return runner_new(runner->id, runner->kind, runner->name, runner->path);
}

/**
 * launch_runner_free:
 * @runner: (nullable): a runner
 */
void
launch_runner_free(
	LaunchRunner *runner
){
	if (runner == NULL)
		return;
	g_free(runner->id);
	g_free(runner->name);
	g_free(runner->path);
	g_free(runner);
}

/* directories that may hold Wine or Proton builds, expanded */
static GPtrArray *
runner_dirs(
	LaunchConfig *config,
	gboolean      with_steam
){
	GPtrArray *dirs = g_ptr_array_new_with_free_func(g_free);
	guint i;

	for (i = 0; config->providers.wine_runner_dirs != NULL && config->providers.wine_runner_dirs[i] != NULL; i++)
		g_ptr_array_add(dirs, launch_config_expand_path(config->providers.wine_runner_dirs[i]));
	if (with_steam)
	{
		g_autofree gchar *root = launch_steam_get_root(config);

		if (root != NULL)
		{
			g_auto(GStrv) libraries = launch_steam_list_libraries(root);

			g_ptr_array_add(dirs, g_build_filename(root, "compatibilitytools.d", NULL));
			for (i = 0; libraries[i] != NULL; i++)
				g_ptr_array_add(dirs, g_build_filename(libraries[i], "steamapps", "common", NULL));
		}
	}
	return dirs;
}

/* adds the Wine and Proton builds directly inside @dir */
static void
scan_dir(
	GPtrArray   *runners,
	GHashTable  *seen,
	const gchar *dir
){
	g_autoptr(GDir) handle = g_dir_open(dir, 0, NULL);
	g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func(g_free);
	const gchar *name;
	guint i;

	while (handle != NULL && (name = g_dir_read_name(handle)) != NULL)
		g_ptr_array_add(names, g_strdup(name));
	g_ptr_array_sort_values(names, (GCompareFunc)g_strcmp0);
	for (i = 0; i < names->len; i++)
	{
		const gchar *entry = g_ptr_array_index(names, i);
		g_autofree gchar *wine = g_build_filename(dir, entry, "bin", "wine", NULL);
		g_autofree gchar *proton = g_build_filename(dir, entry, "proton", NULL);
		g_autofree gchar *id = NULL;

		if (g_file_test(proton, G_FILE_TEST_IS_EXECUTABLE))
		{
			id = g_strdup_printf("proton:%s", entry);
			if (g_hash_table_add(seen, g_strdup(id)))
				g_ptr_array_add(runners, runner_new(id, LAUNCH_RUNNER_PROTON, entry, proton));
		}
		else if (g_file_test(wine, G_FILE_TEST_IS_EXECUTABLE))
		{
			id = g_strdup_printf("wine:%s", entry);
			if (g_hash_table_add(seen, g_strdup(id)))
				g_ptr_array_add(runners, runner_new(id, LAUNCH_RUNNER_WINE, entry, wine));
		}
	}
}

/**
 * launch_runner_list:
 * @config: the configuration
 *
 * Every runner found: the system's `wine`, Wine builds in
 * `providers.wine.runner_dirs`, Proton builds there and in Steam's
 * libraries, and `umu-run`.
 *
 * Returns: (transfer container) (element-type LaunchRunner): the runners;
 *   unref the array, which frees them
 */
GPtrArray *
launch_runner_list(
	LaunchConfig *config
){
	g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	g_autoptr(GPtrArray) dirs = NULL;
	g_autofree gchar *wine = NULL;
	g_autofree gchar *umu = NULL;
	GPtrArray *runners;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(config), NULL);
	runners = g_ptr_array_new_with_free_func((GDestroyNotify)launch_runner_free);
	wine = g_find_program_in_path("wine");
	if (wine != NULL)
		g_ptr_array_add(runners, runner_new("wine", LAUNCH_RUNNER_WINE, "Wine (system)", wine));
	umu = g_find_program_in_path("umu-run");
	if (umu != NULL)
		g_ptr_array_add(runners, runner_new("umu", LAUNCH_RUNNER_UMU, "umu-launcher", umu));
	dirs = runner_dirs(config, TRUE);
	for (i = 0; i < dirs->len; i++)
		scan_dir(runners, seen, g_ptr_array_index(dirs, i));
	return runners;
}

/**
 * launch_runner_resolve:
 * @config: the configuration
 * @spec: a runner as a profile names it: wine, wine:NAME (or a path to a
 *   wine binary), proton (the newest found), proton:NAME (or a path to a
 *   Proton directory), umu, umu:PROTON
 * @error: return location for a #GError
 *
 * Returns: (transfer full) (nullable): the runner; for umu:PROTON its
 *   @name is PROTON
 */
LaunchRunner *
launch_runner_resolve(
	LaunchConfig  *config,
	const gchar   *spec,
	GError       **error
){
	g_autoptr(GPtrArray) runners = NULL;
	const gchar *colon;
	const gchar *arg;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(config), NULL);
	g_return_val_if_fail(spec != NULL, NULL);
	colon = strchr(spec, ':');
	arg = colon != NULL ? colon + 1 : NULL;

	/* umu: the launcher, with an optional Proton for PROTONPATH */
	if (g_str_has_prefix(spec, "umu") && (spec[3] == '\0' || spec[3] == ':'))
	{
		g_autofree gchar *umu = g_find_program_in_path("umu-run");

		if (umu == NULL)
		{
			g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "umu-run is not installed");
			return NULL;
		}
		return runner_new(spec, LAUNCH_RUNNER_UMU, arg != NULL ? arg : "", umu);
	}

	/* a path given directly */
	if (arg != NULL && g_path_is_absolute(arg))
	{
		g_autofree gchar *path = NULL;

		if (g_str_has_prefix(spec, "proton:"))
			path = g_file_test(arg, G_FILE_TEST_IS_DIR) ? g_build_filename(arg, "proton", NULL) : g_strdup(arg);
		else if (g_str_has_prefix(spec, "wine:"))
			path = g_file_test(arg, G_FILE_TEST_IS_DIR) ? g_build_filename(arg, "bin", "wine", NULL) : g_strdup(arg);
		if (path != NULL && g_file_test(path, G_FILE_TEST_IS_EXECUTABLE))
		{
			g_autofree gchar *name = g_path_get_basename(arg);

			return runner_new(spec, g_str_has_prefix(spec, "proton:") ? LAUNCH_RUNNER_PROTON : LAUNCH_RUNNER_WINE,
			                  name, path);
		}
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "runner \"%s\": %s is not executable", spec,
		            path != NULL ? path : arg);
		return NULL;
	}

	runners = launch_runner_list(config);
	if (g_strcmp0(spec, "proton") == 0)
	{
		/* the newest by name: Proton 9.0 after 8.0, GE-Proton9-20 after 9-1 */
		LaunchRunner *best = NULL;

		for (i = 0; i < runners->len; i++)
		{
			LaunchRunner *r = g_ptr_array_index(runners, i);

			if (r->kind == LAUNCH_RUNNER_PROTON && (best == NULL || g_utf8_collate(r->name, best->name) > 0))
				best = r;
		}
		if (best != NULL)
			return launch_runner_copy(best);
	}
	for (i = 0; i < runners->len; i++)
	{
		LaunchRunner *r = g_ptr_array_index(runners, i);

		if (g_strcmp0(r->id, spec) == 0)
			return launch_runner_copy(r);
	}
	g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND,
	            "no runner \"%s\" (see `librelaunch runners`; wine, wine:NAME, proton, proton:NAME, umu, umu:PROTON)",
	            spec);
	return NULL;
}

/**
 * launch_runner_get_prefix:
 * @config: the configuration
 * @item: an item
 *
 * Returns: (transfer full): the item's own Wine prefix (not created)
 */
gchar *
launch_runner_get_prefix(
	LaunchConfig *config,
	LaunchItem   *item
){
	g_autofree gchar *base = NULL;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(config), NULL);
	g_return_val_if_fail(LAUNCH_IS_ITEM(item), NULL);
	if (config->providers.wine_prefixes != NULL && *config->providers.wine_prefixes != '\0')
		base = launch_config_expand_path(config->providers.wine_prefixes);
	else
		base = g_build_filename(g_get_user_data_dir(), "librelaunch", "prefixes", NULL);
	return g_build_filename(base, launch_item_get_id(item), NULL);
}

/* sets @name unless the profile already did */
static void
default_env(
	LaunchCommand *command,
	const gchar   *name,
	const gchar   *value
){
	if (launch_command_get_env(command, name) == NULL)
		launch_command_set_env(command, name, value);
}

/**
 * launch_runner_apply:
 * @config: the configuration
 * @spec: the runner (see launch_runner_resolve())
 * @item: the item, for its prefix
 * @command: the Windows program's command; changed in place
 * @error: return location for a #GError
 *
 * Puts the runner before the program, sets the prefix (created when
 * missing) and the runner's environment, and runs from the program's
 * directory when no working directory was chosen.  Variables the profile
 * set itself (WINEPREFIX, GAMEID, ...) win.
 *
 * Returns: %TRUE on success
 */
gboolean
launch_runner_apply(
	LaunchConfig   *config,
	const gchar    *spec,
	LaunchItem     *item,
	LaunchCommand  *command,
	GError        **error
){
	g_autoptr(LaunchRunner) runner = NULL;
	g_autofree gchar *prefix = NULL;
	const gchar *program;

	g_return_val_if_fail(command != NULL, FALSE);
	runner = launch_runner_resolve(config, spec, error);
	if (runner == NULL)
		return FALSE;
	prefix = launch_runner_get_prefix(config, item);
	if (launch_command_get_env(command, "WINEPREFIX") != NULL)
	{
		g_free(prefix);
		prefix = g_strdup(launch_command_get_env(command, "WINEPREFIX"));
	}
	if (g_mkdir_with_parents(prefix, 0700) != 0)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot create the prefix %s", prefix);
		return FALSE;
	}

	/* a Windows program runs best from its own directory */
	program = launch_command_get_program(command);
	if (launch_command_get_cwd(command) == NULL && program != NULL && g_path_is_absolute(program))
	{
		g_autofree gchar *dir = g_path_get_dirname(program);

		launch_command_set_cwd(command, dir);
	}

	switch (runner->kind)
	{
	case LAUNCH_RUNNER_WINE:
	{
		const gchar *prefix_argv[2];

		default_env(command, "WINEPREFIX", prefix);
		prefix_argv[0] = runner->path;
		prefix_argv[1] = NULL;
		launch_command_prepend_strv(command, prefix_argv);
		break;
	}
	case LAUNCH_RUNNER_PROTON:
	{
		g_autofree gchar *steam = launch_steam_get_root(config);
		const gchar *prefix_argv[3];

		/* Proton keeps its Wine prefix in PREFIX/pfx */
		default_env(command, "STEAM_COMPAT_DATA_PATH", prefix);
		default_env(command, "STEAM_COMPAT_CLIENT_INSTALL_PATH", steam != NULL ? steam : prefix);
		prefix_argv[0] = runner->path;
		prefix_argv[1] = "run";
		prefix_argv[2] = NULL;
		launch_command_prepend_strv(command, prefix_argv);
		break;
	}
	case LAUNCH_RUNNER_UMU:
	default:
	{
		const gchar *prefix_argv[2];

		default_env(command, "WINEPREFIX", prefix);
		default_env(command, "GAMEID", "umu-default");
		if (runner->name != NULL && *runner->name != '\0')
		{
			g_autoptr(LaunchRunner) proton = NULL;
			g_autofree gchar *proton_spec = g_strdup_printf("proton:%s", runner->name);

			/* a Proton we have, by path; otherwise the name umu downloads */
			proton = launch_runner_resolve(config, proton_spec, NULL);
			if (proton != NULL)
			{
				g_autofree gchar *dir = g_path_get_dirname(proton->path);

				default_env(command, "PROTONPATH", dir);
			}
			else
				default_env(command, "PROTONPATH", runner->name);
		}
		prefix_argv[0] = runner->path;
		prefix_argv[1] = NULL;
		launch_command_prepend_strv(command, prefix_argv);
		break;
	}
	}
	return TRUE;
}
