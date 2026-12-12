/* launch-provider-wine.c - Windows programs
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The item reference is the path of a Windows program (.exe, .msi, .bat).
 * The command is the program alone; the launch pipeline puts the runner
 * before it: the profile's runner, else `providers.wine.default_runner`
 * (see launch-runner.c), with the item's own prefix.
 */

#include <string.h>
#include <glib/gstdio.h>

#include "librelaunch.h"

/* removes a scratch directory of plain files */
static void
remove_tree(
	const gchar *dir
){
	g_autoptr(GDir) handle = g_dir_open(dir, 0, NULL);
	const gchar *name;

	while (handle != NULL && (name = g_dir_read_name(handle)) != NULL)
	{
		g_autofree gchar *path = g_build_filename(dir, name, NULL);

		g_unlink(path);
	}
	g_rmdir(dir);
}

#define LAUNCH_TYPE_WINE_PROVIDER (launch_wine_provider_get_type ())
G_DECLARE_FINAL_TYPE(LaunchWineProvider, launch_wine_provider, LAUNCH, WINE_PROVIDER, LaunchProvider)

struct _LaunchWineProvider
{
	LaunchProvider parent_instance;
};

G_DEFINE_FINAL_TYPE(LaunchWineProvider, launch_wine_provider, LAUNCH_TYPE_PROVIDER)

static const gchar *
wine_get_id(
	LaunchProvider *self
){
	(void)self;
	return LAUNCH_PROVIDER_WINE;
}

static const gchar *
wine_get_name(
	LaunchProvider *self
){
	(void)self;
	return "Windows (Wine, Proton, umu)";
}

static LaunchCommand *
wine_build_command(
	LaunchProvider  *self,
	LaunchItem      *item,
	LaunchProfile   *profile,
	GError         **error
){
	g_autofree gchar *path = NULL;
	g_autofree gchar *dir = NULL;
	g_autoptr(LaunchCommand) command = NULL;
	const gchar *argv[2];

	(void)self;
	(void)profile;
	path = launch_config_expand_path(launch_item_get_provider_ref(item));
	if (!g_file_test(path, G_FILE_TEST_IS_REGULAR))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "%s no longer exists", path);
		return NULL;
	}
	argv[0] = path;
	argv[1] = NULL;
	command = launch_command_new(argv);
	dir = g_path_get_dirname(path);
	launch_command_set_cwd(command, dir);
	return g_steal_pointer(&command);
}

/*
 * first_icon_group:
 *
 * The name of the first icon group (resource type 14) in @exe, from
 * `wrestool -l -t 14`: lines like "--type=14 --name=100 --language=0 ..."
 * or "--name='MAINICON'".  Windows shows that group as the program's
 * icon.  Returns NULL when the program has none.
 */
static gchar *
first_icon_group(
	const gchar *wrestool,
	const gchar *exe
){
	g_autofree gchar *listing = NULL;
	const gchar *argv[6];
	const gchar *start;
	const gchar *end;
	gint status = -1;

	argv[0] = wrestool;
	argv[1] = "-l";
	argv[2] = "-t";
	argv[3] = "14";
	argv[4] = exe;
	argv[5] = NULL;
	if (!g_spawn_sync(NULL, (gchar **)argv, NULL, G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &listing, NULL, &status,
	                  NULL) || !g_spawn_check_wait_status(status, NULL) || listing == NULL)
		return NULL;
	start = strstr(listing, "--name=");
	if (start == NULL)
		return NULL;
	start += strlen("--name=");
	/* a string name is quoted: 'MAINICON' */
	if (*start == '\'')
	{
		start++;
		end = strchr(start, '\'');
	}
	else
		end = start + strcspn(start, " \t\n");
	if (end == NULL || end == start)
		return NULL;
	return g_strndup(start, (gsize)(end - start));
}

/*
 * The program's own icon: wrestool (icoutils) extracts the first icon
 * group of the .exe (the one Windows shows for the program), icotool its
 * images, and the largest of those becomes
 * $XDG_CACHE_HOME/librelaunch/icons/HASH.png (keyed by path, size and
 * modification time).  Without icoutils there is no icon.
 */
