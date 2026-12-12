/* launch-provider-source.c - programs built from source
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The item reference is a git URL (cloned into the item's work
 * directory) or a local source directory (built where it is).  Each
 * profile carries its own build in its provider data, as shell words of
 * KEY=VALUE:
 *
 *   recipe=make|cmake|meson|cargo|custom   (detected when absent)
 *   binary=PATH                            the program, relative to the
 *                                          build directory (cmake, meson,
 *                                          cargo: target/release) or the
 *                                          source (make, custom)
 *   options="..."                          extra arguments for the
 *                                          configure or build step
 *   build="..."                            the custom recipe's shell command
 *
 * Work directory: `providers.source.build_dir` (default
 * $XDG_CACHE_HOME/librelaunch/builds) / ITEM-ID, holding src/ (a clone),
 * build-PROFILE-ID/ and build.log.  Building is explicit
 * (`librelaunch build ITEM`); launching an unbuilt item says so.
 */

#include <string.h>

#include "librelaunch.h"

/* a git URL rather than a local directory */
static gboolean
is_remote(
	const gchar *ref
){
	return strstr(ref, "://") != NULL || g_str_has_prefix(ref, "git@") || g_str_has_suffix(ref, ".git");
}

/**
 * launch_source_get_dir:
 * @config: the configuration
 * @item: a source item
 *
 * Returns: (transfer full): the item's work directory (not created)
 */
gchar *
launch_source_get_dir(
	LaunchConfig *config,
	LaunchItem   *item
){
	g_autofree gchar *base = NULL;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(config), NULL);
	g_return_val_if_fail(LAUNCH_IS_ITEM(item), NULL);
	if (config->providers.source_build_dir != NULL && *config->providers.source_build_dir != '\0')
		base = launch_config_expand_path(config->providers.source_build_dir);
	else
		base = g_build_filename(g_get_user_cache_dir(), "librelaunch", "builds", NULL);
	return g_build_filename(base, launch_item_get_id(item), NULL);
}

/**
 * launch_source_get_build_option:
 * @profile: (nullable): a profile
 * @key: recipe, binary, options or build
 *
 * Returns: (transfer full) (nullable): the value of @key in the profile's
 *   provider data
 */
gchar *
launch_source_get_build_option(
	LaunchProfile *profile,
	const gchar   *key
){
	g_auto(GStrv) words = NULL;
	gsize key_len;
	guint i;

	if (profile == NULL || *launch_profile_get_provider_data(profile) == '\0')
		return NULL;
	if (!g_shell_parse_argv(launch_profile_get_provider_data(profile), NULL, &words, NULL))
		return NULL;
	key_len = strlen(key);
	for (i = 0; words[i] != NULL; i++)
	{
		if (strncmp(words[i], key, key_len) == 0 && words[i][key_len] == '=')
			return g_strdup(words[i] + key_len + 1);
	}
	return NULL;
}

/* the source directory: the local one, or the clone */
static gchar *
source_dir(
	LaunchConfig *config,
	LaunchItem   *item
){
	g_autofree gchar *work = NULL;
	const gchar *ref = launch_item_get_provider_ref(item);

	if (!is_remote(ref))
		return launch_config_expand_path(ref);
	work = launch_source_get_dir(config, item);
	return g_build_filename(work, "src", NULL);
}

static gchar *
build_dir(
	LaunchConfig  *config,
	LaunchItem    *item,
	LaunchProfile *profile
){
	g_autofree gchar *work = launch_source_get_dir(config, item);
	g_autofree gchar *name = g_strdup_printf("build-%s", profile != NULL ? launch_profile_get_id(profile) : "default");

	return g_build_filename(work, name, NULL);
}

