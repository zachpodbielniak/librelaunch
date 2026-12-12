/* launch-library-transfer.c - exporting and importing the library as YAML
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The export is a plain YAML document: one entry per item with its
 * fields, tags, profiles, notes, links and metadata.  Importing merges by
 * (provider, reference), so importing the same file twice changes
 * nothing the second time, and it never deletes anything.
 */

#include <string.h>
#include <yaml-glib.h>
#include "store/launch-library-private.h"

#define EXPORT_FORMAT "librelaunch-library"
#define EXPORT_VERSION (1)

/* -- export ---------------------------------------------------------------- */

static YamlNode *
strv_node(
	const gchar * const *strv
){
	g_autoptr(YamlSequence) seq = NULL;
	guint i;

	seq = yaml_sequence_new();
	for (i = 0; strv != NULL && strv[i] != NULL; i++)
		yaml_sequence_add_string_element(seq, strv[i]);
	return yaml_node_new_sequence(seq);
}

/* sets a member from a node it then drops (set_member takes its own ref) */
static void
take_member(
	YamlMapping *mapping,
	const gchar *name,
	YamlNode    *node
){
	yaml_mapping_set_member(mapping, name, node);
	yaml_node_unref(node);
}

static YamlNode *
profile_node(
	LaunchProfile *profile
){
	g_autoptr(YamlMapping) map = NULL;

	map = yaml_mapping_new();
	yaml_mapping_set_string_member(map, "name", launch_profile_get_name(profile));
	yaml_mapping_set_boolean_member(map, "default", launch_profile_get_is_default(profile));
#define TEXT(key, getter) \
	if (*getter(profile) != '\0') yaml_mapping_set_string_member(map, key, getter(profile));
	TEXT("command", launch_profile_get_command)
	TEXT("working_dir", launch_profile_get_working_dir)
	TEXT("runner", launch_profile_get_runner)
	TEXT("sandbox", launch_profile_get_sandbox)
	TEXT("gpu", launch_profile_get_gpu)
	TEXT("pre_launch", launch_profile_get_pre_launch)
	TEXT("post_exit", launch_profile_get_post_exit)
	TEXT("via_item", launch_profile_get_via_item)
	TEXT("provider_data", launch_profile_get_provider_data)
#undef TEXT
	if (launch_profile_get_args(profile)[0] != NULL)
		take_member(map, "args", strv_node(launch_profile_get_args(profile)));
	if (launch_profile_get_env(profile)[0] != NULL)
		take_member(map, "env", strv_node(launch_profile_get_env(profile)));
	if (launch_profile_get_wrappers(profile)[0] != NULL)
		take_member(map, "wrappers", strv_node(launch_profile_get_wrappers(profile)));
	return yaml_node_new_mapping(map);
}

