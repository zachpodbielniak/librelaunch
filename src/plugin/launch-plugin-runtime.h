/* launch-plugin-runtime.h - the interface every plugin language implements
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_PLUGIN_RUNTIME_H
#define LAUNCH_PLUGIN_RUNTIME_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <glib-object.h>
#include "plugin/launch-plugin.h"

G_BEGIN_DECLS

#define LAUNCH_TYPE_PLUGIN_RUNTIME (launch_plugin_runtime_get_type ())
G_DECLARE_INTERFACE(LaunchPluginRuntime, launch_plugin_runtime, LAUNCH, PLUGIN_RUNTIME, GObject)

/**
 * LaunchPluginRuntimeInterface:
 * @parent_iface: the parent interface
 * @load: loads @plugin's entry and runs its registration; required
 * @call_hook: calls the plugin's handler for @hook with @payload (an
 *   a{sv}); @result receives its answer (an a{sv}) or %NULL; required
 * @unload: releases the plugin's interpreter or module; optional
 *
 * One runtime instance runs one plugin.
 */
struct _LaunchPluginRuntimeInterface
{
	GTypeInterface parent_iface;

	gboolean (*load)(LaunchPluginRuntime *self, LaunchPlugin *plugin, GError **error);
	gboolean (*call_hook)(LaunchPluginRuntime *self, const gchar *hook, GVariant *payload, GVariant **result,
	                      GError **error);
	void     (*unload)(LaunchPluginRuntime *self);

	/*< private >*/
	gpointer padding[8];
};

gboolean
launch_plugin_runtime_load(
	LaunchPluginRuntime  *self,
	LaunchPlugin         *plugin,
	GError              **error
);

gboolean
launch_plugin_runtime_call_hook(
	LaunchPluginRuntime  *self,
	const gchar          *hook,
	GVariant             *payload,
	GVariant            **result,
	GError              **error
);

void
launch_plugin_runtime_unload(
	LaunchPluginRuntime *self
);

gchar **
launch_plugin_runtime_list_supported(
	void
);

G_END_DECLS

#endif /* LAUNCH_PLUGIN_RUNTIME_H */
