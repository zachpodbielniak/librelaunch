/* plugin.c - hello-crispy: an example native librelaunch plugin
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Compiled by crispy (gnu89, against <librelaunch.h>) the first time it is
 * loaded and cached after.  Native plugins are trusted: they run in the
 * process with the whole library API (launch_plugin_get_app()).
 */

#include <librelaunch.h>

/* what librelaunch looks up in the module */
extern const guint launch_plugin_abi_version;
gboolean launch_plugin_register(LaunchPlugin *plugin, GError **error);

/* the ABI this plugin was written for */
const guint launch_plugin_abi_version = LAUNCH_PLUGIN_ABI_VERSION;

/* before-launch: one environment variable for every program */
static gboolean
before_launch(
	LaunchPlugin  *plugin,
	const gchar   *hook,
	GVariant      *payload,
	GVariant     **result,
	gpointer       user_data,
	GError       **error
){
	GVariantDict answer;
	GVariantDict env;

	(void)plugin;
	(void)hook;
	(void)payload;
	(void)user_data;
	(void)error;
	g_variant_dict_init(&env, NULL);
	g_variant_dict_insert(&env, "LIBRELAUNCH_HELLO_CRISPY", "s", "1");
	g_variant_dict_init(&answer, NULL);
	g_variant_dict_insert_value(&answer, "env", g_variant_dict_end(&env));
	*result = g_variant_dict_end(&answer);
	return TRUE;
}

/* command: how many items the library holds */
static gboolean
command(
	LaunchPlugin  *plugin,
	const gchar   *hook,
	GVariant      *payload,
	GVariant     **result,
	gpointer       user_data,
	GError       **error
){
	GVariantDict answer;
	LaunchLibrary *library;
	gchar *text;

	(void)hook;
	(void)payload;
	(void)user_data;
	(void)error;
	library = launch_app_get_library(launch_plugin_get_app(plugin));
	text = g_strdup_printf("%u items", g_list_model_get_n_items(G_LIST_MODEL(library)));
	g_variant_dict_init(&answer, NULL);
	g_variant_dict_insert(&answer, "output", "s", text);
	*result = g_variant_dict_end(&answer);
	g_free(text);
	return TRUE;
}

gboolean
launch_plugin_register(
	LaunchPlugin  *plugin,
	GError       **error
){
	launch_plugin_connect_hook(plugin, LAUNCH_HOOK_BEFORE_LAUNCH, before_launch, NULL, NULL);
	launch_plugin_connect_hook(plugin, LAUNCH_HOOK_COMMAND, command, NULL, NULL);
	return launch_plugin_register_command(plugin, "count", "How many items the library holds", error);
}