static YamlNode *
item_node(
	LaunchLibrary *self,
	LaunchItem    *item
){
	g_autoptr(YamlMapping) map = NULL;
	g_autoptr(YamlSequence) profiles = NULL;
	g_autoptr(YamlSequence) notes = NULL;
	g_autoptr(YamlSequence) links = NULL;
	g_autoptr(YamlMapping) metadata = NULL;
	g_autoptr(GListModel) profile_list = NULL;
	g_autoptr(GPtrArray) note_list = NULL;
	g_autoptr(GPtrArray) link_list = NULL;
	g_autoptr(GPtrArray) meta_list = NULL;
	const gchar *id;
	guint i;

	id = launch_item_get_id(item);
	map = yaml_mapping_new();
	yaml_mapping_set_string_member(map, "id", id);
	yaml_mapping_set_string_member(map, "title", launch_item_get_title(item));
	yaml_mapping_set_string_member(map, "sort_title", launch_item_get_sort_title(item));
	yaml_mapping_set_string_member(map, "kind", launch_enum_to_nick(LAUNCH_TYPE_ITEM_KIND, launch_item_get_kind(item)));
	yaml_mapping_set_string_member(map, "provider", launch_item_get_provider(item));
	yaml_mapping_set_string_member(map, "provider_ref", launch_item_get_provider_ref(item));
	if (*launch_item_get_icon(item) != '\0')
		yaml_mapping_set_string_member(map, "icon", launch_item_get_icon(item));
	if (*launch_item_get_description(item) != '\0')
		yaml_mapping_set_string_member(map, "description", launch_item_get_description(item));
	yaml_mapping_set_boolean_member(map, "favorite", launch_item_get_favorite(item));
	yaml_mapping_set_boolean_member(map, "hidden", launch_item_get_hidden(item));
	yaml_mapping_set_int_member(map, "rating", launch_item_get_rating(item));
	yaml_mapping_set_string_member(map, "status",
	                               launch_enum_to_nick(LAUNCH_TYPE_ITEM_STATUS, launch_item_get_status(item)));
	yaml_mapping_set_int_member(map, "playtime", launch_item_get_playtime(item));
	take_member(map, "user_fields", strv_node(launch_item_get_user_fields(item)));
	take_member(map, "tags", strv_node(launch_item_get_tags(item)));

	profiles = yaml_sequence_new();
	profile_list = launch_library_list_profiles(self, id);
	for (i = 0; i < g_list_model_get_n_items(profile_list); i++)
	{
		g_autoptr(LaunchProfile) profile = g_list_model_get_item(profile_list, i);
		YamlNode *node = profile_node(profile);

		yaml_sequence_add_element(profiles, node);
		yaml_node_unref(node);
	}
	take_member(map, "profiles", yaml_node_new_sequence(profiles));

	notes = yaml_sequence_new();
	note_list = launch_library_list_notes(self, id);
	for (i = 0; i < note_list->len; i++)
		yaml_sequence_add_string_element(notes, ((LaunchNote *)g_ptr_array_index(note_list, i))->text);
	take_member(map, "notes", yaml_node_new_sequence(notes));

	links = yaml_sequence_new();
	link_list = launch_library_list_links(self, id);
	for (i = 0; i < link_list->len; i++)
	{
		LaunchLink *link = g_ptr_array_index(link_list, i);
		g_autoptr(YamlMapping) entry = yaml_mapping_new();
		YamlNode *node;

		yaml_mapping_set_string_member(entry, "url", link->url);
		yaml_mapping_set_string_member(entry, "label", link->label);
		yaml_mapping_set_string_member(entry, "kind", link->kind);
		node = yaml_node_new_mapping(entry);
		yaml_sequence_add_element(links, node);
		yaml_node_unref(node);
	}
	take_member(map, "links", yaml_node_new_sequence(links));

	metadata = yaml_mapping_new();
	meta_list = launch_library_list_metadata(self, id);
	for (i = 0; i < meta_list->len; i++)
	{
		LaunchMetadataEntry *entry = g_ptr_array_index(meta_list, i);

		yaml_mapping_set_string_member(metadata, entry->key, entry->value);
	}
	take_member(map, "metadata", yaml_node_new_mapping(metadata));
	return yaml_node_new_mapping(map);
}

/**
 * launch_library_export:
 * @self: a #LaunchLibrary
 * @error: return location for a #GError
 *
 * Renders the whole library (items, tags, profiles, notes, links,
 * metadata, collections) as one YAML document, for backups and moving
 * to another machine.  Playtime is included; session history and
 * artwork files are not.
 *
 * Returns: (transfer full) (nullable): the YAML document
 */
