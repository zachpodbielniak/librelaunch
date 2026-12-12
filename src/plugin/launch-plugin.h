/* launch-plugin.h - one plugin: its manifest, grants, storage and hooks
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_PLUGIN_H
#define LAUNCH_PLUGIN_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <gio/gio.h>
#include "core/launch-types.h"

G_BEGIN_DECLS

/**
 * LAUNCH_PLUGIN_ABI_VERSION:
 *
 * The native plugin ABI.  A crispy plugin exports
 * `const guint launch_plugin_abi_version = LAUNCH_PLUGIN_ABI_VERSION;` and
 * is refused when it differs.
 */
#define LAUNCH_PLUGIN_ABI_VERSION (1)

/* the hooks, as manifests and functions name them */
#define LAUNCH_HOOK_ITEM_ADDED       "item-added"
#define LAUNCH_HOOK_ITEM_CHANGED     "item-changed"
#define LAUNCH_HOOK_BEFORE_LAUNCH    "before-launch"
#define LAUNCH_HOOK_SESSION_STARTED  "session-started"
#define LAUNCH_HOOK_SESSION_ENDED    "session-ended"
#define LAUNCH_HOOK_SCAN_FINISHED    "scan-finished"
#define LAUNCH_HOOK_METADATA_FETCHED "metadata-fetched"
#define LAUNCH_HOOK_COMMAND          "command"

/* the capabilities a sandboxed plugin can be granted */
#define LAUNCH_CAPABILITY_WRITE   "write"
#define LAUNCH_CAPABILITY_LAUNCH  "launch"
#define LAUNCH_CAPABILITY_NETWORK "network"
#define LAUNCH_CAPABILITY_FILES   "files"

#define LAUNCH_TYPE_PLUGIN (launch_plugin_get_type ())
G_DECLARE_FINAL_TYPE(LaunchPlugin, launch_plugin, LAUNCH, PLUGIN, GObject)

/**
 * LaunchPluginHookFunc:
 * @plugin: the plugin
 * @hook: the hook ("before-launch", ...)
 * @payload: an a{sv} describing the event
 * @result: (out) (optional) (nullable): an a{sv} answer for hooks that take
 *   one (before-launch: "veto", "env", "prepend", "append"; command: "output")
 * @user_data: data given to launch_plugin_connect_hook()
 * @error: return location for a #GError
 *
 * A native plugin's hook handler.
 *
 * Returns: %FALSE with @error set on failure
 */
typedef gboolean (*LaunchPluginHookFunc)(LaunchPlugin  *plugin,
                                         const gchar   *hook,
                                         GVariant      *payload,
                                         GVariant     **result,
                                         gpointer       user_data,
                                         GError       **error);

LaunchPlugin *
launch_plugin_new_from_dir(
	const gchar  *dir,
	GError      **error
);

const gchar *
launch_plugin_get_id(
	LaunchPlugin *self
);

const gchar *
launch_plugin_get_name(
	LaunchPlugin *self
);

const gchar *
launch_plugin_get_version(
	LaunchPlugin *self
);

const gchar *
launch_plugin_get_description(
	LaunchPlugin *self
);

const gchar *
launch_plugin_get_runtime(
	LaunchPlugin *self
);

const gchar *
launch_plugin_get_dir(
	LaunchPlugin *self
);

const gchar *
launch_plugin_get_entry_path(
	LaunchPlugin *self
);

const gchar * const *
launch_plugin_get_hooks(
	LaunchPlugin *self
);

gboolean
launch_plugin_has_hook(
	LaunchPlugin *self,
	const gchar  *hook
);

const gchar * const *
launch_plugin_get_capabilities(
	LaunchPlugin *self
);

gboolean
launch_plugin_is_granted(
	LaunchPlugin *self,
	const gchar  *capability
);

gboolean
launch_plugin_check_capability(
	LaunchPlugin  *self,
	const gchar   *capability,
	GError       **error
);

const gchar *
launch_plugin_get_setting(
	LaunchPlugin *self,
	const gchar  *key
);

gchar *
launch_plugin_storage_get(
	LaunchPlugin *self,
	const gchar  *key
);

gboolean
launch_plugin_storage_set(
	LaunchPlugin  *self,
	const gchar   *key,
	const gchar   *value,
	GError       **error
);

gboolean
launch_plugin_register_command(
	LaunchPlugin  *self,
	const gchar   *name,
	const gchar   *description,
	GError       **error
);

gchar **
launch_plugin_list_commands(
	LaunchPlugin *self
);

const gchar *
launch_plugin_get_command_description(
	LaunchPlugin *self,
	const gchar  *name
);

void
launch_plugin_connect_hook(
	LaunchPlugin         *self,
	const gchar          *hook,
	LaunchPluginHookFunc  func,
	gpointer              user_data,
	GDestroyNotify        destroy
);

LaunchApp *
launch_plugin_get_app(
	LaunchPlugin *self
);

gboolean
launch_plugin_is_loaded(
	LaunchPlugin *self
);

const gchar *
launch_plugin_get_load_error(
	LaunchPlugin *self
);

G_END_DECLS

#endif /* LAUNCH_PLUGIN_H */
