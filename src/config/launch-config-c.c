/* launch-config-c.c - applying a C configuration file (config.c)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * gst-style C configuration: ~/.config/librelaunch/config.c exports
 * `gboolean launch_config_init(LaunchConfig *config)` and assigns members
 * of the shared #LaunchConfig struct.  It runs after the YAML file, so it
 * wins; its changes are process-local and never saved to YAML.
 */

#include "librelaunch.h"
#include "config/launch-crispy-private.h"

typedef gboolean (*LaunchConfigInitFunc)(LaunchConfig *config);

/**
 * launch_config_find_c_path:
 *
 * Searches `$LAUNCH_C_CONFIG`, `$XDG_CONFIG_HOME/librelaunch/config.c`,
 * each `$XDG_CONFIG_DIRS/librelaunch/config.c` and
 * `SYSCONFDIR/librelaunch/config.c`.
 *
 * Returns: (transfer full) (nullable): the first existing file
 */
gchar *
launch_config_find_c_path(
	void
){
	const gchar * const *dirs;
	const gchar *env;
	gchar *path;
	guint i;

	env = g_getenv("LAUNCH_C_CONFIG");
	if (env != NULL && *env != '\0' && g_file_test(env, G_FILE_TEST_IS_REGULAR))
		return g_strdup(env);

	path = g_build_filename(g_get_user_config_dir(), "librelaunch", "config.c", NULL);
	if (g_file_test(path, G_FILE_TEST_IS_REGULAR))
		return path;
	g_free(path);

	dirs = g_get_system_config_dirs();
	for (i = 0; dirs[i] != NULL; i++)
	{
		path = g_build_filename(dirs[i], "librelaunch", "config.c", NULL);
		if (g_file_test(path, G_FILE_TEST_IS_REGULAR))
			return path;
		g_free(path);
	}
	path = g_build_filename(LAUNCH_SYSCONFDIR, "librelaunch", "config.c", NULL);
	if (g_file_test(path, G_FILE_TEST_IS_REGULAR))
		return path;
	g_free(path);
	return NULL;
}

/**
 * launch_config_compile_c_file:
 * @path: a C configuration file
 * @force: recompile even when the cached object is current
 * @error: return location for a #GError
 *
 * Compiles @path with crispy without applying it (`--recompile`, and
 * checking a file before installing it).
 *
 * Returns: (transfer full) (nullable): the cached shared object's path
 */
gchar *
launch_config_compile_c_file(
	const gchar  *path,
	gboolean      force,
	GError      **error
){
	g_return_val_if_fail(path != NULL, NULL);
	return launch_crispy_compile(path, force, error);
}

/**
 * launch_config_apply_c_file:
 * @self: a #LaunchConfig
 * @path: a C configuration file
 * @force: recompile even when the cached object is current
 * @error: return location for a #GError
 *
 * Compiles @path (cached), opens it, calls its `launch_config_init()`
 * with @self, then runs launch_config_validate() so an out-of-range value
 * set from C falls back to its default with a warning.  The three phases
 * (compile, symbol lookup, apply) are separate: if compiling or the lookup
 * fails, @self is untouched.
 *
 * Returns: %TRUE if the file was applied and its init returned %TRUE
 */
gboolean
launch_config_apply_c_file(
	LaunchConfig  *self,
	const gchar   *path,
	gboolean       force,
	GError       **error
){
	g_autofree gchar *so_path = NULL;
	LaunchConfigInitFunc init;
	GModule *module;
	gpointer symbol;
	gboolean ok;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(self), FALSE);
	g_return_val_if_fail(path != NULL, FALSE);

	/* compile (or reuse the cache) */
	so_path = launch_crispy_compile(path, force, error);
	if (so_path == NULL)
		return FALSE;

	/* open and look up the entry point before touching the config */
	module = launch_crispy_open(so_path, error);
	if (module == NULL)
		return FALSE;
	if (!g_module_symbol(module, LAUNCH_CONFIG_C_ENTRY, &symbol) || symbol == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG, "%s does not define %s()", path,
		            LAUNCH_CONFIG_C_ENTRY);
		return FALSE; /* resident: never closed */
	}

	/* apply, then bring anything invalid back inside the schema */
	init = (LaunchConfigInitFunc)symbol;
	ok = init(self);
	launch_config_validate(self);
	if (!ok)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG, "%s: %s() returned FALSE", path,
		            LAUNCH_CONFIG_C_ENTRY);
		return FALSE;
	}
	return TRUE;
}