gchar *
launch_library_export(
	LaunchLibrary  *self,
	GError        **error
){
	g_autoptr(YamlMapping) root = NULL;
	g_autoptr(YamlSequence) items = NULL;
	g_autoptr(YamlSequence) collections = NULL;
	g_autoptr(YamlGenerator) generator = NULL;
	g_autoptr(YamlNode) root_node = NULL;
	GListModel *collection_list;
	gsize len;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);

	root = yaml_mapping_new();
	yaml_mapping_set_string_member(root, "format", EXPORT_FORMAT);
	yaml_mapping_set_int_member(root, "version", EXPORT_VERSION);
	items = yaml_sequence_new();
	for (i = 0; i < self->items->len; i++)
	{
		YamlNode *node = item_node(self, g_ptr_array_index(self->items, i));

		yaml_sequence_add_element(items, node);
		yaml_node_unref(node);
	}
	take_member(root, "items", yaml_node_new_sequence(items));

	collections = yaml_sequence_new();
	collection_list = launch_library_get_collections(self);
	for (i = 0; i < g_list_model_get_n_items(collection_list); i++)
	{
		g_autoptr(LaunchCollection) collection = g_list_model_get_item(collection_list, i);
		g_autoptr(YamlMapping) entry = yaml_mapping_new();
		g_autoptr(YamlSequence) members = yaml_sequence_new();
		YamlNode *node;

		yaml_mapping_set_string_member(entry, "name", launch_collection_get_name(collection));
		yaml_mapping_set_string_member(entry, "description", launch_collection_get_description(collection));
		yaml_mapping_set_string_member(entry, "icon", launch_collection_get_icon(collection));
		yaml_mapping_set_string_member(entry, "query", launch_collection_get_query(collection));
		if (!launch_collection_is_smart(collection))
		{
			g_autoptr(GListModel) list = launch_library_list_collection_items(self, launch_collection_get_id(collection),
			                                                                  NULL);
			guint j;

			for (j = 0; list != NULL && j < g_list_model_get_n_items(list); j++)
			{
				g_autoptr(LaunchItem) item = g_list_model_get_item(list, j);
				g_autofree gchar *key = g_strdup_printf("%s:%s", launch_item_get_provider(item),
				                                        launch_item_get_provider_ref(item));

				yaml_sequence_add_string_element(members, key);
			}
		}
		take_member(entry, "members", yaml_node_new_sequence(members));
		node = yaml_node_new_mapping(entry);
		yaml_sequence_add_element(collections, node);
		yaml_node_unref(node);
	}
	take_member(root, "collections", yaml_node_new_sequence(collections));

	root_node = yaml_node_new_mapping(root);
	generator = yaml_generator_new();
	yaml_generator_set_root(generator, root_node);
	return yaml_generator_to_data(generator, &len, error);
}

/* -- import ----------------------------------------------------------------- */

/* a string member or @fallback */
static const gchar *
str_member(
	YamlMapping *map,
	const gchar *name,
	const gchar *fallback
){
	YamlNode *node;

	node = yaml_mapping_get_member(map, name);
	if (node == NULL || yaml_node_get_node_type(node) != YAML_NODE_SCALAR)
		return fallback;
	return yaml_node_get_scalar(node);
}

/* a sequence member of strings as a vector (never NULL) */
static gchar **
strv_member(
	YamlMapping *map,
	const gchar *name
){
	YamlNode *node;
	YamlSequence *seq;
	GPtrArray *out;
	guint i;

	out = g_ptr_array_new();
	node = yaml_mapping_get_member(map, name);
	if (node != NULL && yaml_node_get_node_type(node) == YAML_NODE_SEQUENCE)
	{
		seq = yaml_node_get_sequence(node);
		for (i = 0; i < yaml_sequence_get_length(seq); i++)
		{
			YamlNode *element = yaml_sequence_get_element(seq, i);

			if (yaml_node_get_node_type(element) == YAML_NODE_SCALAR)
				g_ptr_array_add(out, g_strdup(yaml_node_get_scalar(element)));
		}
	}
	g_ptr_array_add(out, NULL);
	return (gchar **)g_ptr_array_free(out, FALSE);
}

static gboolean
bool_member(
	YamlMapping *map,
	const gchar *name
){
	return g_strcmp0(str_member(map, name, "false"), "true") == 0;
}

/* applies one exported profile to @item_id (updating a same-named one) */
static gboolean
import_profile(
	LaunchLibrary  *self,
	const gchar    *item_id,
	YamlMapping    *map,
	GError        **error
){
	g_autoptr(LaunchProfile) profile = NULL;
	g_auto(GStrv) args = NULL;
	g_auto(GStrv) env = NULL;
	g_auto(GStrv) wrappers = NULL;
	const gchar *name;

	name = str_member(map, "name", "Default");
	profile = launch_library_find_profile(self, item_id, name, NULL);
	if (profile == NULL)
		profile = launch_profile_new(name);
	launch_profile_set_command(profile, str_member(map, "command", ""));
	launch_profile_set_working_dir(profile, str_member(map, "working_dir", ""));
	launch_profile_set_runner(profile, str_member(map, "runner", ""));
	launch_profile_set_sandbox(profile, str_member(map, "sandbox", ""));
	launch_profile_set_gpu(profile, str_member(map, "gpu", ""));
	launch_profile_set_pre_launch(profile, str_member(map, "pre_launch", ""));
	launch_profile_set_post_exit(profile, str_member(map, "post_exit", ""));
	launch_profile_set_provider_data(profile, str_member(map, "provider_data", ""));
	args = strv_member(map, "args");
	env = strv_member(map, "env");
	wrappers = strv_member(map, "wrappers");
	launch_profile_set_args(profile, (const gchar * const *)args);
	launch_profile_set_env(profile, (const gchar * const *)env);
	launch_profile_set_wrappers(profile, (const gchar * const *)wrappers);
	/* via items name ids of the exporting library: resolved after all
	 * items exist, see import_via() */
	if (!launch_library_save_profile(self, item_id, profile, error))
		return FALSE;
	if (bool_member(map, "default"))
		return launch_library_set_default_profile(self, launch_profile_get_id(profile), error);
	return TRUE;
}

