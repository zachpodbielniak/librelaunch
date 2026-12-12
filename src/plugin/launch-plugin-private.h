/* launch-plugin-private.h - wiring between plugins, runtimes and the manager
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_PLUGIN_PRIVATE_H
#define LAUNCH_PLUGIN_PRIVATE_H

#include "librelaunch.h"

G_BEGIN_DECLS

/* the largest entry script or manifest read */
#define LAUNCH_PLUGIN_MAX_SOURCE (4 * 1024 * 1024)

/* -- the plugin, set by the manager -- */

void launch_plugin_set_app(LaunchPlugin *self, LaunchApp *app);
void launch_plugin_set_grants(LaunchPlugin *self, const gchar * const *grants);
void launch_plugin_set_loaded(LaunchPlugin *self, gboolean loaded, const gchar *error_message);
void launch_plugin_set_registering(LaunchPlugin *self, gboolean registering);
gboolean launch_plugin_is_registering(LaunchPlugin *self);

/* calls the native handlers connected for @hook; FALSE + error on failure */
gboolean launch_plugin_call_native_hooks(LaunchPlugin *self, const gchar *hook, GVariant *payload, GVariant **result,
                                         GError **error);
gboolean launch_plugin_has_native_hooks(LaunchPlugin *self);

/* -- the host API shared by the runtimes (launch-plugin-host.c) -- */

GVariant *launch_plugin_item_payload(LaunchItem *item);
void      launch_plugin_host_log(LaunchPlugin *plugin, const gchar *message);
GVariant *launch_plugin_host_item(LaunchPlugin *plugin, const gchar *id_or_title);
gchar   **launch_plugin_host_find(LaunchPlugin *plugin, const gchar *text);
gboolean  launch_plugin_host_tag(LaunchPlugin *plugin, const gchar *item, const gchar *tag, gboolean add,
                                 GError **error);
gboolean  launch_plugin_host_note(LaunchPlugin *plugin, const gchar *item, const gchar *text, GError **error);
gboolean  launch_plugin_host_set_metadata(LaunchPlugin *plugin, const gchar *item, const gchar *key,
                                          const gchar *value, GError **error);
gboolean  launch_plugin_host_launch(LaunchPlugin *plugin, const gchar *item, const gchar *profile, GError **error);

/* -- the runtimes -- */

LaunchPluginRuntime *launch_lua_runtime_new(LaunchConfig *config);
LaunchPluginRuntime *launch_suet_runtime_new(LaunchConfig *config);
LaunchPluginRuntime *launch_native_runtime_new(void);
LaunchPluginRuntime *launch_plugin_runtime_new_for_name(const gchar *name, LaunchConfig *config, GError **error);

/* -- script providers (Lua) -- */

LaunchProvider *launch_script_provider_new(LaunchPlugin *plugin, LaunchPluginRuntime *runtime, const gchar *id,
                                           const gchar *name, gboolean can_scan);

G_END_DECLS

#endif /* LAUNCH_PLUGIN_PRIVATE_H */
