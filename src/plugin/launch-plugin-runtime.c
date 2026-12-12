/* launch-plugin-runtime.c - the interface every plugin language implements
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "plugin/launch-plugin-private.h"

G_DEFINE_INTERFACE(LaunchPluginRuntime, launch_plugin_runtime, G_TYPE_OBJECT)

static void
launch_plugin_runtime_default_init(
	LaunchPluginRuntimeInterface *iface
){
	(void)iface;
}

/**
 * launch_plugin_runtime_load:
 * @self: a #LaunchPluginRuntime
 * @plugin: the plugin
 * @error: return location for a #GError
 *
 * Returns: %TRUE when loaded and registered
 */
gboolean
launch_plugin_runtime_load(
	LaunchPluginRuntime  *self,
	LaunchPlugin         *plugin,
	GError              **error
){
	g_return_val_if_fail(LAUNCH_IS_PLUGIN_RUNTIME(self), FALSE);
	g_return_val_if_fail(LAUNCH_IS_PLUGIN(plugin), FALSE);
	return LAUNCH_PLUGIN_RUNTIME_GET_IFACE(self)->load(self, plugin, error);
}

/**
 * launch_plugin_runtime_call_hook:
 * @self: a #LaunchPluginRuntime
 * @hook: the hook
 * @payload: an a{sv}
 * @result: (out) (optional) (transfer full) (nullable): the plugin's answer
 * @error: return location for a #GError
 *
 * Returns: %TRUE when the handler ran (or the plugin has none)
 */
gboolean
launch_plugin_runtime_call_hook(
	LaunchPluginRuntime  *self,
	const gchar          *hook,
	GVariant             *payload,
	GVariant            **result,
	GError              **error
){
	g_return_val_if_fail(LAUNCH_IS_PLUGIN_RUNTIME(self), FALSE);
	if (result != NULL)
		*result = NULL;
	return LAUNCH_PLUGIN_RUNTIME_GET_IFACE(self)->call_hook(self, hook, payload, result, error);
}

/**
 * launch_plugin_runtime_unload:
 * @self: a #LaunchPluginRuntime
 */
void
launch_plugin_runtime_unload(
	LaunchPluginRuntime *self
){
	g_return_if_fail(LAUNCH_IS_PLUGIN_RUNTIME(self));
	if (LAUNCH_PLUGIN_RUNTIME_GET_IFACE(self)->unload != NULL)
		LAUNCH_PLUGIN_RUNTIME_GET_IFACE(self)->unload(self);
}

/**
 * launch_plugin_runtime_list_supported:
 *
 * Returns: (transfer full) (array zero-terminated=1): the runtimes this
 *   build has: crispy always, lua and tallow when built with them
 */
gchar **
launch_plugin_runtime_list_supported(
	void
){
	GPtrArray *names = g_ptr_array_new();

#ifdef LAUNCH_HAVE_LUA
	g_ptr_array_add(names, g_strdup("lua"));
#endif
#ifdef LAUNCH_HAVE_SUET
	g_ptr_array_add(names, g_strdup("tallow"));
#endif
	g_ptr_array_add(names, g_strdup("crispy"));
	g_ptr_array_add(names, NULL);
	return (gchar **)g_ptr_array_free(names, FALSE);
}

/* a runtime for a manifest's "runtime" */
LaunchPluginRuntime *
launch_plugin_runtime_new_for_name(
	const gchar   *name,
	LaunchConfig  *config,
	GError       **error
){
	(void)config;
#ifdef LAUNCH_HAVE_LUA
	if (g_strcmp0(name, "lua") == 0)
		return launch_lua_runtime_new(config);
#endif
#ifdef LAUNCH_HAVE_SUET
	if (g_strcmp0(name, "tallow") == 0)
		return launch_suet_runtime_new(config);
#endif
	if (g_strcmp0(name, "crispy") == 0)
		return launch_native_runtime_new();
	g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_SUPPORTED, "the \"%s\" plugin runtime is not in this build", name);
	return NULL;
}