/* applies one exported item; returns the library's item (borrowed) */
static LaunchItem *
import_item(
	LaunchLibrary  *self,
	YamlMapping    *map,
	gboolean       *added,
	GError        **error
){
	g_auto(GStrv) tags = NULL;
	g_auto(GStrv) user_fields = NULL;
	g_auto(GStrv) notes = NULL;
	g_autoptr(GPtrArray) existing_notes = NULL;
	g_autoptr(GPtrArray) existing_links = NULL;
	const gchar *provider;
	const gchar *ref;
	LaunchItem *item;
	YamlNode *node;
	gint value;
	guint i;
	guint j;

	provider = str_member(map, "provider", NULL);
	ref = str_member(map, "provider_ref", "");
	if (provider == NULL || str_member(map, "title", NULL) == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "an item needs a title and a provider");
		return NULL;
	}

	/* find (by provider and reference) or create */
	*added = FALSE;
	item = *ref != '\0' ? launch_library_find_item(self, provider, ref) : NULL;
	if (item == NULL)
	{
		g_autoptr(LaunchItem) fresh = launch_item_new(str_member(map, "title", ""), LAUNCH_ITEM_KIND_APP, provider,
		                                              ref);

		if (!launch_library_add_item(self, fresh, NULL, error))
			return NULL;
		item = launch_library_get_item_by_id(self, launch_item_get_id(fresh));
		*added = TRUE;
	}

	/* provider-owned fields only where the exporting user had edited them
	 * (or the item is new here): they stay user fields, the rest stay the
	 * provider's to update on rescans */
	user_fields = strv_member(map, "user_fields");
#define OWNED(field) (*added || g_strv_contains((const gchar * const *)user_fields, field))
	if (OWNED("title"))
		launch_item_set_title(item, str_member(map, "title", launch_item_get_title(item)));
	if (OWNED("sort_title"))
		launch_item_set_sort_title(item, str_member(map, "sort_title", ""));
	if (OWNED("kind") && launch_enum_from_nick(LAUNCH_TYPE_ITEM_KIND, str_member(map, "kind", NULL), &value))
		launch_item_set_kind(item, value);
	if (OWNED("icon"))
		launch_item_set_icon(item, str_member(map, "icon", launch_item_get_icon(item)));
	if (OWNED("description"))
		launch_item_set_description(item, str_member(map, "description", launch_item_get_description(item)));
