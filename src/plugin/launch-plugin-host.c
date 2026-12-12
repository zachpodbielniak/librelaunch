/* launch-plugin-host.c - what a plugin may ask of librelaunch
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The one host API behind every runtime's bindings (launch.* in Lua, the
 * `launch` module in Tallow; native plugins call the library directly).
 * Reading the library needs nothing; changing it needs the "write"
 * capability, launching "launch".  Each refusal is LAUNCH_ERROR_DENIED.
 */

#include "plugin/launch-plugin-private.h"

/**
 * launch_plugin_item_payload: (skip)
 * @item: an item
 *
 * Returns: (transfer floating): the item as an a{sv}: id, title, kind,
 *   provider, provider_ref, description, favorite, rating, status,
 *   playtime, launch_count, tags
 */
GVariant *
launch_plugin_item_payload(
	LaunchItem *item
){
	GVariantDict dict;
	const gchar * const *tags = launch_item_get_tags(item);

	g_variant_dict_init(&dict, NULL);
	g_variant_dict_insert(&dict, "id", "s", launch_item_get_id(item));
	g_variant_dict_insert(&dict, "title", "s", launch_item_get_title(item));
	g_variant_dict_insert(&dict, "kind", "s", launch_enum_to_nick(LAUNCH_TYPE_ITEM_KIND, launch_item_get_kind(item)));
	g_variant_dict_insert(&dict, "provider", "s", launch_item_get_provider(item));
	g_variant_dict_insert(&dict, "provider_ref", "s", launch_item_get_provider_ref(item));
	g_variant_dict_insert(&dict, "description", "s", launch_item_get_description(item));
	g_variant_dict_insert(&dict, "favorite", "b", launch_item_get_favorite(item));
	g_variant_dict_insert(&dict, "rating", "i", (gint32)launch_item_get_rating(item));
	g_variant_dict_insert(&dict, "status", "s",
	                      launch_enum_to_nick(LAUNCH_TYPE_ITEM_STATUS, launch_item_get_status(item)));
	g_variant_dict_insert(&dict, "playtime", "x", (gint64)launch_item_get_playtime(item));
	g_variant_dict_insert(&dict, "launch_count", "x", (gint64)launch_item_get_launch_count(item));
	g_variant_dict_insert_value(&dict, "tags", g_variant_new_strv(tags, -1));
	return g_variant_dict_end(&dict);
}

static LaunchLibrary *
library_of(
	LaunchPlugin *plugin
){
	LaunchApp *app = launch_plugin_get_app(plugin);

	return app != NULL ? launch_app_get_library(app) : NULL;
}

void
launch_plugin_host_log(
	LaunchPlugin *plugin,
	const gchar  *message
){
	g_autofree gchar *clean = g_strdup(message != NULL ? message : "");

	/* one line, printable: a plugin cannot forge log lines */
	g_strdelimit(clean, "\n\r\t\033", ' ');
	g_message("plugin %s: %s", launch_plugin_get_id(plugin), clean);
}

GVariant *
launch_plugin_host_item(
	LaunchPlugin *plugin,
	const gchar  *id_or_title
){
	LaunchLibrary *library = library_of(plugin);
	LaunchItem *item;

	if (library == NULL || id_or_title == NULL)
		return NULL;
	item = launch_library_lookup(library, id_or_title, NULL);
	return item != NULL ? launch_plugin_item_payload(item) : NULL;
}

gchar **
launch_plugin_host_find(
	LaunchPlugin *plugin,
	const gchar  *text
){
	LaunchLibrary *library = library_of(plugin);
	g_autoptr(GListModel) found = NULL;
	GPtrArray *ids = g_ptr_array_new();
	guint i;

	if (library != NULL && text != NULL)
		found = launch_library_search(library, text, NULL);
	for (i = 0; found != NULL && i < g_list_model_get_n_items(found) && i < 100; i++)
	{
		g_autoptr(LaunchItem) item = g_list_model_get_item(found, i);

		g_ptr_array_add(ids, g_strdup(launch_item_get_id(item)));
	}
	g_ptr_array_add(ids, NULL);
	return (gchar **)g_ptr_array_free(ids, FALSE);
}

/* the item for a write, after the capability check */
static LaunchItem *
writable_item(
	LaunchPlugin  *plugin,
	const gchar   *item,
	const gchar   *capability,
	GError       **error
){
	LaunchLibrary *library;

	if (!launch_plugin_check_capability(plugin, capability, error))
		return NULL;
	library = library_of(plugin);
	if (library == NULL)
	{
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "the plugin is not attached to a library");
		return NULL;
	}
	return launch_library_lookup(library, item, error);
}

gboolean
launch_plugin_host_tag(
	LaunchPlugin  *plugin,
	const gchar   *item,
	const gchar   *tag,
	gboolean       add,
	GError       **error
){
	LaunchItem *found = writable_item(plugin, item, LAUNCH_CAPABILITY_WRITE, error);

	if (found == NULL)
		return FALSE;
	return add ? launch_library_add_tag(library_of(plugin), launch_item_get_id(found), tag, error)
	           : launch_library_remove_tag(library_of(plugin), launch_item_get_id(found), tag, error);
}

gboolean
launch_plugin_host_note(
	LaunchPlugin  *plugin,
	const gchar   *item,
	const gchar   *text,
	GError       **error
){
	g_autoptr(LaunchNote) note = NULL;
	LaunchItem *found = writable_item(plugin, item, LAUNCH_CAPABILITY_WRITE, error);

	if (found == NULL)
		return FALSE;
	note = launch_library_add_note(library_of(plugin), launch_item_get_id(found), text, error);
	return note != NULL;
}

gboolean
launch_plugin_host_set_metadata(
	LaunchPlugin  *plugin,
	const gchar   *item,
	const gchar   *key,
	const gchar   *value,
	GError       **error
){
	g_autofree gchar *source = NULL;
	LaunchItem *found = writable_item(plugin, item, LAUNCH_CAPABILITY_WRITE, error);

	if (found == NULL)
		return FALSE;
	/* recorded as the plugin's, so your own values still win */
	source = g_strdup_printf("plugin:%s", launch_plugin_get_id(plugin));
	return launch_library_set_metadata(library_of(plugin), launch_item_get_id(found), key, value, source, error);
}

gboolean
launch_plugin_host_launch(
	LaunchPlugin  *plugin,
	const gchar   *item,
	const gchar   *profile,
	GError       **error
){
	LaunchItem *found = writable_item(plugin, item, LAUNCH_CAPABILITY_LAUNCH, error);
	LaunchApp *app = launch_plugin_get_app(plugin);

	if (found == NULL)
		return FALSE;
	return launch_service_launch(launch_app_get_service(app), found, profile, error) != NULL;
}
