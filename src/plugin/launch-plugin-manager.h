/* launch-plugin-manager.h - finding, loading and calling plugins
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_PLUGIN_MANAGER_H
#define LAUNCH_PLUGIN_MANAGER_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <gio/gio.h>
#include "core/launch-types.h"
#include "plugin/launch-plugin.h"

G_BEGIN_DECLS

#define LAUNCH_TYPE_PLUGIN_MANAGER (launch_plugin_manager_get_type ())
G_DECLARE_FINAL_TYPE(LaunchPluginManager, launch_plugin_manager, LAUNCH, PLUGIN_MANAGER, GObject)

LaunchPluginManager *
launch_plugin_manager_new(
	LaunchApp *app
);

gchar **
launch_plugin_manager_get_search_dirs(
	LaunchPluginManager *self
);

guint
launch_plugin_manager_load(
	LaunchPluginManager *self
);

GPtrArray *
launch_plugin_manager_list(
	LaunchPluginManager *self
);

LaunchPlugin *
launch_plugin_manager_lookup(
	LaunchPluginManager *self,
	const gchar         *id
);

gboolean
launch_plugin_manager_is_enabled(
	LaunchPluginManager *self,
	const gchar         *id
);

void
launch_plugin_manager_dispatch(
	LaunchPluginManager *self,
	const gchar         *hook,
	GVariant            *payload
);

gboolean
launch_plugin_manager_run_command(
	LaunchPluginManager  *self,
	const gchar          *plugin_id,
	const gchar          *command,
	const gchar          *argument,
	gchar               **output,
	GError              **error
);

void
launch_plugin_manager_unload(
	LaunchPluginManager *self
);

G_END_DECLS

#endif /* LAUNCH_PLUGIN_MANAGER_H */
