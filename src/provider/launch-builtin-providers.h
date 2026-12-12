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

LaunchProvider *
launch_path_provider_new(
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
