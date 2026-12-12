/* launch-app.h - the composition root of librelaunch
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_APP_H
#define LAUNCH_APP_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <gio/gio.h>
#include "core/launch-types.h"

G_BEGIN_DECLS

#define LAUNCH_TYPE_APP (launch_app_get_type ())
G_DECLARE_FINAL_TYPE(LaunchApp, launch_app, LAUNCH, APP, GObject)

LaunchApp *
launch_app_new(
	LaunchConfig *config
);

LaunchConfig *
launch_app_get_config(
	LaunchApp *self
);

gboolean
launch_app_startup(
	LaunchApp  *self,
	GError    **error
);

LaunchLibrary *
launch_app_get_library(
	LaunchApp *self
);

LaunchService *
launch_app_get_service(
	LaunchApp *self
);

LaunchFrontendRegistry *
launch_app_get_frontends(
	LaunchApp *self
);

gboolean
launch_app_start_control(
	LaunchApp  *self,
	GError    **error
);

LaunchControlServer *
launch_app_get_control(
	LaunchApp *self
);

LaunchPluginManager *
launch_app_get_plugins(
	LaunchApp *self
);

LaunchSaves *
launch_app_get_saves(
	LaunchApp *self
);

LaunchMediaManager *
launch_app_get_media(
	LaunchApp *self
);

gboolean
launch_app_item_in_all_items(
	LaunchApp  *self,
	LaunchItem *item
);

LaunchGowl *
launch_app_get_gowl(
	LaunchApp *self
);

G_END_DECLS

#endif /* LAUNCH_APP_H */