static gchar *
wine_resolve_icon(
	LaunchProvider *self,
	LaunchItem     *item
){
	g_autofree gchar *exe = NULL;
	g_autofree gchar *wrestool = g_find_program_in_path("wrestool");
	g_autofree gchar *icotool = g_find_program_in_path("icotool");
	g_autofree gchar *cache_dir = NULL;
	g_autofree gchar *key = NULL;
	g_autofree gchar *hash = NULL;
	g_autofree gchar *file = NULL;
	g_autofree gchar *target = NULL;
	g_autofree gchar *work = NULL;
	g_autofree gchar *best = NULL;
	g_autofree gchar *group = NULL;
	g_autoptr(GFile) exe_file = NULL;
	g_autoptr(GFileInfo) info = NULL;
	g_autoptr(GDir) dir = NULL;
	const gchar *name;
	gint best_size;

	(void)self;
	exe = launch_config_expand_path(launch_item_get_provider_ref(item));
	if (wrestool == NULL || icotool == NULL || !g_file_test(exe, G_FILE_TEST_IS_REGULAR))
		return NULL;
	exe_file = g_file_new_for_path(exe);
	info = g_file_query_info(exe_file, G_FILE_ATTRIBUTE_STANDARD_SIZE "," G_FILE_ATTRIBUTE_TIME_MODIFIED,
	                         G_FILE_QUERY_INFO_NONE, NULL, NULL);
	if (info == NULL)
		return NULL;
	key = g_strdup_printf("%s:%" G_GINT64_FORMAT ":%" G_GUINT64_FORMAT, exe, g_file_info_get_size(info),
	                      g_file_info_get_attribute_uint64(info, G_FILE_ATTRIBUTE_TIME_MODIFIED));
	hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, key, -1);
	cache_dir = g_build_filename(g_get_user_cache_dir(), "librelaunch", "icons", NULL);
	file = g_strdup_printf("%s.png", hash);
	target = g_build_filename(cache_dir, file, NULL);
	if (g_file_test(target, G_FILE_TEST_IS_REGULAR))
		return g_steal_pointer(&target);

	/* the program's own icon is its first icon group (what Windows shows);
	 * later groups are document, toolbar or dialog icons */
	group = first_icon_group(wrestool, exe);
	if (group == NULL)
		return NULL;

	/* extract that group into a scratch directory, then keep its largest image */
	work = g_dir_make_tmp("librelaunch-icon-XXXXXX", NULL);
	if (work == NULL)
		return NULL;
	{
		const gchar *argv[10];

		argv[0] = wrestool;
		argv[1] = "-x";
		argv[2] = "-t";
		argv[3] = "14";
		argv[4] = "-n";
		argv[5] = group;
		argv[6] = "-o";
		argv[7] = work;
		argv[8] = exe;
		argv[9] = NULL;
		g_spawn_sync(NULL, (gchar **)argv, NULL, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL,
		             NULL, NULL, NULL, NULL);
	}
	dir = g_dir_open(work, 0, NULL);
	while (dir != NULL && (name = g_dir_read_name(dir)) != NULL)
	{
		g_autofree gchar *ico = NULL;
		const gchar *argv[6];

		if (!g_str_has_suffix(name, ".ico"))
			continue;
		ico = g_build_filename(work, name, NULL);
		argv[0] = icotool;
		argv[1] = "-x";
		argv[2] = "-o";
		argv[3] = work;
		argv[4] = ico;
		argv[5] = NULL;
		g_spawn_sync(NULL, (gchar **)argv, NULL, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL,
		             NULL, NULL, NULL, NULL);
	}
	g_clear_pointer(&dir, g_dir_close);
	dir = g_dir_open(work, 0, NULL);
	best_size = 0;
	while (dir != NULL && (name = g_dir_read_name(dir)) != NULL)
	{
		/* icotool names them NAME_INDEX_WxHxDEPTH.png */
		const gchar *x = strrchr(name, '_');
		gint size;

		if (!g_str_has_suffix(name, ".png") || x == NULL)
			continue;
		size = (gint)g_ascii_strtoll(x + 1, NULL, 10);
		if (size > best_size)
		{
			best_size = size;
			g_free(best);
			best = g_build_filename(work, name, NULL);
		}
	}
	if (best != NULL)
	{
		g_autofree gchar *data = NULL;
		gsize length;

		if (g_mkdir_with_parents(cache_dir, 0700) == 0 && g_file_get_contents(best, &data, &length, NULL) &&
		    g_file_set_contents(target, data, (gssize)length, NULL))
		{
			remove_tree(work);
			return g_steal_pointer(&target);
		}
	}
	remove_tree(work);
	return NULL;
}

static void
launch_wine_provider_class_init(
	LaunchWineProviderClass *klass
){
	LaunchProviderClass *provider_class = LAUNCH_PROVIDER_CLASS(klass);

	provider_class->get_id = wine_get_id;
	provider_class->get_name = wine_get_name;
	provider_class->build_command = wine_build_command;
	provider_class->resolve_icon = wine_resolve_icon;
}

static void
launch_wine_provider_init(
	LaunchWineProvider *self
){
	(void)self;
}

/**
 * launch_wine_provider_new:
 * @config: (nullable): the configuration (`providers.wine.*`)
 *
 * The "wine" provider: Windows programs run through a runner.  The item
 * reference is the program's path.
 *
 * Returns: (transfer full): the provider
 */
LaunchProvider *
launch_wine_provider_new(
	LaunchConfig *config
){
	return g_object_new(LAUNCH_TYPE_WINE_PROVIDER, "config", config, NULL);
}