/* the recipe: the profile's, or detected from the source tree */
static gchar *
recipe_of(
	LaunchProfile *profile,
	const gchar   *src
){
	static const struct { const gchar *file; const gchar *recipe; } markers[] = {
		{ "Cargo.toml", "cargo" }, { "meson.build", "meson" }, { "CMakeLists.txt", "cmake" },
		{ "Makefile", "make" }, { "GNUmakefile", "make" }, { "makefile", "make" },
	};
	gchar *recipe;
	guint i;

	recipe = launch_source_get_build_option(profile, "recipe");
	if (recipe != NULL)
		return recipe;
	for (i = 0; i < G_N_ELEMENTS(markers); i++)
	{
		g_autofree gchar *path = g_build_filename(src, markers[i].file, NULL);

		if (g_file_test(path, G_FILE_TEST_EXISTS))
			return g_strdup(markers[i].recipe);
	}
	return NULL;
}

/* where the built program is */
static gchar *
binary_path(
	LaunchConfig   *config,
	LaunchItem     *item,
	LaunchProfile  *profile,
	GError        **error
){
	g_autofree gchar *binary = NULL;
	g_autofree gchar *src = NULL;
	g_autofree gchar *build = NULL;
	g_autofree gchar *recipe = NULL;

	binary = launch_source_get_build_option(profile, "binary");
	if (binary == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG,
		            "\"%s\" names no program: set binary=PATH in its profile's provider data",
		            launch_item_get_title(item));
		return NULL;
	}
	if (g_path_is_absolute(binary))
		return g_steal_pointer(&binary);
	src = source_dir(config, item);
	build = build_dir(config, item, profile);
	recipe = recipe_of(profile, src);
	if (g_strcmp0(recipe, "cmake") == 0 || g_strcmp0(recipe, "meson") == 0)
		return g_build_filename(build, binary, NULL);
	if (g_strcmp0(recipe, "cargo") == 0)
		return g_build_filename(build, "release", binary, NULL);
	return g_build_filename(src, binary, NULL);
}

/* the shell script that fetches (or updates) and builds */
static gchar *
build_script(
	LaunchConfig   *config,
	LaunchItem     *item,
	LaunchProfile  *profile,
	gboolean        update,
	GError        **error
){
	g_autofree gchar *src = source_dir(config, item);
	g_autofree gchar *build = build_dir(config, item, profile);
	g_autofree gchar *recipe = NULL;
	g_autofree gchar *options = launch_source_get_build_option(profile, "options");
	g_autofree gchar *q_src = g_shell_quote(src);
	g_autofree gchar *q_build = g_shell_quote(build);
	const gchar *ref = launch_item_get_provider_ref(item);
	const gchar *opts = options != NULL ? options : "";
	GString *script = g_string_new("set -e\n");

	/* fetch */
	if (is_remote(ref))
	{
		g_autofree gchar *q_ref = g_shell_quote(ref);

		g_string_append_printf(script, "if [ ! -d %s/.git ]; then\n  git clone --depth 1 %s %s\n", q_src, q_ref, q_src);
		if (update)
			g_string_append_printf(script, "else\n  git -C %s pull --ff-only\n", q_src);
		g_string_append(script, "fi\n");
	}
	else
	{
		if (!g_file_test(src, G_FILE_TEST_IS_DIR))
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "%s is not a directory", src);
			g_string_free(script, TRUE);
			return NULL;
		}
		if (update)
		{
			g_autofree gchar *git = g_build_filename(src, ".git", NULL);

			if (g_file_test(git, G_FILE_TEST_EXISTS))
				g_string_append_printf(script, "git -C %s pull --ff-only\n", q_src);
		}
	}

	/* build; the recipe may only be detectable after the clone */
	recipe = recipe_of(profile, src);
	if (recipe == NULL && is_remote(ref))
	{
		/* detect inside the script, after cloning */
		g_string_append_printf(script,
		                       "cd %s\n"
		                       "if [ -f Cargo.toml ]; then cargo build --release --target-dir %s %s\n"
		                       "elif [ -f meson.build ]; then [ -d %s/meson-info ] || meson setup %s %s %s; meson compile -C %s\n"
		                       "elif [ -f CMakeLists.txt ]; then cmake -S %s -B %s %s; cmake --build %s\n"
		                       "else make %s\n"
		                       "fi\n",
		                       q_src, q_build, opts, q_build, q_build, q_src, opts, q_build, q_src, q_build, opts,
		                       q_build, opts);
	}
	else if (g_strcmp0(recipe, "make") == 0)
		g_string_append_printf(script, "make -C %s %s\n", q_src, opts);
	else if (g_strcmp0(recipe, "cmake") == 0)
		g_string_append_printf(script, "cmake -S %s -B %s %s\ncmake --build %s\n", q_src, q_build, opts, q_build);
	else if (g_strcmp0(recipe, "meson") == 0)
		g_string_append_printf(script, "[ -d %s/meson-info ] || meson setup %s %s %s\nmeson compile -C %s\n", q_build,
		                       q_build, q_src, opts, q_build);
	else if (g_strcmp0(recipe, "cargo") == 0)
		g_string_append_printf(script, "cargo build --release --manifest-path %s/Cargo.toml --target-dir %s %s\n",
		                       q_src, q_build, opts);
	else if (g_strcmp0(recipe, "custom") == 0)
	{
		g_autofree gchar *command = launch_source_get_build_option(profile, "build");

		if (command == NULL)
		{
			g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG,
			                    "the custom recipe needs build=\"COMMAND\" in the profile's provider data");
			g_string_free(script, TRUE);
			return NULL;
		}
		g_string_append_printf(script, "mkdir -p %s\ncd %s\nexport BUILD_DIR=%s\n%s\n", q_build, q_src, q_build, command);
	}
	else
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG,
		            "no recipe for %s: set recipe=make|cmake|meson|cargo|custom in the profile's provider data",
		            src);
		g_string_free(script, TRUE);
		return NULL;
	}
	return g_string_free(script, FALSE);
}