#undef OWNED
	launch_item_set_favorite(item, bool_member(map, "favorite"));
	launch_item_set_hidden(item, bool_member(map, "hidden"));
	launch_item_set_rating(item, (guint)g_ascii_strtoull(str_member(map, "rating", "0"), NULL, 10));
	if (launch_enum_from_nick(LAUNCH_TYPE_ITEM_STATUS, str_member(map, "status", NULL), &value))
		launch_item_set_status(item, value);
	if (!launch_library_save_item(self, item, error))
		return NULL;

	tags = strv_member(map, "tags");
	if (!launch_library_set_tags(self, launch_item_get_id(item), (const gchar * const *)tags, error))
		return NULL;

	/* profiles */
	node = yaml_mapping_get_member(map, "profiles");
	if (node != NULL && yaml_node_get_node_type(node) == YAML_NODE_SEQUENCE)
	{
		YamlSequence *seq = yaml_node_get_sequence(node);

		for (i = 0; i < yaml_sequence_get_length(seq); i++)
		{
			YamlNode *element = yaml_sequence_get_element(seq, i);

			if (yaml_node_get_node_type(element) == YAML_NODE_MAPPING &&
			    !import_profile(self, launch_item_get_id(item), yaml_node_get_mapping(element), error))
				return NULL;
		}
	}

	/* notes and links: added unless an identical one exists */
	notes = strv_member(map, "notes");
	existing_notes = launch_library_list_notes(self, launch_item_get_id(item));
	for (i = 0; notes[i] != NULL; i++)
	{
		gboolean have = FALSE;

		for (j = 0; j < existing_notes->len && !have; j++)
			have = g_strcmp0(((LaunchNote *)g_ptr_array_index(existing_notes, j))->text, notes[i]) == 0;
		if (!have)
		{
			g_autoptr(LaunchNote) note = launch_library_add_note(self, launch_item_get_id(item), notes[i], error);

			if (note == NULL)
				return NULL;
		}
	}
	existing_links = launch_library_list_links(self, launch_item_get_id(item));
	node = yaml_mapping_get_member(map, "links");
	if (node != NULL && yaml_node_get_node_type(node) == YAML_NODE_SEQUENCE)
	{
		YamlSequence *seq = yaml_node_get_sequence(node);

		for (i = 0; i < yaml_sequence_get_length(seq); i++)
		{
			YamlNode *element = yaml_sequence_get_element(seq, i);
			YamlMapping *link_map;
			const gchar *url;
			gboolean have = FALSE;

			if (yaml_node_get_node_type(element) != YAML_NODE_MAPPING)
				continue;
			link_map = yaml_node_get_mapping(element);
			url = str_member(link_map, "url", NULL);
			for (j = 0; j < existing_links->len && !have; j++)
				have = g_strcmp0(((LaunchLink *)g_ptr_array_index(existing_links, j))->url, url) == 0;
			if (url != NULL && !have)
			{
				g_autoptr(LaunchLink) link = launch_library_add_link(self, launch_item_get_id(item), url,
				                                                     str_member(link_map, "label", NULL),
				                                                     str_member(link_map, "kind", NULL), error);

				if (link == NULL)
					return NULL;
			}
		}
	}

	/* metadata, as the user's */
	node = yaml_mapping_get_member(map, "metadata");
	if (node != NULL && yaml_node_get_node_type(node) == YAML_NODE_MAPPING)
	{
		YamlMapping *meta = yaml_node_get_mapping(node);

		for (i = 0; i < yaml_mapping_get_size(meta); i++)
		{
			const gchar *key = yaml_mapping_get_key(meta, i);
			YamlNode *value_node = yaml_mapping_get_value(meta, i);

			if (yaml_node_get_node_type(value_node) == YAML_NODE_SCALAR &&
			    !launch_library_set_metadata(self, launch_item_get_id(item), key, yaml_node_get_scalar(value_node),
			                                 "user", error))
				return NULL;
		}
	}
	return item;
}

/**
 * launch_library_import:
 * @self: a #LaunchLibrary
 * @text: a document from launch_library_export()
 * @added: (out) (optional): items created
 * @updated: (out) (optional): items that existed and were updated
 * @error: return location for a #GError
 *
 * Merges an export into this library by (provider, reference): existing
 * items take the exported fields, tags, profiles (matched by name),
 * metadata, and any notes and links they do not have yet; missing items
 * are created.  Collections are created or updated by name, manual ones
 * with the members found here.  Nothing is deleted.  Importing the same
 * document twice changes nothing the second time.
 *
 * Returns: %TRUE on success
 */
