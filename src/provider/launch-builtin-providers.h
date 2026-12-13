/* launch-builtin-providers.h - the providers shipped with librelaunch
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_BUILTIN_PROVIDERS_H
#define LAUNCH_BUILTIN_PROVIDERS_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <gio/gio.h>
#include "core/launch-types.h"
#include "provider/launch-provider.h"

G_BEGIN_DECLS

/* provider ids, stored with items: never change one */
#define LAUNCH_PROVIDER_PATH     "path"
#define LAUNCH_PROVIDER_SYSTEM   "system"
#define LAUNCH_PROVIDER_FLATPAK  "flatpak"
#define LAUNCH_PROVIDER_APPIMAGE "appimage"
#define LAUNCH_PROVIDER_STEAM    "steam"
#define LAUNCH_PROVIDER_LUTRIS   "lutris"
#define LAUNCH_PROVIDER_EMULATOR "emulator"
#define LAUNCH_PROVIDER_WINE     "wine"
#define LAUNCH_PROVIDER_SOURCE   "source"
#define LAUNCH_PROVIDER_HEROIC   "heroic"
#define LAUNCH_PROVIDER_ITCH     "itch"
#define LAUNCH_PROVIDER_BOTTLES  "bottles"
#define LAUNCH_PROVIDER_LINK     "link"

LaunchProvider *
launch_path_provider_new(
	LaunchConfig *config
);

LaunchProvider *
launch_uri_provider_new(
	LaunchConfig *config
);

LaunchProvider *
launch_system_provider_new(
	LaunchConfig *config
);

LaunchProvider *
launch_flatpak_provider_new(
	LaunchConfig *config
);

LaunchProvider *
launch_appimage_provider_new(
	LaunchConfig *config
);

LaunchProvider *
launch_steam_provider_new(
	LaunchConfig *config
);

LaunchProvider *
launch_lutris_provider_new(
	LaunchConfig *config
);

LaunchProvider *
launch_emulator_provider_new(
	LaunchConfig *config
);

LaunchProvider *
launch_wine_provider_new(
	LaunchConfig *config
);

LaunchProvider *
launch_source_provider_new(
	LaunchConfig *config
);

LaunchProvider *
launch_heroic_provider_new(
	LaunchConfig *config
);

LaunchProvider *
launch_itch_provider_new(
	LaunchConfig *config
);

LaunchProvider *
launch_bottles_provider_new(
	LaunchConfig *config
);

gchar *
launch_heroic_get_root(
	LaunchConfig *config
);

gchar *
launch_itch_get_database(
	LaunchConfig *config
);

gchar *
launch_bottles_get_root(
	LaunchConfig *config
);

gchar *
launch_steam_get_root(
	LaunchConfig *config
);

gchar **
launch_steam_list_libraries(
	const gchar *root
);

gchar *
launch_lutris_get_database(
	LaunchConfig *config
);

gchar **
launch_emulator_list_systems(
	LaunchConfig *config
);

gchar *
launch_emulator_title_from_filename(
	const gchar *filename
);

gchar *
launch_source_get_dir(
	LaunchConfig *config,
	LaunchItem   *item
);

gchar *
launch_source_get_build_option(
	LaunchProfile *profile,
	const gchar   *key
);

void
launch_source_build_async(
	LaunchConfig        *config,
	LaunchItem          *item,
	LaunchProfile       *profile,
	gboolean             update,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

gboolean
launch_source_build_finish(
	GAsyncResult  *result,
	gchar        **log_path,
	GError       **error
);

gchar **
launch_desktop_exec_to_argv(
	const gchar  *exec,
	const gchar  *name,
	const gchar  *icon,
	const gchar  *desktop_file,
	GError      **error
);

gboolean
launch_appimage_get_payload_offset(
	const gchar  *path,
	goffset      *offset,
	GError      **error
);

gchar *
launch_appimage_title_from_filename(
	const gchar *filename
);

G_END_DECLS

#endif /* LAUNCH_BUILTIN_PROVIDERS_H */
