/* launch-native-runtime.c - native plugins: C compiled by crispy, or .so
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A crispy plugin's entry is a .c file (compiled with crispy's GCC backend
 * against <librelaunch.h> and cached) or a prebuilt .so.  It runs in the
 * process with no sandbox: enabling one trusts it with everything, which
 * is why plugins are opt-in.  It must export
 *
 *   const guint launch_plugin_abi_version = LAUNCH_PLUGIN_ABI_VERSION;
 *   gboolean launch_plugin_register(LaunchPlugin *plugin, GError **error);
 *
 * and in launch_plugin_register() connect hook handlers
 * (launch_plugin_connect_hook()), register commands, or add providers and
 * metadata sources to launch_plugin_get_app()'s service.  The module stays
 * resident: code it registered may run until the process ends.
 */

#include <string.h>

#include "plugin/launch-plugin-private.h"
#include "config/launch-crispy-private.h"

typedef gboolean (*RegisterFunc)(LaunchPlugin *plugin, GError **error);

#define LAUNCH_TYPE_NATIVE_RUNTIME (launch_native_runtime_get_type ())
G_DECLARE_FINAL_TYPE(LaunchNativeRuntime, launch_native_runtime, LAUNCH, NATIVE_RUNTIME, GObject)

struct _LaunchNativeRuntime
{
	GObject       parent_instance;

	LaunchPlugin *plugin;     /* weak */
	GModule      *module;
};

static void launch_native_runtime_iface_init(LaunchPluginRuntimeInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(LaunchNativeRuntime, launch_native_runtime, G_TYPE_OBJECT,
                              G_IMPLEMENT_INTERFACE(LAUNCH_TYPE_PLUGIN_RUNTIME, launch_native_runtime_iface_init))

static gboolean
native_runtime_load(
	LaunchPluginRuntime  *runtime,
	LaunchPlugin         *plugin,
	GError              **error
){
	LaunchNativeRuntime *self = LAUNCH_NATIVE_RUNTIME(runtime);
	g_autofree gchar *so_path = NULL;
	g_autoptr(GError) local = NULL;
	const gchar *entry = launch_plugin_get_entry_path(plugin);
	gpointer abi = NULL;
	gpointer reg = NULL;
	gboolean ok;

	self->plugin = plugin;
	if (g_str_has_suffix(entry, ".c"))
	{
		so_path = launch_crispy_compile(entry, FALSE, &local);
		if (so_path == NULL)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "%s: %s", launch_plugin_get_id(plugin), local->message);
			return FALSE;
		}
	}
	else if (g_str_has_suffix(entry, ".so"))
		so_path = g_strdup(entry);
	else
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "%s: a crispy plugin's entry is a .c or .so file",
		            launch_plugin_get_id(plugin));
		return FALSE;
	}
	self->module = launch_crispy_open(so_path, &local);
	if (self->module == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "%s: %s", launch_plugin_get_id(plugin), local->message);
		return FALSE;
	}
	if (!g_module_symbol(self->module, "launch_plugin_abi_version", &abi) || abi == NULL ||
	    *(const guint *)abi != LAUNCH_PLUGIN_ABI_VERSION)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN,
		            "%s: built for another plugin ABI (export launch_plugin_abi_version = %d)",
		            launch_plugin_get_id(plugin), LAUNCH_PLUGIN_ABI_VERSION);
		return FALSE;
	}
	if (!g_module_symbol(self->module, "launch_plugin_register", &reg) || reg == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "%s: exports no launch_plugin_register()",
		            launch_plugin_get_id(plugin));
		return FALSE;
	}
	launch_plugin_set_registering(plugin, TRUE);
	ok = ((RegisterFunc)reg)(plugin, &local);
	launch_plugin_set_registering(plugin, FALSE);
	if (!ok)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "%s: launch_plugin_register(): %s",
		            launch_plugin_get_id(plugin), local != NULL ? local->message : "failed");
		return FALSE;
	}
	return TRUE;
}

static gboolean
native_runtime_call_hook(
	LaunchPluginRuntime  *runtime,
	const gchar          *hook,
	GVariant             *payload,
	GVariant            **result,
	GError              **error
){
	LaunchNativeRuntime *self = LAUNCH_NATIVE_RUNTIME(runtime);

	return launch_plugin_call_native_hooks(self->plugin, hook, payload, result, error);
}

static void
native_runtime_unload(
	LaunchPluginRuntime *runtime
){
	LaunchNativeRuntime *self = LAUNCH_NATIVE_RUNTIME(runtime);

	/* resident: closing only drops our handle */
	g_clear_pointer(&self->module, g_module_close);
}

static void
launch_native_runtime_iface_init(
	LaunchPluginRuntimeInterface *iface
){
	iface->load = native_runtime_load;
	iface->call_hook = native_runtime_call_hook;
	iface->unload = native_runtime_unload;
}

static void
launch_native_runtime_dispose(
	GObject *object
){
	native_runtime_unload(LAUNCH_PLUGIN_RUNTIME(object));
	G_OBJECT_CLASS(launch_native_runtime_parent_class)->dispose(object);
}

static void
launch_native_runtime_class_init(
	LaunchNativeRuntimeClass *klass
){
	G_OBJECT_CLASS(klass)->dispose = launch_native_runtime_dispose;
}

static void
launch_native_runtime_init(
	LaunchNativeRuntime *self
){
	(void)self;
}

LaunchPluginRuntime *
launch_native_runtime_new(
	void
){
	return g_object_new(LAUNCH_TYPE_NATIVE_RUNTIME, NULL);
}
