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

#include "librelaunch.h"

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

static void
launch_wine_provider_class_init(
	LaunchWineProviderClass *klass
){
	LaunchProviderClass *provider_class = LAUNCH_PROVIDER_CLASS(klass);

	provider_class->get_id = wine_get_id;
	provider_class->get_name = wine_get_name;
	provider_class->build_command = wine_build_command;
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