gboolean
launch_library_import(
	LaunchLibrary  *self,
	const gchar    *text,
	guint          *added,
	guint          *updated,
	GError        **error
){
	g_autoptr(YamlParser) parser = NULL;
	g_autoptr(GError) local = NULL;
	g_autoptr(GHashTable) old_ids = NULL;
	YamlMapping *root;
	YamlNode *node;
	guint n_added;
	guint n_updated;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);
	g_return_val_if_fail(text != NULL, FALSE);

	parser = yaml_parser_new();
	if (!yaml_parser_load_from_data(parser, text, -1, &local) || yaml_parser_get_root(parser) == NULL ||
	    yaml_node_get_node_type(yaml_parser_get_root(parser)) != YAML_NODE_MAPPING)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "not a librelaunch export: %s",
		            local != NULL ? local->message : "the top level is not a mapping");
		return FALSE;
	}
	root = yaml_node_get_mapping(yaml_parser_get_root(parser));
	if (g_strcmp0(str_member(root, "format", NULL), EXPORT_FORMAT) != 0)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "not a librelaunch export (format: %s)",
		            str_member(root, "format", "missing"));
		return FALSE;
	}

	/* items; remember exported id -> new id for via items */
	n_added = 0;
	n_updated = 0;
	old_ids = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	node = yaml_mapping_get_member(root, "items");
	if (node != NULL && yaml_node_get_node_type(node) == YAML_NODE_SEQUENCE)
	{
		YamlSequence *seq = yaml_node_get_sequence(node);

		for (i = 0; i < yaml_sequence_get_length(seq); i++)
		{
			YamlNode *element = yaml_sequence_get_element(seq, i);
			LaunchItem *item;
			gboolean was_added;

			if (yaml_node_get_node_type(element) != YAML_NODE_MAPPING)
				continue;
			item = import_item(self, yaml_node_get_mapping(element), &was_added, error);
			if (item == NULL)
				return FALSE;
			if (was_added)
				n_added++;
			else
				n_updated++;
			g_hash_table_insert(old_ids, g_strdup(str_member(yaml_node_get_mapping(element), "id", "")),
			                    g_strdup(launch_item_get_id(item)));
		}

		/* second pass: via items, now that every item exists here */
		for (i = 0; i < yaml_sequence_get_length(seq); i++)
		{
			YamlNode *element = yaml_sequence_get_element(seq, i);
			YamlMapping *map;
			YamlNode *profiles;
			const gchar *new_id;
			guint j;

			if (yaml_node_get_node_type(element) != YAML_NODE_MAPPING)
				continue;
			map = yaml_node_get_mapping(element);
			new_id = g_hash_table_lookup(old_ids, str_member(map, "id", ""));
			profiles = yaml_mapping_get_member(map, "profiles");
			if (new_id == NULL || profiles == NULL || yaml_node_get_node_type(profiles) != YAML_NODE_SEQUENCE)
				continue;
			for (j = 0; j < yaml_sequence_get_length(yaml_node_get_sequence(profiles)); j++)
			{
				YamlNode *p = yaml_sequence_get_element(yaml_node_get_sequence(profiles), j);
				const gchar *via;
				const gchar *via_new;
				g_autoptr(LaunchProfile) profile = NULL;

				if (yaml_node_get_node_type(p) != YAML_NODE_MAPPING)
					continue;
				via = str_member(yaml_node_get_mapping(p), "via_item", "");
				via_new = *via != '\0' ? g_hash_table_lookup(old_ids, via) : NULL;
				if (via_new == NULL)
					continue;
				profile = launch_library_find_profile(self, new_id, str_member(yaml_node_get_mapping(p), "name", ""),
				                                      NULL);
				if (profile == NULL)
					continue;
				launch_profile_set_via_item(profile, via_new);
				if (!launch_library_save_profile(self, new_id, profile, error))
					return FALSE;
			}
		}
	}

	/* collections, by name */
	node = yaml_mapping_get_member(root, "collections");
	if (node != NULL && yaml_node_get_node_type(node) == YAML_NODE_SEQUENCE)
	{
		YamlSequence *seq = yaml_node_get_sequence(node);

		for (i = 0; i < yaml_sequence_get_length(seq); i++)
		{
			YamlNode *element = yaml_sequence_get_element(seq, i);
			g_autoptr(LaunchCollection) fresh = NULL;
			g_auto(GStrv) members = NULL;
			LaunchCollection *collection;
			YamlMapping *map;
			guint j;

			if (yaml_node_get_node_type(element) != YAML_NODE_MAPPING)
				continue;
			map = yaml_node_get_mapping(element);
			collection = launch_library_get_collection(self, str_member(map, "name", ""));
			if (collection == NULL)
				collection = fresh = launch_collection_new(str_member(map, "name", ""), NULL);
			launch_collection_set_description(collection, str_member(map, "description", ""));
			launch_collection_set_icon(collection, str_member(map, "icon", ""));
			launch_collection_set_query(collection, str_member(map, "query", ""));
			if (!launch_library_save_collection(self, collection, error))
				return FALSE;
			members = strv_member(map, "members");
			for (j = 0; members[j] != NULL; j++)
			{
				g_auto(GStrv) parts = g_strsplit(members[j], ":", 2);
				LaunchItem *member;

				if (parts[0] == NULL || parts[1] == NULL)
					continue;
				member = launch_library_find_item(self, parts[0], parts[1]);
				if (member != NULL)
					launch_library_add_to_collection(self, launch_collection_get_id(collection),
					                                 launch_item_get_id(member), NULL);
			}
		}
	}
	if (added != NULL)
		*added = n_added;
	if (updated != NULL)
		*updated = n_updated;
	return TRUE;
}