typedef struct
{
	gchar *log_path;
} BuildData;

static void
build_data_free(
	gpointer data
){
	BuildData *build = data;

	g_free(build->log_path);
	g_free(build);
}

static void
on_built(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GTask) task = user_data;
	g_autoptr(GError) error = NULL;
	BuildData *data = g_task_get_task_data(task);

	if (!g_subprocess_wait_check_finish(G_SUBPROCESS(source), result, &error))
	{
		g_task_return_new_error(task, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "the build failed (see %s)", data->log_path);
		return;
	}
	g_task_return_boolean(task, TRUE);
}

/**
 * launch_source_build_async:
 * @config: the configuration
 * @item: a source item
 * @profile: (nullable): the profile whose build options apply
 * @update: pull the latest source first
 * @cancellable: (nullable): cancels the build (the build is killed)
 * @callback: called when the build finished
 * @user_data: data for @callback
 *
 * Clones (git sources, the first time), optionally updates, and builds
 * the item with its profile's recipe in `/bin/sh`, output appended to
 * WORK/build.log.
 */
void
launch_source_build_async(
	LaunchConfig        *config,
	LaunchItem          *item,
	LaunchProfile       *profile,
	gboolean             update,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autoptr(GTask) task = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(GSubprocessLauncher) launcher = NULL;
	g_autoptr(GSubprocess) process = NULL;
	g_autofree gchar *script = NULL;
	g_autofree gchar *work = NULL;
	BuildData *data;

	task = g_task_new(NULL, cancellable, callback, user_data);
	g_task_set_source_tag(task, launch_source_build_async);
	if (g_strcmp0(launch_item_get_provider(item), LAUNCH_PROVIDER_SOURCE) != 0)
	{
		g_task_return_new_error(task, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "\"%s\" is not built from source",
		                        launch_item_get_title(item));
		return;
	}
	script = build_script(config, item, profile, update, &error);
	if (script == NULL)
	{
		g_task_return_error(task, g_steal_pointer(&error));
		return;
	}
	work = launch_source_get_dir(config, item);
	if (g_mkdir_with_parents(work, 0700) != 0)
	{
		g_task_return_new_error(task, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot create %s", work);
		return;
	}
	data = g_new0(BuildData, 1);
	data->log_path = g_build_filename(work, "build.log", NULL);
	g_task_set_task_data(task, data, build_data_free);

	launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDIN_INHERIT | G_SUBPROCESS_FLAGS_STDERR_MERGE);
	g_subprocess_launcher_set_stdout_file_path(launcher, data->log_path);
	g_subprocess_launcher_set_cwd(launcher, work);
	process = g_subprocess_launcher_spawn(launcher, &error, "/bin/sh", "-c", script, NULL);
	if (process == NULL)
	{
		g_task_return_error(task, g_steal_pointer(&error));
		return;
	}
	g_subprocess_wait_check_async(process, cancellable, on_built, g_steal_pointer(&task));
}

/**
 * launch_source_build_finish:
 * @result: the result
 * @log_path: (out) (optional) (transfer full) (nullable): the build log
 * @error: return location for a #GError
 *
 * Returns: %TRUE when the build succeeded
 */
gboolean
launch_source_build_finish(
	GAsyncResult  *result,
	gchar        **log_path,
	GError       **error
){
	BuildData *data;

	g_return_val_if_fail(G_IS_TASK(result), FALSE);
	data = g_task_get_task_data(G_TASK(result));
	if (log_path != NULL)
		*log_path = data != NULL ? g_strdup(data->log_path) : NULL;
	return g_task_propagate_boolean(G_TASK(result), error);
}

/* -- the provider -------------------------------------------------------- */

#define LAUNCH_TYPE_SOURCE_PROVIDER (launch_source_provider_get_type ())
G_DECLARE_FINAL_TYPE(LaunchSourceProvider, launch_source_provider, LAUNCH, SOURCE_PROVIDER, LaunchProvider)

struct _LaunchSourceProvider
{
	LaunchProvider parent_instance;
};

G_DEFINE_FINAL_TYPE(LaunchSourceProvider, launch_source_provider, LAUNCH_TYPE_PROVIDER)

static const gchar *
source_get_id(
	LaunchProvider *self
){
	(void)self;
	return LAUNCH_PROVIDER_SOURCE;
}

static const gchar *
source_get_name(
	LaunchProvider *self
){
	(void)self;
	return "Built from source";
}

static LaunchProviderCapabilities
source_get_capabilities(
	LaunchProvider *self
){
	(void)self;
	return LAUNCH_PROVIDER_CAN_LAUNCH | LAUNCH_PROVIDER_CAN_BUILD;
}

/* the built program, run from its source directory */
static LaunchCommand *
source_build_command(
	LaunchProvider  *self,
	LaunchItem      *item,
	LaunchProfile   *profile,
	GError         **error
){
	g_autofree gchar *binary = NULL;
	g_autofree gchar *src = NULL;
	g_autoptr(LaunchCommand) command = NULL;
	LaunchConfig *config;
	const gchar *argv[2];

	config = launch_provider_get_config(self);
	binary = binary_path(config, item, profile, error);
	if (binary == NULL)
		return NULL;
	if (!g_file_test(binary, G_FILE_TEST_IS_EXECUTABLE))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "\"%s\" is not built yet (librelaunch build '%s')",
		            launch_item_get_title(item), launch_item_get_title(item));
		return NULL;
	}
	argv[0] = binary;
	argv[1] = NULL;
	command = launch_command_new(argv);
	src = source_dir(config, item);
	launch_command_set_cwd(command, src);
	return g_steal_pointer(&command);
}

static void
launch_source_provider_class_init(
	LaunchSourceProviderClass *klass
){
	LaunchProviderClass *provider_class = LAUNCH_PROVIDER_CLASS(klass);

	provider_class->get_id = source_get_id;
	provider_class->get_name = source_get_name;
	provider_class->get_capabilities = source_get_capabilities;
	provider_class->build_command = source_build_command;
}

static void
launch_source_provider_init(
	LaunchSourceProvider *self
){
	(void)self;
}

/**
 * launch_source_provider_new:
 * @config: (nullable): the configuration (`providers.source.build_dir`)
 *
 * The "source" provider: programs built from a git URL or a local source
 * directory with per-profile build options.
 *
 * Returns: (transfer full): the provider
 */
LaunchProvider *
launch_source_provider_new(
	LaunchConfig *config
){
	return g_object_new(LAUNCH_TYPE_SOURCE_PROVIDER, "config", config, NULL);
}
