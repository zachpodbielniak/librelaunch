/* launch-control-methods.c - the library's control-socket methods
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Every method is a thin translation onto LaunchLibrary, LaunchService,
 * LaunchConfig or LQL, the same calls the CLI and GTK client make, so the
 * socket can never disagree with them about validation.  Item arguments
 * ("item") accept an id, an 8+ character id prefix or a title, as the
 * CLI does.  Signals from the library, the running sessions and the
 * configuration are forwarded as events.
 */

#include <string.h>

#include "control/launch-control-private.h"

/* -- helpers -------------------------------------------------------------- */

/* a node owning @array (json_node_init_array() would add a reference) */
static JsonNode *
take_array(
	JsonArray *array
){
	JsonNode *node = json_node_new(JSON_NODE_ARRAY);

	json_node_take_array(node, array);
	return node;
}

#define APP(server)     (launch_control_server_get_app(server))
#define LIBRARY(server) (launch_app_get_library(APP(server)))
#define SERVICE(server) (launch_app_get_service(APP(server)))
#define CONFIG(server)  (launch_app_get_config(APP(server)))

/* the item named by the "item" parameter (borrowed from the library),
 * or NULL after answering */
static LaunchItem *
param_item(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv
){
	g_autoptr(GError) error = NULL;
	const gchar *name;
	LaunchItem *item;

	name = launch_control_invocation_get_string(inv, "item", TRUE, &error);
	item = name != NULL ? launch_library_lookup(LIBRARY(server), name, &error) : NULL;
	if (item == NULL)
		launch_control_invocation_return_error(inv, error);
	return item;
}

/* a string parameter that must be there, or NULL after answering */
static const gchar *
param_required(
	LaunchControlInvocation *inv,
	const gchar             *member
){
	g_autoptr(GError) error = NULL;
	const gchar *value;

	value = launch_control_invocation_get_string(inv, member, TRUE, &error);
	if (value == NULL)
		launch_control_invocation_return_error(inv, error);
	return value;
}

static JsonNode *
model_to_array(
	GListModel *model,
	JsonNode *(*convert)(gpointer)
){
	JsonArray *array = json_array_new();
	guint i;

	for (i = 0; i < g_list_model_get_n_items(model); i++)
	{
		g_autoptr(GObject) object = g_list_model_get_item(model, i);

		json_array_add_element(array, convert(object));
	}
	return take_array(array);
}

static JsonNode *
records_to_array(
	GPtrArray *records,
	JsonNode *(*convert)(gconstpointer)
){
	JsonArray *array = json_array_new();
	guint i;

	for (i = 0; records != NULL && i < records->len; i++)
		json_array_add_element(array, convert(g_ptr_array_index(records, i)));
	return take_array(array);
}

static JsonNode *
ok_node(
	void
){
	return json_node_init_boolean(json_node_alloc(), TRUE);
}

/* -- items ---------------------------------------------------------------- */

/* items.list {kind, provider, tag, favorites, hidden, limit} */
static void
m_items_list(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	GListModel *model = G_LIST_MODEL(LIBRARY(server));
	const gchar *kind;
	const gchar *provider;
	const gchar *tag;
	gboolean favorites;
	gboolean hidden;
	gint64 limit;
	JsonArray *array;
	guint i;

	(void)user_data;
	kind = launch_control_invocation_get_string(inv, "kind", FALSE, NULL);
	provider = launch_control_invocation_get_string(inv, "provider", FALSE, NULL);
	tag = launch_control_invocation_get_string(inv, "tag", FALSE, NULL);
	favorites = launch_control_invocation_get_bool(inv, "favorites", FALSE);
	hidden = launch_control_invocation_get_bool(inv, "hidden", FALSE);
	limit = launch_control_invocation_get_int(inv, "limit", -1);
	array = json_array_new();
	for (i = 0; i < g_list_model_get_n_items(model) && (limit < 0 || json_array_get_length(array) < (guint)limit); i++)
	{
		g_autoptr(LaunchItem) item = g_list_model_get_item(model, i);

		if (launch_item_get_hidden(item) && !hidden)
			continue;
		if (favorites && !launch_item_get_favorite(item))
			continue;
		if (kind != NULL && g_strcmp0(kind, launch_enum_to_nick(LAUNCH_TYPE_ITEM_KIND, launch_item_get_kind(item))) != 0)
			continue;
		if (provider != NULL && g_strcmp0(provider, launch_item_get_provider(item)) != 0)
			continue;
		if (tag != NULL && !g_strv_contains(launch_item_get_tags(item), tag))
			continue;
		json_array_add_element(array, launch_item_to_json(item));
	}
	launch_control_invocation_return_value(inv, take_array(array));
}

static JsonNode *
item_convert(
	gpointer object
){
	return launch_item_to_json(object);
}

static JsonNode *
profile_convert(
	gpointer object
){
	return launch_profile_to_json(object);
}

/* items.get {item}: the item with profiles, notes, links, metadata and
 * its last sessions */
static void
m_items_get(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	LaunchItem *item = NULL;
	g_autoptr(GListModel) profiles = NULL;
	g_autoptr(GPtrArray) notes = NULL;
	g_autoptr(GPtrArray) links = NULL;
	g_autoptr(GPtrArray) metadata = NULL;
	g_autoptr(GPtrArray) sessions = NULL;
	JsonNode *root;
	JsonObject *object;
	const gchar *id;

	(void)user_data;
	item = param_item(server, inv);
	if (item == NULL)
		return;
	id = launch_item_get_id(item);
	root = launch_item_to_json(item);
	object = json_node_get_object(root);
	profiles = launch_library_list_profiles(LIBRARY(server), id);
	json_object_set_member(object, "profiles", model_to_array(profiles, profile_convert));
	notes = launch_library_list_notes(LIBRARY(server), id);
	json_object_set_member(object, "notes", records_to_array(notes, (JsonNode *(*)(gconstpointer))launch_note_to_json));
	links = launch_library_list_links(LIBRARY(server), id);
	json_object_set_member(object, "links", records_to_array(links, (JsonNode *(*)(gconstpointer))launch_link_to_json));
	metadata = launch_library_list_metadata(LIBRARY(server), id);
	json_object_set_member(object, "metadata",
	                       records_to_array(metadata, (JsonNode *(*)(gconstpointer))launch_metadata_entry_to_json));
	sessions = launch_library_list_sessions(LIBRARY(server), id, 10);
	json_object_set_member(object, "sessions",
	                       records_to_array(sessions, (JsonNode *(*)(gconstpointer))launch_session_record_to_json));
	launch_control_invocation_return_value(inv, root);
}

/* items.search {text} */
static void
m_items_search(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(GListModel) results = NULL;
	const gchar *text;

	(void)user_data;
	text = param_required(inv, "text");
	if (text == NULL)
		return;
	results = launch_library_search(LIBRARY(server), text, &error);
	if (results == NULL)
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	launch_control_invocation_return_value(inv, model_to_array(results, item_convert));
}

/* items.add {program, title, kind, provider} */
static void
m_items_add(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchItem) item = NULL;
	g_autofree gchar *title = NULL;
	const gchar *program;
	const gchar *kind;
	const gchar *provider;
	gint kind_value;

	(void)user_data;
	program = param_required(inv, "program");
	if (program == NULL)
		return;
	kind = launch_control_invocation_get_string(inv, "kind", FALSE, NULL);
	kind_value = LAUNCH_ITEM_KIND_GAME;
	if (kind != NULL && !launch_enum_from_nick(LAUNCH_TYPE_ITEM_KIND, kind, &kind_value))
	{
		launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_INVALID, "unknown kind (app, game, rom, tool, link)");
		return;
	}
	provider = launch_control_invocation_get_string(inv, "provider", FALSE, NULL);
	title = g_strdup(launch_control_invocation_get_string(inv, "title", FALSE, NULL));
	if (title == NULL)
		title = g_path_get_basename(program);
	item = launch_item_new(title, kind_value, provider != NULL ? provider : LAUNCH_PROVIDER_PATH, program);
	if (!launch_service_add_item(SERVICE(server), item, &error))
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	launch_control_invocation_return_value(inv, launch_item_to_json(item));
}

/* items.update {item, title, sort_title, kind, icon, description,
 * favorite, hidden, rating, status} */
static void
m_items_update(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	LaunchItem *item = NULL;
	JsonObject *params;
	const gchar *text;
	gint value;

	(void)user_data;
	item = param_item(server, inv);
	if (item == NULL)
		return;
	params = launch_control_invocation_get_params(inv);
	if ((text = launch_control_invocation_get_string(inv, "title", FALSE, NULL)) != NULL)
		launch_item_set_title(item, text);
	if ((text = launch_control_invocation_get_string(inv, "sort_title", FALSE, NULL)) != NULL)
		launch_item_set_sort_title(item, text);
	if ((text = launch_control_invocation_get_string(inv, "icon", FALSE, NULL)) != NULL)
		launch_item_set_icon(item, text);
	if ((text = launch_control_invocation_get_string(inv, "description", FALSE, NULL)) != NULL)
		launch_item_set_description(item, text);
	if ((text = launch_control_invocation_get_string(inv, "kind", FALSE, NULL)) != NULL)
	{
		if (!launch_enum_from_nick(LAUNCH_TYPE_ITEM_KIND, text, &value))
		{
			launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_INVALID, "unknown kind");
			return;
		}
		launch_item_set_kind(item, value);
	}
	if ((text = launch_control_invocation_get_string(inv, "status", FALSE, NULL)) != NULL)
	{
		if (!launch_enum_from_nick(LAUNCH_TYPE_ITEM_STATUS, text, &value))
		{
			launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_INVALID, "unknown status");
			return;
		}
		launch_item_set_status(item, value);
	}
	if (json_object_has_member(params, "favorite"))
		launch_item_set_favorite(item, launch_control_invocation_get_bool(inv, "favorite", FALSE));
	if (json_object_has_member(params, "hidden"))
		launch_item_set_hidden(item, launch_control_invocation_get_bool(inv, "hidden", FALSE));
	if (json_object_has_member(params, "rating"))
		launch_item_set_rating(item, (gint)launch_control_invocation_get_int(inv, "rating", 0));
	if (!launch_library_save_item(LIBRARY(server), item, &error))
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	launch_control_invocation_return_value(inv, launch_item_to_json(item));
}

/* items.remove {item} */
static void
m_items_remove(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	LaunchItem *item = NULL;

	(void)user_data;
	item = param_item(server, inv);
	if (item == NULL)
		return;
	if (!launch_library_remove_item(LIBRARY(server), launch_item_get_id(item), &error))
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	launch_control_invocation_return_value(inv, ok_node());
}

/* -- tags, notes, links, metadata, profiles -------------------------------- */

static void
m_tags_list(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_auto(GStrv) tags = launch_library_list_tags(LIBRARY(server));
	JsonArray *array = json_array_new();
	guint i;

	(void)user_data;
	for (i = 0; tags[i] != NULL; i++)
		json_array_add_string_element(array, tags[i]);
	launch_control_invocation_return_value(inv, take_array(array));
}

/* tags.add / tags.remove {item, tag} */
static void
m_tags_change(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	LaunchItem *item = NULL;
	const gchar *tag;
	gboolean ok;

	item = param_item(server, inv);
	if (item == NULL)
		return;
	tag = param_required(inv, "tag");
	if (tag == NULL)
		return;
	if (GPOINTER_TO_INT(user_data))
		ok = launch_library_add_tag(LIBRARY(server), launch_item_get_id(item), tag, &error);
	else
		ok = launch_library_remove_tag(LIBRARY(server), launch_item_get_id(item), tag, &error);
	if (!ok)
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	launch_control_invocation_return_value(inv, ok_node());
}

/* notes.add {item, text} */
static void
m_notes_add(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	LaunchItem *item = NULL;
	g_autoptr(LaunchNote) note = NULL;
	const gchar *text;

	(void)user_data;
	item = param_item(server, inv);
	if (item == NULL)
		return;
	text = param_required(inv, "text");
	if (text == NULL)
		return;
	note = launch_library_add_note(LIBRARY(server), launch_item_get_id(item), text, &error);
	if (note == NULL)
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	launch_control_invocation_return_value(inv, launch_note_to_json(note));
}

/* notes.list / links.list / metadata.list / profiles.list {item} */
static void
m_item_records(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	LaunchItem *item = NULL;
	const gchar *what = user_data;
	const gchar *id;

	item = param_item(server, inv);
	if (item == NULL)
		return;
	id = launch_item_get_id(item);
	if (g_strcmp0(what, "notes") == 0)
	{
		g_autoptr(GPtrArray) notes = launch_library_list_notes(LIBRARY(server), id);

		launch_control_invocation_return_value(inv, records_to_array(notes, (JsonNode *(*)(gconstpointer))launch_note_to_json));
	}
	else if (g_strcmp0(what, "links") == 0)
	{
		g_autoptr(GPtrArray) links = launch_library_list_links(LIBRARY(server), id);

		launch_control_invocation_return_value(inv, records_to_array(links, (JsonNode *(*)(gconstpointer))launch_link_to_json));
	}
	else if (g_strcmp0(what, "metadata") == 0)
	{
		g_autoptr(GPtrArray) entries = launch_library_list_metadata(LIBRARY(server), id);

		launch_control_invocation_return_value(inv,
		                                       records_to_array(entries, (JsonNode *(*)(gconstpointer))launch_metadata_entry_to_json));
	}
	else
	{
		g_autoptr(GListModel) profiles = launch_library_list_profiles(LIBRARY(server), id);

		launch_control_invocation_return_value(inv, model_to_array(profiles, profile_convert));
	}
}

/* notes.remove {id} / links.remove {id} */
static void
m_record_remove(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	gint64 id;
	gboolean ok;

	id = launch_control_invocation_get_int(inv, "id", -1);
	if (id < 0)
	{
		launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_INVALID, "missing numeric parameter \"id\"");
		return;
	}
	if (g_strcmp0(user_data, "notes") == 0)
		ok = launch_library_remove_note(LIBRARY(server), id, &error);
	else
		ok = launch_library_remove_link(LIBRARY(server), id, &error);
	if (!ok)
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	launch_control_invocation_return_value(inv, ok_node());
}

/* links.add {item, url, label, kind} */
static void
m_links_add(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	LaunchItem *item = NULL;
	g_autoptr(LaunchLink) link = NULL;
	const gchar *url;

	(void)user_data;
	item = param_item(server, inv);
	if (item == NULL)
		return;
	url = param_required(inv, "url");
	if (url == NULL)
		return;
	link = launch_library_add_link(LIBRARY(server), launch_item_get_id(item), url,
	                               launch_control_invocation_get_string(inv, "label", FALSE, NULL),
	                               launch_control_invocation_get_string(inv, "kind", FALSE, NULL), &error);
	if (link == NULL)
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	launch_control_invocation_return_value(inv, launch_link_to_json(link));
}

/* metadata.set {item, key, value, source} */
static void
m_metadata_set(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	LaunchItem *item = NULL;
	const gchar *key;
	const gchar *source;

	(void)user_data;
	item = param_item(server, inv);
	if (item == NULL)
		return;
	key = param_required(inv, "key");
	if (key == NULL)
		return;
	source = launch_control_invocation_get_string(inv, "source", FALSE, NULL);
	if (!launch_library_set_metadata(LIBRARY(server), launch_item_get_id(item), key,
	                                 launch_control_invocation_get_string(inv, "value", FALSE, NULL),
	                                 source != NULL ? source : "user", &error))
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	launch_control_invocation_return_value(inv, ok_node());
}

/* profiles.command {item, profile}: the exact command a launch would run */
static void
m_profiles_command(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	LaunchItem *item = NULL;
	g_autoptr(LaunchProfile) profile = NULL;
	g_autoptr(LaunchCommand) command = NULL;
	g_autoptr(JsonBuilder) b = NULL;
	g_autofree gchar *line = NULL;
	const gchar *name;

	(void)user_data;
	item = param_item(server, inv);
	if (item == NULL)
		return;
	name = launch_control_invocation_get_string(inv, "profile", FALSE, NULL);
	if (name != NULL)
		profile = launch_library_find_profile(LIBRARY(server), launch_item_get_id(item), name, &error);
	else
		profile = launch_library_get_default_profile(LIBRARY(server), launch_item_get_id(item));
	if (name != NULL && profile == NULL)
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	command = launch_service_build_command(SERVICE(server), item, profile, &error);
	if (command == NULL)
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	line = launch_command_to_string(command);
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "command");
	json_builder_add_string_value(b, line);
	json_builder_set_member_name(b, "argv");
	json_builder_begin_array(b);
	{
		g_auto(GStrv) argv = launch_command_get_argv(command);
		guint i;

		for (i = 0; argv != NULL && argv[i] != NULL; i++)
			json_builder_add_string_value(b, argv[i]);
	}
	json_builder_end_array(b);
	json_builder_end_object(b);
	launch_control_invocation_return_value(inv, json_builder_get_root(b));
}

/* -- collections ---------------------------------------------------------- */

static JsonNode *
collection_convert(
	gpointer object
){
	return launch_collection_to_json(object);
}

static void
m_collections_list(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	(void)user_data;
	launch_control_invocation_return_value(inv, model_to_array(launch_library_get_collections(LIBRARY(server)),
	                                                           collection_convert));
}

/* collections.items {collection} */
static void
m_collections_items(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	LaunchCollection *collection = NULL;
	g_autoptr(GListModel) items = NULL;
	const gchar *name;

	(void)user_data;
	name = param_required(inv, "collection");
	if (name == NULL)
		return;
	collection = launch_library_get_collection(LIBRARY(server), name);
	if (collection == NULL)
	{
		launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_NOT_FOUND, "no such collection");
		return;
	}
	items = launch_library_list_collection_items(LIBRARY(server), launch_collection_get_id(collection), &error);
	if (items == NULL)
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	launch_control_invocation_return_value(inv, model_to_array(items, item_convert));
}

/* collections.add-item / collections.remove-item {collection, item} */
static void
m_collections_membership(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	LaunchCollection *collection = NULL;
	LaunchItem *item = NULL;
	const gchar *name;
	gboolean ok;

	name = param_required(inv, "collection");
	if (name == NULL)
		return;
	collection = launch_library_get_collection(LIBRARY(server), name);
	if (collection == NULL)
	{
		launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_NOT_FOUND, "no such collection");
		return;
	}
	item = param_item(server, inv);
	if (item == NULL)
		return;
	if (GPOINTER_TO_INT(user_data))
		ok = launch_library_add_to_collection(LIBRARY(server), launch_collection_get_id(collection),
		                                      launch_item_get_id(item), &error);
	else
		ok = launch_library_remove_from_collection(LIBRARY(server), launch_collection_get_id(collection),
		                                           launch_item_get_id(item), &error);
	if (!ok)
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	launch_control_invocation_return_value(inv, ok_node());
}

/* -- launching and sessions ------------------------------------------------ */

/* launch {item, profile} */
static void
m_launch(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	LaunchItem *item = NULL;
	LaunchSession *session;

	(void)user_data;
	item = param_item(server, inv);
	if (item == NULL)
		return;
	session = launch_service_launch(SERVICE(server), item,
	                                launch_control_invocation_get_string(inv, "profile", FALSE, NULL), &error);
	if (session == NULL)
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	/* transfer none: the service owns its running sessions */
	launch_control_invocation_return_value(inv, launch_session_to_json(session));
}

static JsonNode *
session_convert(
	gpointer object
){
	return launch_session_to_json(object);
}

/* sessions.list {history, item, limit}: running sessions, or the stored
 * history when history is true */
static void
m_sessions_list(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) records = NULL;
	LaunchItem *item = NULL;

	(void)user_data;
	if (!launch_control_invocation_get_bool(inv, "history", FALSE))
	{
		launch_control_invocation_return_value(inv, model_to_array(launch_service_get_sessions(SERVICE(server)),
		                                                           session_convert));
		return;
	}
	if (launch_control_invocation_get_string(inv, "item", FALSE, NULL) != NULL)
	{
		item = param_item(server, inv);
		if (item == NULL)
			return;
	}
	records = launch_library_list_sessions(LIBRARY(server), item != NULL ? launch_item_get_id(item) : NULL,
	                                       (guint)launch_control_invocation_get_int(inv, "limit", 50));
	launch_control_invocation_return_value(inv, records_to_array(records,
	                                                             (JsonNode *(*)(gconstpointer))launch_session_record_to_json));
}

/* sessions.stop {session | item, force} */
static void
m_sessions_stop(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchSession) session = NULL;
	gint64 id;

	(void)user_data;
	id = launch_control_invocation_get_int(inv, "session", -1);
	if (id >= 0)
	{
		GListModel *sessions = launch_service_get_sessions(SERVICE(server));
		guint i;

		for (i = 0; i < g_list_model_get_n_items(sessions) && session == NULL; i++)
		{
			g_autoptr(LaunchSession) candidate = g_list_model_get_item(sessions, i);

			if (launch_session_get_id(candidate) == id)
				session = g_steal_pointer(&candidate);
		}
	}
	else
	{
		LaunchItem *item = param_item(server, inv);

		if (item == NULL)
			return;
		session = launch_service_find_session(SERVICE(server), launch_item_get_id(item));
		if (session != NULL)
			g_object_ref(session);
	}
	if (session == NULL)
	{
		launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_NOT_FOUND, "no such running session");
		return;
	}
	if (!launch_service_stop(SERVICE(server), session, launch_control_invocation_get_bool(inv, "force", FALSE), &error))
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	launch_control_invocation_return_value(inv, launch_session_to_json(session));
}

/* -- scanning, queries, providers, configuration ---------------------------- */

typedef struct
{
	LaunchControlServer     *server;
	LaunchControlInvocation *inv;
	gchar                   *provider;
} ScanCall;

static void
on_scanned(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	ScanCall *call = user_data;
	g_autoptr(GError) error = NULL;
	g_autoptr(JsonBuilder) b = json_builder_new();
	guint added = 0;
	guint updated = 0;

	if (!launch_service_scan_finish(LAUNCH_SERVICE(source), result, &added, &updated, &error))
		launch_control_invocation_return_error(call->inv, error);
	else
	{
		json_builder_begin_object(b);
		json_builder_set_member_name(b, "provider");
		if (call->provider != NULL)
			json_builder_add_string_value(b, call->provider);
		else
			json_builder_add_null_value(b);
		json_builder_set_member_name(b, "added");
		json_builder_add_int_value(b, added);
		json_builder_set_member_name(b, "updated");
		json_builder_add_int_value(b, updated);
		json_builder_end_object(b);
		launch_control_server_emit_event(call->server, "scan", "finished", json_builder_get_root(b));
		launch_control_invocation_return_value(call->inv, json_builder_get_root(b));
	}
	g_object_unref(call->inv);
	g_object_unref(call->server);
	g_free(call->provider);
	g_free(call);
}

/* scan {provider}: answers when the scan finished */
static void
m_scan(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	ScanCall *call;

	(void)user_data;
	call = g_new0(ScanCall, 1);
	call->server = g_object_ref(server);
	call->inv = g_object_ref(inv);
	call->provider = g_strdup(launch_control_invocation_get_string(inv, "provider", FALSE, NULL));
	launch_control_server_emit_event(server, "scan", "started",
	                                 call->provider != NULL ? json_node_init_string(json_node_alloc(), call->provider) : NULL);
	launch_service_scan_async(SERVICE(server), call->provider, NULL, on_scanned, call);
}

/* query {query}: an LQL query over the library */
static void
m_query(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchQueryResult) result = NULL;
	g_autoptr(JsonParser) parser = NULL;
	g_autofree gchar *json = NULL;
	const gchar *text;

	(void)user_data;
	text = param_required(inv, "query");
	if (text == NULL)
		return;
	result = launch_query_run(LIBRARY(server), text, &error);
	if (result == NULL)
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	json = launch_query_result_to_json(result);
	parser = json_parser_new();
	if (!json_parser_load_from_data(parser, json, -1, &error))
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	launch_control_invocation_return_value(inv, json_node_copy(json_parser_get_root(parser)));
}

static void
m_providers_list(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(JsonBuilder) b = json_builder_new();
	GListModel *providers;
	guint i;

	(void)user_data;
	providers = launch_provider_registry_list(launch_service_get_providers(SERVICE(server)));
	json_builder_begin_array(b);
	for (i = 0; i < g_list_model_get_n_items(providers); i++)
	{
		g_autoptr(LaunchProvider) provider = g_list_model_get_item(providers, i);
		const gchar *id = launch_provider_get_id(provider);

		json_builder_begin_object(b);
		json_builder_set_member_name(b, "id");
		json_builder_add_string_value(b, id);
		json_builder_set_member_name(b, "name");
		json_builder_add_string_value(b, launch_provider_get_name(provider));
		json_builder_set_member_name(b, "enabled");
		json_builder_add_boolean_value(b, launch_service_is_provider_enabled(SERVICE(server), id));
		json_builder_end_object(b);
	}
	json_builder_end_array(b);
	launch_control_invocation_return_value(inv, json_builder_get_root(b));
}

/* config.get {key}: one value as text, or every key when none is given */
static void
m_config_get(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	const gchar *key;

	(void)user_data;
	key = launch_control_invocation_get_string(inv, "key", FALSE, NULL);
	if (key != NULL)
	{
		g_autofree gchar *text = NULL;

		if (launch_config_schema_lookup(key) == NULL)
		{
			launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_NOT_FOUND, "no such option");
			return;
		}
		text = launch_config_get_value_text(CONFIG(server), key);
		launch_control_invocation_return_value(inv, json_node_init_string(json_node_alloc(), text));
		return;
	}
	{
		g_auto(GStrv) keys = launch_config_schema_list_keys();
		JsonObject *object = json_object_new();
		guint i;

		for (i = 0; keys[i] != NULL; i++)
		{
			g_autofree gchar *text = launch_config_get_value_text(CONFIG(server), keys[i]);

			json_object_set_string_member(object, keys[i], text);
		}
		launch_control_invocation_return_value(inv, json_node_init_object(json_node_alloc(), object));
		json_object_unref(object);
	}
}

/* config.set {key, value, confirm}: validated, applied and saved; options
 * that widen what plugins may do need confirm: true */
static void
m_config_set(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	const gchar *key;
	const gchar *value;

	(void)user_data;
	key = param_required(inv, "key");
	if (key == NULL)
		return;
	value = param_required(inv, "value");
	if (value == NULL)
		return;
	if (launch_config_needs_confirmation(key) && !launch_control_invocation_get_bool(inv, "confirm", FALSE))
	{
		launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_DENIED,
		                                               "this option changes what plugins may do; pass confirm: true");
		return;
	}
	if (!launch_config_set_from_text(CONFIG(server), key, value, &error) ||
	    !launch_config_save(CONFIG(server), &error))
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	launch_control_invocation_return_value(inv, ok_node());
}

/* library.export: the whole library as YAML text */
static void
m_library_export(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *text = NULL;

	(void)user_data;
	text = launch_library_export(LIBRARY(server), &error);
	if (text == NULL)
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	launch_control_invocation_return_value(inv, json_node_init_string(json_node_alloc(), text));
}

/* library.health: what is wrong (launch_service_check_health()) */
static void
m_library_health(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) issues = launch_service_check_health(SERVICE(server));
	JsonArray *array = json_array_new();
	JsonNode *node;
	guint i;

	(void)user_data;
	for (i = 0; i < issues->len; i++)
	{
		LaunchHealthIssue *issue = g_ptr_array_index(issues, i);
		LaunchItem *item = launch_library_get_item_by_id(LIBRARY(server), issue->item_id);
		JsonObject *object = json_object_new();

		json_object_set_string_member(object, "item", issue->item_id);
		json_object_set_string_member(object, "title", item != NULL ? launch_item_get_title(item) : "");
		json_object_set_string_member(object, "kind", launch_enum_to_nick(LAUNCH_TYPE_HEALTH_KIND, issue->kind));
		json_object_set_string_member(object, "message", issue->message);
		if (issue->other_id != NULL)
			json_object_set_string_member(object, "other", issue->other_id);
		json_array_add_object_element(array, object);
	}
	node = json_node_alloc();
	json_node_init_array(node, array);
	json_array_unref(array);
	launch_control_invocation_return_value(inv, node);
}

/* library.stats {weeks (12), top (10), format ("json" or "org")} */
static void
m_library_stats(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	gint64 weeks = launch_control_invocation_get_int(inv, "weeks", 12);
	gint64 top = launch_control_invocation_get_int(inv, "top", 10);
	const gchar *format = launch_control_invocation_get_string(inv, "format", FALSE, NULL);
	g_autoptr(LaunchStats) stats = NULL;

	(void)user_data;
	if (weeks < 1 || weeks > 520 || top < 0)
	{
		launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_INVALID, "weeks is 1 to 520, top 0 or more");
		return;
	}
	stats = launch_library_get_stats(LIBRARY(server), (guint)weeks);
	if (g_strcmp0(format, "org") == 0)
	{
		g_autofree gchar *org = launch_stats_to_org(stats, LIBRARY(server), (guint)top);

		launch_control_invocation_return_value(inv, json_node_init_string(json_node_alloc(), org));
		return;
	}
	launch_control_invocation_return_value(inv, launch_stats_to_json(stats, LIBRARY(server), (guint)top));
}

/* items.random {kind, tag, any}: one item to play, the never played first */
static void
m_items_random(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GListStore) from = g_list_store_new(LAUNCH_TYPE_ITEM);
	g_autoptr(LaunchItem) picked = NULL;
	const gchar *kind = launch_control_invocation_get_string(inv, "kind", FALSE, NULL);
	const gchar *tag = launch_control_invocation_get_string(inv, "tag", FALSE, NULL);
	gboolean any = launch_control_invocation_get_bool(inv, "any", FALSE);
	GListModel *library = G_LIST_MODEL(LIBRARY(server));
	gint kind_value = -1;
	guint i;

	(void)user_data;
	if (kind != NULL && !launch_enum_from_nick(LAUNCH_TYPE_ITEM_KIND, kind, &kind_value))
	{
		launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_INVALID, "unknown kind");
		return;
	}
	for (i = 0; i < g_list_model_get_n_items(library); i++)
	{
		g_autoptr(LaunchItem) item = g_list_model_get_item(library, i);

		if ((kind_value < 0 || (gint)launch_item_get_kind(item) == kind_value) &&
		    (tag == NULL || launch_item_has_tag(item, tag)))
			g_list_store_append(from, item);
	}
	picked = launch_library_pick_random(LIBRARY(server), G_LIST_MODEL(from), !any);
	if (picked == NULL)
	{
		launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_NOT_FOUND, "nothing to pick from");
		return;
	}
	launch_control_invocation_return_value(inv, launch_item_to_json(picked));
}

/* runners.list: Wine, Proton and umu builds found */
static void
m_runners_list(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) runners = launch_runner_list(CONFIG(server));
	JsonArray *array = json_array_new();
	guint i;

	(void)user_data;
	for (i = 0; i < runners->len; i++)
	{
		LaunchRunner *runner = g_ptr_array_index(runners, i);
		JsonObject *object = json_object_new();

		json_object_set_string_member(object, "id", runner->id);
		json_object_set_string_member(object, "kind", launch_enum_to_nick(LAUNCH_TYPE_RUNNER_KIND, runner->kind));
		json_object_set_string_member(object, "name", runner->name);
		json_object_set_string_member(object, "path", runner->path);
		json_array_add_object_element(array, object);
	}
	launch_control_invocation_return_value(inv, take_array(array));
}

/* systems.list: the emulator provider's systems */
static void
m_systems_list(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_auto(GStrv) systems = launch_emulator_list_systems(CONFIG(server));
	JsonArray *array = json_array_new();
	guint i;

	(void)user_data;
	for (i = 0; systems[i] != NULL; i++)
		json_array_add_string_element(array, systems[i]);
	launch_control_invocation_return_value(inv, take_array(array));
}

typedef struct
{
	LaunchControlServer     *server;
	LaunchControlInvocation *inv;
	gchar                   *item_id;
} BuildCall;

static void
on_built(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	BuildCall *call = user_data;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *log_path = NULL;
	JsonObject *object;
	JsonNode *node;

	(void)source;
	object = json_object_new();
	json_object_set_string_member(object, "item_id", call->item_id);
	if (!launch_source_build_finish(result, &log_path, &error))
	{
		json_object_set_boolean_member(object, "ok", FALSE);
		launch_control_invocation_return_error(call->inv, error);
	}
	else
	{
		json_object_set_boolean_member(object, "ok", TRUE);
		json_object_set_string_member(object, "log", log_path);
		node = json_node_new(JSON_NODE_OBJECT);
		json_node_set_object(node, object);
		launch_control_invocation_return_value(call->inv, node);
	}
	json_object_set_string_member(object, "log", log_path);
	node = json_node_new(JSON_NODE_OBJECT);
	json_node_take_object(node, object);
	launch_control_server_emit_event(call->server, "build", "finished", node);
	g_object_unref(call->inv);
	g_object_unref(call->server);
	g_free(call->item_id);
	g_free(call);
}

/* build {item, profile, update}: answers when the build finished */
static void
m_build(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchProfile) profile = NULL;
	LaunchItem *item;
	BuildCall *call;

	(void)user_data;
	item = param_item(server, inv);
	if (item == NULL)
		return;
	profile = launch_library_find_profile(LIBRARY(server), launch_item_get_id(item),
	                                      launch_control_invocation_get_string(inv, "profile", FALSE, NULL), &error);
	if (profile == NULL)
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	call = g_new0(BuildCall, 1);
	call->server = g_object_ref(server);
	call->inv = g_object_ref(inv);
	call->item_id = g_strdup(launch_item_get_id(item));
	launch_control_server_emit_event(server, "build", "started", launch_item_to_json(item));
	launch_source_build_async(CONFIG(server), item, profile, launch_control_invocation_get_bool(inv, "update", FALSE),
	                          NULL, on_built, call);
}

typedef struct
{
	LaunchControlInvocation *inv;
} MetadataCall;

static void
on_metadata_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	MetadataCall *call = user_data;
	g_autoptr(GError) error = NULL;
	g_auto(GStrv) warnings = NULL;
	guint changes = 0;

	if (!launch_service_fetch_metadata_finish(LAUNCH_SERVICE(source), result, &changes, &warnings, &error))
		launch_control_invocation_return_error(call->inv, error);
	else
	{
		JsonObject *object = json_object_new();
		JsonArray *list = json_array_new();
		JsonNode *node = json_node_new(JSON_NODE_OBJECT);
		guint i;

		for (i = 0; warnings != NULL && warnings[i] != NULL; i++)
			json_array_add_string_element(list, warnings[i]);
		json_object_set_int_member(object, "changes", changes);
		json_object_set_array_member(object, "warnings", list);
		json_node_take_object(node, object);
		launch_control_invocation_return_value(call->inv, node);
	}
	g_object_unref(call->inv);
	g_free(call);
}

/* metadata.fetch {item, force, sources}: answers when applied */
static void
m_metadata_fetch(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) sources = NULL;
	LaunchItem *item;
	MetadataCall *call;
	JsonObject *params;

	(void)user_data;
	item = param_item(server, inv);
	if (item == NULL)
		return;
	params = launch_control_invocation_get_params(inv);
	if (json_object_has_member(params, "sources") && JSON_NODE_HOLDS_ARRAY(json_object_get_member(params, "sources")))
	{
		JsonArray *array = json_object_get_array_member(params, "sources");
		guint i;

		sources = g_ptr_array_new();
		for (i = 0; i < json_array_get_length(array); i++)
		{
			const gchar *id = json_array_get_string_element(array, i);

			if (id != NULL)
				g_ptr_array_add(sources, (gpointer)id);
		}
		g_ptr_array_add(sources, NULL);
	}
	call = g_new0(MetadataCall, 1);
	call->inv = g_object_ref(inv);
	launch_service_fetch_metadata_async(SERVICE(server), item,
	                                    sources != NULL ? (const gchar * const *)sources->pdata : NULL,
	                                    launch_control_invocation_get_bool(inv, "force", FALSE), NULL, on_metadata_done,
	                                    call);
}

typedef struct
{
	LaunchControlInvocation *inv;
	LaunchLibrary           *library;
	gchar                   *item_id;
	LaunchArtworkKind        kind;
	gchar                   *url;
} ArtCall;

static void
art_call_free(
	ArtCall *call
){
	g_object_unref(call->inv);
	g_object_unref(call->library);
	g_free(call->item_id);
	g_free(call->url);
	g_free(call);
}

/* the kind member: cover (default), hero, logo or icon; FALSE answered */
static gboolean
param_artwork_kind(
	LaunchControlInvocation *inv,
	LaunchArtworkKind       *kind
){
	const gchar *text = launch_control_invocation_get_string(inv, "kind", FALSE, NULL);
	gint value = LAUNCH_ARTWORK_COVER;

	if (text != NULL && !launch_enum_from_nick(LAUNCH_TYPE_ARTWORK_KIND, text, &value))
	{
		launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_INVALID, "kind is cover, hero, logo or icon");
		return FALSE;
	}
	*kind = (LaunchArtworkKind)value;
	return TRUE;
}

static void
on_art_choices(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	ArtCall *call = user_data;
	g_autoptr(GError) error = NULL;
	g_auto(GStrv) warnings = NULL;
	g_autoptr(GPtrArray) choices = NULL;
	JsonObject *object;
	JsonArray *list;
	JsonArray *notes;
	JsonNode *node;
	guint i;

	choices = launch_metadata_fetcher_list_artwork_finish(LAUNCH_METADATA_FETCHER(source), result, &warnings, &error);
	if (choices == NULL)
	{
		launch_control_invocation_return_error(call->inv, error);
		art_call_free(call);
		return;
	}
	object = json_object_new();
	list = json_array_new();
	notes = json_array_new();
	for (i = 0; i < choices->len; i++)
	{
		LaunchArtworkChoice *choice = g_ptr_array_index(choices, i);
		JsonObject *one = json_object_new();

		json_object_set_string_member(one, "source", choice->source);
		json_object_set_string_member(one, "url", choice->url);
		if (choice->thumb != NULL)
			json_object_set_string_member(one, "thumb", choice->thumb);
		json_object_set_int_member(one, "width", choice->width);
		json_object_set_int_member(one, "height", choice->height);
		if (choice->label != NULL)
			json_object_set_string_member(one, "label", choice->label);
		json_array_add_object_element(list, one);
	}
	for (i = 0; warnings != NULL && warnings[i] != NULL; i++)
		json_array_add_string_element(notes, warnings[i]);
	json_object_set_array_member(object, "choices", list);
	json_object_set_array_member(object, "warnings", notes);
	node = json_node_new(JSON_NODE_OBJECT);
	json_node_take_object(node, object);
	launch_control_invocation_return_value(call->inv, node);
	art_call_free(call);
}

/* artwork.choices {item, kind, search}: what the sources offer; answers when listed */
static void
m_artwork_choices(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	LaunchArtworkKind kind;
	LaunchItem *item;
	ArtCall *call;

	(void)user_data;
	item = param_item(server, inv);
	if (item == NULL || !param_artwork_kind(inv, &kind))
		return;
	call = g_new0(ArtCall, 1);
	call->inv = g_object_ref(inv);
	call->library = g_object_ref(LIBRARY(server));
	launch_metadata_fetcher_list_artwork_async(launch_service_get_metadata(SERVICE(server)), item, kind,
	                                           launch_control_invocation_get_string(inv, "search", FALSE, NULL), NULL,
	                                           on_art_choices, call);
}

/* the image is local now: the item's own */
static void
art_set_path(
	ArtCall     *call,
	const gchar *path
){
	g_autoptr(GError) error = NULL;

	if (!launch_library_set_artwork(call->library, call->item_id, call->kind, path, call->url, "user", &error))
		launch_control_invocation_return_error(call->inv, error);
	else
		launch_control_invocation_return_value(call->inv, json_node_init_string(json_node_alloc(), path));
}

static void
on_art_downloaded(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	ArtCall *call = user_data;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *path = launch_metadata_fetcher_download_finish(LAUNCH_METADATA_FETCHER(source), result, &error);

	if (path == NULL)
		launch_control_invocation_return_error(call->inv, error);
	else
		art_set_path(call, path);
	art_call_free(call);
}

/* artwork.set {item, kind, url | file}: downloads a URL first; answers with the local file */
static void
m_artwork_set(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	const gchar *url = launch_control_invocation_get_string(inv, "url", FALSE, NULL);
	const gchar *file = launch_control_invocation_get_string(inv, "file", FALSE, NULL);
	LaunchArtworkKind kind;
	LaunchItem *item;
	ArtCall *call;

	(void)user_data;
	item = param_item(server, inv);
	if (item == NULL || !param_artwork_kind(inv, &kind))
		return;
	if ((url == NULL) == (file == NULL))
	{
		launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_INVALID, "give url or file");
		return;
	}
	call = g_new0(ArtCall, 1);
	call->inv = g_object_ref(inv);
	call->library = g_object_ref(LIBRARY(server));
	call->item_id = g_strdup(launch_item_get_id(item));
	call->kind = kind;
	if (file != NULL)
	{
		g_autofree gchar *path = launch_config_expand_path(file);

		if (path == NULL || !g_file_test(path, G_FILE_TEST_IS_REGULAR))
			launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_NOT_FOUND, "no such file");
		else
			art_set_path(call, path);
		art_call_free(call);
		return;
	}
	call->url = g_strdup(url);
	launch_metadata_fetcher_download_async(launch_service_get_metadata(SERVICE(server)), url, NULL, on_art_downloaded,
	                                       call);
}

/* metadata.sources: the sources and whether their secrets are set (never the values) */
static void
m_metadata_sources(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) sources = launch_metadata_fetcher_list(launch_service_get_metadata(SERVICE(server)));
	JsonArray *array = json_array_new();
	guint i;

	(void)user_data;
	for (i = 0; i < sources->len; i++)
	{
		LaunchInfoProvider *source = g_ptr_array_index(sources, i);
		const gchar *id = launch_info_provider_get_id(source);
		JsonObject *object = json_object_new();

		json_object_set_string_member(object, "id", id);
		json_object_set_string_member(object, "name", launch_info_provider_get_name(source));
		json_object_set_boolean_member(object, "enabled",
		                               g_strv_contains((const gchar * const *)CONFIG(server)->metadata.sources, id));
		json_object_set_boolean_member(object, "configured", launch_info_provider_is_configured(source, NULL));
		json_array_add_object_element(array, object);
	}
	launch_control_invocation_return_value(inv, take_array(array));
}

/* -- save-game backups ------------------------------------------------------------- */

#define SAVES(server) (launch_app_get_saves(APP(server)))

static JsonObject *
backup_to_json(
	const LaunchSaveBackup *backup
){
	JsonObject *object = json_object_new();

	json_object_set_int_member(object, "id", backup->id);
	json_object_set_string_member(object, "item_id", backup->item_id);
	json_object_set_string_member(object, "path", backup->path);
	json_object_set_int_member(object, "created", backup->created);
	json_object_set_int_member(object, "size", backup->size);
	json_object_set_int_member(object, "files", backup->files);
	json_object_set_string_member(object, "format", backup->format);
	json_object_set_string_member(object, "reason", backup->reason);
	return object;
}

/* {items: [id or title...]} or {item} or {all: true}; NULL after answering */
static GPtrArray *
param_items(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv
){
	JsonObject *params = launch_control_invocation_get_params(inv);
	GPtrArray *items = g_ptr_array_new_with_free_func(g_object_unref);
	g_autoptr(GError) error = NULL;

	if (launch_control_invocation_get_bool(inv, "all", FALSE))
	{
		GListModel *model = G_LIST_MODEL(LIBRARY(server));
		guint i;

		for (i = 0; i < g_list_model_get_n_items(model); i++)
			g_ptr_array_add(items, g_list_model_get_item(model, i));
		return items;
	}
	if (json_object_has_member(params, "items") && JSON_NODE_HOLDS_ARRAY(json_object_get_member(params, "items")))
	{
		JsonArray *array = json_object_get_array_member(params, "items");
		guint i;

		for (i = 0; i < json_array_get_length(array); i++)
		{
			const gchar *name = json_array_get_string_element(array, i);
			LaunchItem *item = name != NULL ? launch_library_lookup(LIBRARY(server), name, &error) : NULL;

			if (item == NULL)
			{
				if (error == NULL)
					g_set_error_literal(&error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "items are ids or titles");
				launch_control_invocation_return_error(inv, error);
				g_ptr_array_unref(items);
				return NULL;
			}
			g_ptr_array_add(items, g_object_ref(item));
		}
	}
	else if (json_object_has_member(params, "item"))
	{
		LaunchItem *item = param_item(server, inv);

		if (item == NULL)
		{
			g_ptr_array_unref(items);
			return NULL;
		}
		g_ptr_array_add(items, g_object_ref(item));
	}
	if (items->len == 0)
	{
		launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_INVALID,
		                                               "name items: {items: [...]}, {item} or {all: true}");
		g_ptr_array_unref(items);
		return NULL;
	}
	return items;
}

/* saves.locate {item}: where its saves are now */
static void
m_saves_locate(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) paths = NULL;
	JsonArray *array;
	LaunchItem *item;
	guint i;

	(void)user_data;
	item = param_item(server, inv);
	if (item == NULL)
		return;
	paths = launch_saves_locate(SAVES(server), item, &error);
	if (paths == NULL)
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	array = json_array_new();
	for (i = 0; i < paths->len; i++)
		json_array_add_string_element(array, g_ptr_array_index(paths, i));
	launch_control_invocation_return_value(inv, take_array(array));
}

/* saves.list {item?}: backups, newest first */
static void
m_saves_list(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) backups = NULL;
	LaunchItem *item = NULL;
	JsonArray *array = json_array_new();
	guint i;

	(void)user_data;
	if (json_object_has_member(launch_control_invocation_get_params(inv), "item") &&
	    (item = param_item(server, inv)) == NULL)
	{
		json_array_unref(array);
		return;
	}
	backups = launch_library_list_save_backups(LIBRARY(server), item != NULL ? launch_item_get_id(item) : NULL);
	for (i = 0; i < backups->len; i++)
		json_array_add_object_element(array, backup_to_json(g_ptr_array_index(backups, i)));
	launch_control_invocation_return_value(inv, take_array(array));
}

static void
on_saves_backed_up(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(LaunchControlInvocation) inv = user_data;
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) results = launch_saves_backup_finish(LAUNCH_SAVES(source), result, &error);
	JsonArray *array;
	guint i;

	if (results == NULL)
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	array = json_array_new();
	for (i = 0; i < results->len; i++)
	{
		LaunchSaveResult *r = g_ptr_array_index(results, i);
		JsonObject *object = json_object_new();

		json_object_set_string_member(object, "item_id", r->item_id);
		json_object_set_string_member(object, "title", r->title);
		json_object_set_string_member(object, "status", launch_save_status_to_string(r->status));
		if (r->message != NULL)
			json_object_set_string_member(object, "message", r->message);
		if (r->backup != NULL)
			json_object_set_object_member(object, "backup", backup_to_json(r->backup));
		json_array_add_object_element(array, object);
	}
	launch_control_invocation_return_value(inv, take_array(array));
}

/* saves.backup {items | item | all, changed, reason}: answers when done */
static void
m_saves_backup(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) items = NULL;
	const gchar *reason;

	(void)user_data;
	items = param_items(server, inv);
	if (items == NULL)
		return;
	reason = launch_control_invocation_get_string(inv, "reason", FALSE, NULL);
	launch_saves_backup_async(SAVES(server), items, reason != NULL ? reason : "manual",
	                          launch_control_invocation_get_bool(inv, "changed", FALSE) ? LAUNCH_SAVES_ONLY_CHANGED
	                                                                                     : LAUNCH_SAVES_NONE,
	                          NULL, on_saves_backed_up, g_object_ref(inv));
}

/* saves.restore {items | item, backup?, safety (default true)} */
static void
m_saves_restore(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) items = NULL;
	JsonArray *array;
	gint64 backup;
	gboolean safety;
	guint i;

	(void)user_data;
	items = param_items(server, inv);
	if (items == NULL)
		return;
	backup = launch_control_invocation_get_int(inv, "backup", 0);
	safety = launch_control_invocation_get_bool(inv, "safety", TRUE);
	if (backup > 0 && items->len != 1)
	{
		launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_INVALID,
		                                               "a backup id goes with one item");
		return;
	}
	array = json_array_new();
	for (i = 0; i < items->len; i++)
	{
		LaunchItem *item = g_ptr_array_index(items, i);
		g_autoptr(GPtrArray) files = NULL;
		g_autoptr(GError) error = NULL;
		JsonObject *object = json_object_new();

		json_object_set_string_member(object, "item_id", launch_item_get_id(item));
		if (launch_saves_restore(SAVES(server), item, backup, safety, &files, &error))
			json_object_set_int_member(object, "files", files->len);
		else
			json_object_set_string_member(object, "error", error->message);
		json_array_add_object_element(array, object);
	}
	launch_control_invocation_return_value(inv, take_array(array));
}

/* saves.delete {backup} */
static void
m_saves_delete(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	gint64 id = launch_control_invocation_get_int(inv, "backup", 0);

	(void)user_data;
	if (id <= 0 || launch_library_get_save_backup(LIBRARY(server), id) == NULL)
	{
		launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_NOT_FOUND, "no such backup");
		return;
	}
	if (!launch_saves_delete_backup(SAVES(server), id, &error))
		launch_control_invocation_return_error(inv, error);
	else
		launch_control_invocation_return_value(inv, json_node_init_boolean(json_node_alloc(), TRUE));
}

/* saves.paths {item, add?, remove?}: hand-added save paths */
static void
m_saves_paths(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	g_auto(GStrv) paths = NULL;
	const gchar *add;
	const gchar *remove;
	LaunchItem *item;
	JsonArray *array;
	guint i;

	(void)user_data;
	item = param_item(server, inv);
	if (item == NULL)
		return;
	add = launch_control_invocation_get_string(inv, "add", FALSE, NULL);
	remove = launch_control_invocation_get_string(inv, "remove", FALSE, NULL);
	if ((add != NULL && !launch_saves_add_user_path(SAVES(server), item, add, &error)) ||
	    (remove != NULL && !launch_saves_remove_user_path(SAVES(server), item, remove, &error)))
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	paths = launch_saves_get_user_paths(SAVES(server), item);
	array = json_array_new();
	for (i = 0; paths[i] != NULL; i++)
		json_array_add_string_element(array, paths[i]);
	launch_control_invocation_return_value(inv, take_array(array));
}

/* plugins.list: every plugin found, its state, hooks, commands and grants */
static void
m_plugins_list(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	LaunchPluginManager *manager = launch_app_get_plugins(APP(server));
	g_autoptr(GPtrArray) plugins = NULL;
	JsonArray *array = json_array_new();
	guint i;

	(void)user_data;
	plugins = manager != NULL ? launch_plugin_manager_list(manager) : g_ptr_array_new();
	for (i = 0; i < plugins->len; i++)
	{
		LaunchPlugin *plugin = g_ptr_array_index(plugins, i);
		JsonObject *object = json_object_new();
		JsonArray *hooks = json_array_new();
		JsonArray *commands = json_array_new();
		JsonArray *granted = json_array_new();
		g_auto(GStrv) names = launch_plugin_list_commands(plugin);
		const gchar * const *list;
		guint j;

		json_object_set_string_member(object, "id", launch_plugin_get_id(plugin));
		json_object_set_string_member(object, "name", launch_plugin_get_name(plugin));
		json_object_set_string_member(object, "version", launch_plugin_get_version(plugin));
		json_object_set_string_member(object, "runtime", launch_plugin_get_runtime(plugin));
		json_object_set_string_member(object, "description", launch_plugin_get_description(plugin));
		json_object_set_boolean_member(object, "enabled", launch_plugin_manager_is_enabled(manager, launch_plugin_get_id(plugin)));
		json_object_set_boolean_member(object, "loaded", launch_plugin_is_loaded(plugin));
		if (launch_plugin_get_load_error(plugin) != NULL)
			json_object_set_string_member(object, "error", launch_plugin_get_load_error(plugin));
		list = launch_plugin_get_hooks(plugin);
		for (j = 0; list[j] != NULL; j++)
			json_array_add_string_element(hooks, list[j]);
		list = launch_plugin_get_capabilities(plugin);
		for (j = 0; list[j] != NULL; j++)
		{
			if (launch_plugin_is_granted(plugin, list[j]))
				json_array_add_string_element(granted, list[j]);
		}
		for (j = 0; names[j] != NULL; j++)
			json_array_add_string_element(commands, names[j]);
		json_object_set_array_member(object, "hooks", hooks);
		json_object_set_array_member(object, "granted", granted);
		json_object_set_array_member(object, "commands", commands);
		json_array_add_object_element(array, object);
	}
	launch_control_invocation_return_value(inv, take_array(array));
}

/* plugins.run {plugin, command, argument}: a loaded plugin's command */
static void
m_plugins_run(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *output = NULL;
	LaunchPluginManager *manager = launch_app_get_plugins(APP(server));
	const gchar *plugin;
	const gchar *command;

	(void)user_data;
	plugin = param_required(inv, "plugin");
	if (plugin == NULL)
		return;
	command = param_required(inv, "command");
	if (command == NULL)
		return;
	if (manager == NULL ||
	    !launch_plugin_manager_run_command(manager, plugin, command,
	                                       launch_control_invocation_get_string(inv, "argument", FALSE, NULL), &output,
	                                       &error))
	{
		if (error == NULL)
			error = g_error_new_literal(LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no plugins");
		launch_control_invocation_return_error(inv, error);
		return;
	}
	launch_control_invocation_return_value(inv, json_node_init_string(json_node_alloc(), output != NULL ? output : ""));
}

/* -- media servers ------------------------------------------------------------------- */

#define MEDIA(server) (launch_app_get_media(APP(server)))

/* an array of entries as JSON */
static JsonNode *
entries_to_array(
	GPtrArray *entries
){
	JsonArray *array = json_array_new();
	guint i;

	for (i = 0; entries != NULL && i < entries->len; i++)
		json_array_add_element(array, launch_media_entry_to_json(g_ptr_array_index(entries, i)));
	return take_array(array);
}

/* the server named by the "server" parameter (id or name), or NULL after answering */
static LaunchMediaServer *
param_server(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv
){
	const gchar *name = param_required(inv, "server");
	LaunchMediaServer *found;

	if (name == NULL)
		return NULL;
	found = launch_media_manager_find_server(MEDIA(server), name);
	if (found == NULL)
	{
		g_autofree gchar *message = g_strdup_printf("no media server \"%s\"", name);

		launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_NOT_FOUND, message);
	}
	return found;
}

/* media.backends: the kinds of server and how they sign in */
static void
m_media_backends(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) backends = launch_media_manager_list_backends(MEDIA(server));
	JsonArray *array = json_array_new();
	guint i;

	(void)user_data;
	for (i = 0; i < backends->len; i++)
	{
		LaunchMediaBackend *backend = g_ptr_array_index(backends, i);
		LaunchMediaCapabilities caps = launch_media_backend_get_capabilities(backend);
		g_autoptr(GFlagsClass) flags = g_type_class_ref(LAUNCH_TYPE_MEDIA_CAPABILITIES);
		JsonObject *object = json_object_new();
		JsonArray *can = json_array_new();
		guint f;

		json_object_set_string_member(object, "id", launch_media_backend_get_id(backend));
		json_object_set_string_member(object, "name", launch_media_backend_get_name(backend));
		for (f = 0; f < flags->n_values; f++)
			if ((caps & flags->values[f].value) != 0)
				json_array_add_string_element(can, flags->values[f].value_nick);
		json_object_set_array_member(object, "capabilities", can);
		json_array_add_object_element(array, object);
	}
	launch_control_invocation_return_value(inv, take_array(array));
}

/* media.servers {backend?}: the servers added (never their tokens) */
static void
m_media_servers(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) servers = NULL;
	JsonArray *array = json_array_new();
	guint i;

	(void)user_data;
	servers = launch_media_manager_list_servers(MEDIA(server),
	                                            launch_control_invocation_get_string(inv, "backend", FALSE, NULL));
	for (i = 0; i < servers->len; i++)
		json_array_add_element(array, launch_media_server_to_json(g_ptr_array_index(servers, i)));
	launch_control_invocation_return_value(inv, take_array(array));
}

/* media.libraries {server?}: each server's libraries with item counts */
static void
m_media_libraries(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GPtrArray) libraries = NULL;
	const gchar *which = launch_control_invocation_get_string(inv, "server", FALSE, NULL);
	JsonArray *array;
	guint i;

	(void)user_data;
	if (which != NULL)
	{
		g_autoptr(LaunchMediaServer) found = launch_media_manager_find_server(MEDIA(server), which);

		if (found == NULL)
		{
			g_autoptr(GError) error = g_error_new(LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no media server \"%s\"", which);

			launch_control_invocation_return_error(inv, error);
			return;
		}
	}
	array = json_array_new();
	libraries = launch_media_manager_list_libraries(MEDIA(server), which);
	for (i = 0; i < libraries->len; i++)
		json_array_add_element(array, launch_media_library_to_json(g_ptr_array_index(libraries, i)));
	launch_control_invocation_return_value(inv, take_array(array));
}

/* media.library_update {server, library, in_all_items}: a library in or
 * out of All items */
static void
m_media_library_update(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchMediaLibrary) library = NULL;
	const gchar *which = launch_control_invocation_get_string(inv, "server", TRUE, NULL);
	const gchar *name = launch_control_invocation_get_string(inv, "library", TRUE, NULL);
	JsonObject *params = launch_control_invocation_get_params(inv);

	(void)user_data;
	if (which == NULL || name == NULL || !json_object_has_member(params, "in_all_items"))
	{
		launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_INVALID,
		                                               "server, library and in_all_items are required");
		return;
	}
	if (!launch_media_manager_set_library_in_all_items(MEDIA(server), which, name,
	                                                   launch_control_invocation_get_bool(inv, "in_all_items", TRUE),
	                                                   &error))
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	library = launch_media_manager_find_library(MEDIA(server), which, name);
	launch_control_invocation_return_value(inv, library != NULL ? launch_media_library_to_json(library)
	                                                            : json_node_init_boolean(json_node_alloc(), TRUE));
}

/*
 * A sign-in in progress: the server being added, the login, and once a
 * PIN sign-in is done, the account's servers to choose from.  Kept on the
 * control server between media.login_begin and media.login_poll.
 */
typedef struct
{
	LaunchMediaServer *server;
	LaunchMediaLogin  *login;
	gchar             *token;       /* the account token after a PIN sign-in */
	GPtrArray         *discovered;  /* LaunchMediaDiscovered */
	gboolean           sync;
} MediaLogin;

static void
media_login_free(
	gpointer data
){
	MediaLogin *state = data;

	launch_media_server_free(state->server);
	launch_media_login_free(state->login);
	g_free(state->token);
	g_clear_pointer(&state->discovered, g_ptr_array_unref);
	g_free(state);
}

/* the control server's sign-ins, by id */
static GHashTable *
media_logins(
	LaunchControlServer *server
){
	GHashTable *logins = g_object_get_data(G_OBJECT(server), "launch-media-logins");

	if (logins == NULL)
	{
		logins = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, media_login_free);
		g_object_set_data_full(G_OBJECT(server), "launch-media-logins", logins, (GDestroyNotify)g_hash_table_unref);
	}
	return logins;
}

/* the network part of a sign-in runs on a worker; the rest here */
typedef struct
{
	LaunchControlServer     *server;   /* weak, through the invocation's lifetime */
	LaunchControlInvocation *inv;
	LaunchMediaManager      *media;
	MediaLogin              *state;    /* owned until stored or freed */
	gchar                   *login_id; /* for polls: the stored state's id */
	gchar                   *choose;   /* login_choose: the server name or machine id */
	LaunchMediaLoginStatus   status;
	gchar                   *token;
	gchar                   *info;
	GError                  *error;
} MediaJob;

static void
media_job_free(
	MediaJob *job
){
	g_clear_object(&job->inv);
	g_clear_object(&job->media);
	if (job->state != NULL)
		media_login_free(job->state);
	g_free(job->login_id);
	g_free(job->choose);
	g_free(job->token);
	g_free(job->info);
	g_clear_error(&job->error);
	g_free(job);
}

/* the method that runs the login_finish step and, for a PIN, discovery */
static void
media_finish_thread(
	GTask        *task,
	gpointer      source,
	gpointer      task_data,
	GCancellable *cancellable
){
	MediaJob *job = task_data;
	MediaLogin *state = job->state;

	(void)source;
	job->status = launch_media_manager_login_finish(job->media, state->server, state->login, &job->token, cancellable,
	                                                &job->error);
	/* a PIN gives an account: list its servers */
	if (job->status == LAUNCH_MEDIA_LOGIN_DONE && state->login->method == LAUNCH_MEDIA_LOGIN_PIN)
	{
		state->discovered = launch_media_manager_discover(job->media, state->server, job->token, cancellable,
		                                                  &job->error);
		if (state->discovered == NULL)
			job->status = LAUNCH_MEDIA_LOGIN_FAILED;
	}
	g_task_return_boolean(task, TRUE);
}

/* adds the signed-in server and answers with it (syncing it in the background) */
static void
media_add_and_answer(
	MediaJob    *job,
	const gchar *token
){
	g_autoptr(GError) error = NULL;
	LaunchMediaServer *server = job->state->server;

	if (!launch_media_manager_add_server(job->media, server, token, &error))
	{
		launch_control_invocation_return_error(job->inv, error);
		return;
	}
	if (job->state->sync)
		launch_media_manager_sync_async(job->media, server->id, TRUE, NULL, NULL, NULL);
	launch_control_invocation_return_value(job->inv, launch_media_server_to_json(server));
}

/* discovered servers as JSON (names, ids, owned; never tokens) */
static JsonNode *
discovered_to_array(
	GPtrArray *discovered
){
	JsonArray *array = json_array_new();
	guint i;

	for (i = 0; discovered != NULL && i < discovered->len; i++)
	{
		LaunchMediaDiscovered *d = g_ptr_array_index(discovered, i);
		JsonObject *object = json_object_new();

		json_object_set_string_member(object, "name", d->name != NULL ? d->name : "");
		json_object_set_string_member(object, "machine_id", d->machine_id != NULL ? d->machine_id : "");
		json_object_set_boolean_member(object, "owned", d->owned);
		json_array_add_object_element(array, object);
	}
	return take_array(array);
}

static void
on_media_finished(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	MediaJob *job = g_task_get_task_data(G_TASK(result));
	JsonObject *answer;

	(void)source;
	(void)user_data;
	if (job->status == LAUNCH_MEDIA_LOGIN_FAILED)
	{
		/* a failed stored sign-in is over: the table frees it */
		if (job->login_id != NULL)
		{
			job->state = NULL;
			g_hash_table_remove(media_logins(job->server), job->login_id);
		}
		launch_control_invocation_return_error(job->inv, job->error);
		return;
	}
	if (job->status == LAUNCH_MEDIA_LOGIN_PENDING)
	{
		answer = json_object_new();
		json_object_set_string_member(answer, "status", "pending");
		launch_control_invocation_return_value(job->inv, json_node_init_object(json_node_alloc(), answer));
		json_object_unref(answer);
		job->state = NULL; /* still stored */
		return;
	}
	/* done: a PIN sign-in waits for media.login_choose; others are added */
	if (job->state->login->method == LAUNCH_MEDIA_LOGIN_PIN)
	{
		job->state->token = g_steal_pointer(&job->token);
		answer = json_object_new();
		json_object_set_string_member(answer, "status", "choose");
		json_object_set_member(answer, "servers", discovered_to_array(job->state->discovered));
		launch_control_invocation_return_value(job->inv, json_node_init_object(json_node_alloc(), answer));
		json_object_unref(answer);
		job->state = NULL;
		return;
	}
	if (job->login_id != NULL)
	{
		/* the stored state becomes the job's: added, then forgotten */
		g_autofree gchar *key = NULL;

		g_hash_table_steal_extended(media_logins(job->server), job->login_id, (gpointer *)&key, NULL);
	}
	media_add_and_answer(job, job->token);
}

/* a job's state: a new sign-in, or the stored one named by "login" */
static MediaJob *
media_job_new(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv
){
	MediaJob *job = g_new0(MediaJob, 1);

	job->server = server;
	job->inv = g_object_ref(inv);
	job->media = g_object_ref(MEDIA(server));
	return job;
}

/* a new server record from {backend, url, name, insecure, sync} */
static MediaLogin *
media_login_from_params(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	LaunchMediaLoginMethod   method
){
	g_autoptr(GError) error = NULL;
	const gchar *backend = param_required(inv, "backend");
	MediaLogin *state;
	LaunchMediaServer *record;

	if (backend == NULL)
		return NULL;
	record = launch_media_manager_new_server(MEDIA(server), backend,
	                                         launch_control_invocation_get_string(inv, "name", FALSE, NULL),
	                                         launch_control_invocation_get_string(inv, "url", FALSE, NULL), &error);
	if (record == NULL)
	{
		launch_control_invocation_return_error(inv, error);
		return NULL;
	}
	record->verify_tls = !launch_control_invocation_get_bool(inv, "insecure", FALSE);
	state = g_new0(MediaLogin, 1);
	state->server = record;
	state->login = launch_media_login_new(method, launch_control_invocation_get_string(inv, "user", FALSE, NULL),
	                                      launch_control_invocation_get_string(inv, "secret", FALSE, NULL));
	state->sync = launch_control_invocation_get_bool(inv, "sync", TRUE);
	return state;
}

/* media.server_add {backend, url, name, method (password|token), user, secret, insecure, sync} */
static void
m_media_server_add(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GTask) task = NULL;
	const gchar *method_text = launch_control_invocation_get_string(inv, "method", FALSE, NULL);
	gint method = LAUNCH_MEDIA_LOGIN_TOKEN;
	MediaJob *job;
	MediaLogin *state;

	(void)user_data;
	if (method_text != NULL && !launch_enum_from_nick(LAUNCH_TYPE_MEDIA_LOGIN_METHOD, method_text, &method))
	{
		launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_INVALID, "method: password or token");
		return;
	}
	if (method != LAUNCH_MEDIA_LOGIN_PASSWORD && method != LAUNCH_MEDIA_LOGIN_TOKEN)
	{
		launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_INVALID,
		                                               "codes (quick-connect, pin) use media.login_begin");
		return;
	}
	state = media_login_from_params(server, inv, (LaunchMediaLoginMethod)method);
	if (state == NULL)
		return;
	job = media_job_new(server, inv);
	job->state = state;
	task = g_task_new(NULL, NULL, on_media_finished, NULL);
	g_task_set_task_data(task, job, (GDestroyNotify)media_job_free);
	g_task_run_in_thread(task, media_finish_thread);
}

static void
media_begin_thread(
	GTask        *task,
	gpointer      source,
	gpointer      task_data,
	GCancellable *cancellable
){
	MediaJob *job = task_data;

	(void)source;
	job->status = launch_media_manager_login_begin(job->media, job->state->server, job->state->login, cancellable,
	                                               &job->error) ? LAUNCH_MEDIA_LOGIN_PENDING : LAUNCH_MEDIA_LOGIN_FAILED;
	g_task_return_boolean(task, TRUE);
}

static void
on_media_begun(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	MediaJob *job = g_task_get_task_data(G_TASK(result));
	g_autofree gchar *id = NULL;
	JsonObject *answer;
	LaunchMediaLogin *login;

	(void)source;
	(void)user_data;
	if (job->status == LAUNCH_MEDIA_LOGIN_FAILED)
	{
		launch_control_invocation_return_error(job->inv, job->error);
		return;
	}
	login = job->state->login;
	id = g_uuid_string_random();
	answer = json_object_new();
	json_object_set_string_member(answer, "login", id);
	json_object_set_string_member(answer, "code", login->code != NULL ? login->code : "");
	json_object_set_string_member(answer, "link", login->link != NULL ? login->link : "");
	json_object_set_int_member(answer, "interval", login->interval);
	json_object_set_int_member(answer, "expires", login->expires);
	g_hash_table_replace(media_logins(job->server), g_strdup(id), g_steal_pointer(&job->state));
	launch_control_invocation_return_value(job->inv, json_node_init_object(json_node_alloc(), answer));
	json_object_unref(answer);
}

/* media.login_begin {backend, url, name, method (quick-connect|pin), insecure, sync}:
 * the code and link to show; poll with media.login_poll */
static void
m_media_login_begin(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GTask) task = NULL;
	const gchar *method_text = param_required(inv, "method");
	gint method;
	MediaJob *job;
	MediaLogin *state;

	(void)user_data;
	if (method_text == NULL)
		return;
	if (!launch_enum_from_nick(LAUNCH_TYPE_MEDIA_LOGIN_METHOD, method_text, &method) ||
	    (method != LAUNCH_MEDIA_LOGIN_QUICK_CONNECT && method != LAUNCH_MEDIA_LOGIN_PIN))
	{
		launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_INVALID, "method: quick-connect or pin");
		return;
	}
	state = media_login_from_params(server, inv, (LaunchMediaLoginMethod)method);
	if (state == NULL)
		return;
	job = media_job_new(server, inv);
	job->state = state;
	task = g_task_new(NULL, NULL, on_media_begun, NULL);
	g_task_set_task_data(task, job, (GDestroyNotify)media_job_free);
	g_task_run_in_thread(task, media_begin_thread);
}

/* media.login_poll {login}: {status: pending} | the server added | {status: choose, servers} */
static void
m_media_login_poll(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GTask) task = NULL;
	const gchar *id = param_required(inv, "login");
	MediaLogin *state;
	MediaJob *job;

	(void)user_data;
	if (id == NULL)
		return;
	state = g_hash_table_lookup(media_logins(server), id);
	if (state == NULL || state->token != NULL)
	{
		launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_NOT_FOUND,
		                                               state == NULL ? "no such sign-in (it ended or expired)"
		                                                             : "signed in: choose a server (media.login_choose)");
		return;
	}
	job = media_job_new(server, inv);
	job->login_id = g_strdup(id);
	/* the worker reads the stored state; it stays in the table meanwhile */
	job->state = state;
	task = g_task_new(NULL, NULL, on_media_finished, NULL);
	g_task_set_task_data(task, job, (GDestroyNotify)media_job_free);
	g_task_run_in_thread(task, media_finish_thread);
}

static void
media_choose_thread(
	GTask        *task,
	gpointer      source,
	gpointer      task_data,
	GCancellable *cancellable
){
	MediaJob *job = task_data;
	LaunchMediaDiscovered *chosen = NULL;
	guint i;

	(void)source;
	for (i = 0; job->state->discovered != NULL && i < job->state->discovered->len; i++)
	{
		LaunchMediaDiscovered *d = g_ptr_array_index(job->state->discovered, i);

		if (g_strcmp0(d->machine_id, job->choose) == 0 || g_ascii_strcasecmp(d->name != NULL ? d->name : "",
		                                                                       job->choose) == 0)
			chosen = d;
	}
	if (chosen == NULL)
		g_set_error(&job->error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "the account has no server \"%s\"", job->choose);
	else if (launch_media_manager_choose_address(job->media, job->state->server, chosen, cancellable, &job->error))
		job->token = g_strdup(chosen->token);
	g_task_return_boolean(task, TRUE);
}

static void
on_media_chosen(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	MediaJob *job = g_task_get_task_data(G_TASK(result));

	(void)source;
	(void)user_data;
	/* the stored state is the job's now: added or not, the sign-in ends */
	if (job->token == NULL)
	{
		launch_control_invocation_return_error(job->inv, job->error);
		return;
	}
	media_add_and_answer(job, job->token);
}

/* media.login_choose {login, server}: adds the account's server (name or machine id) */
static void
m_media_login_choose(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GTask) task = NULL;
	const gchar *id = param_required(inv, "login");
	const gchar *choice;
	MediaLogin *state;
	MediaJob *job;

	(void)user_data;
	if (id == NULL || (choice = param_required(inv, "server")) == NULL)
		return;
	state = g_hash_table_lookup(media_logins(server), id);
	if (state == NULL || state->token == NULL)
	{
		launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_NOT_FOUND,
		                                               "no finished plex.tv sign-in with that id");
		return;
	}
	job = media_job_new(server, inv);
	job->choose = g_strdup(choice);
	{
		gchar *key = NULL;

		g_hash_table_steal_extended(media_logins(server), id, (gpointer *)&key, NULL);
		g_free(key);
	}
	job->state = state;
	task = g_task_new(NULL, NULL, on_media_chosen, NULL);
	g_task_set_task_data(task, job, (GDestroyNotify)media_job_free);
	g_task_run_in_thread(task, media_choose_thread);
}

/* media.server_remove {server}: the server, its items and its token */
static void
m_media_server_remove(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(LaunchMediaServer) target = NULL;
	g_autoptr(GError) error = NULL;
	JsonObject *answer;
	guint removed;

	(void)user_data;
	target = param_server(server, inv);
	if (target == NULL)
		return;
	if (!launch_media_manager_remove_server(MEDIA(server), target->id, &removed, &error))
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	answer = json_object_new();
	json_object_set_string_member(answer, "id", target->id);
	json_object_set_int_member(answer, "removed_items", removed);
	launch_control_invocation_return_value(inv, json_node_init_object(json_node_alloc(), answer));
	json_object_unref(answer);
}

/* media.server_update {server, name, url, enabled, verify_tls} */
static void
m_media_server_update(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(LaunchMediaServer) target = NULL;
	g_autoptr(GError) error = NULL;
	JsonObject *params = launch_control_invocation_get_params(inv);
	const gchar *text;

	(void)user_data;
	target = param_server(server, inv);
	if (target == NULL)
		return;
	if ((text = launch_control_invocation_get_string(inv, "name", FALSE, NULL)) != NULL)
	{
		g_free(target->name);
		target->name = g_strdup(text);
	}
	if ((text = launch_control_invocation_get_string(inv, "url", FALSE, NULL)) != NULL)
	{
		if (!g_str_has_prefix(text, "http://") && !g_str_has_prefix(text, "https://"))
		{
			launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_INVALID, "url: an http(s) URL");
			return;
		}
		g_free(target->url);
		target->url = g_strdup(text);
	}
	if (json_object_has_member(params, "enabled"))
		target->enabled = launch_control_invocation_get_bool(inv, "enabled", target->enabled);
	if (json_object_has_member(params, "verify_tls"))
		target->verify_tls = launch_control_invocation_get_bool(inv, "verify_tls", target->verify_tls);
	if (!launch_media_manager_update_server(MEDIA(server), target, &error))
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	launch_control_invocation_return_value(inv, launch_media_server_to_json(target));
}

static void
media_test_thread(
	GTask        *task,
	gpointer      source,
	gpointer      task_data,
	GCancellable *cancellable
){
	MediaJob *job = task_data;

	(void)source;
	job->info = launch_media_manager_test_server(job->media, job->choose, cancellable, &job->error);
	g_task_return_boolean(task, TRUE);
}

static void
on_media_tested(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	MediaJob *job = g_task_get_task_data(G_TASK(result));

	(void)source;
	(void)user_data;
	if (job->info == NULL)
		launch_control_invocation_return_error(job->inv, job->error);
	else
		launch_control_invocation_return_value(job->inv, json_node_init_string(json_node_alloc(), job->info));
}

/* media.server_test {server}: who the server says it is, with the stored token */
static void
m_media_server_test(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GTask) task = NULL;
	g_autoptr(LaunchMediaServer) target = NULL;
	MediaJob *job;

	(void)user_data;
	target = param_server(server, inv);
	if (target == NULL)
		return;
	job = media_job_new(server, inv);
	job->choose = g_strdup(target->id);
	task = g_task_new(NULL, NULL, on_media_tested, NULL);
	g_task_set_task_data(task, job, (GDestroyNotify)media_job_free);
	g_task_run_in_thread(task, media_test_thread);
}

static void
on_media_synced(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(LaunchControlInvocation) inv = user_data;
	g_autoptr(GError) error = NULL;
	JsonObject *answer;
	guint added;
	guint updated;
	guint removed;

	if (!launch_media_manager_sync_finish(LAUNCH_MEDIA_MANAGER(source), result, &added, &updated, &removed, &error))
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	answer = json_object_new();
	json_object_set_int_member(answer, "added", added);
	json_object_set_int_member(answer, "updated", updated);
	json_object_set_int_member(answer, "removed", removed);
	launch_control_invocation_return_value(inv, json_node_init_object(json_node_alloc(), answer));
	json_object_unref(answer);
}

/* media.sync {server?, full}: answers when merged */
static void
m_media_sync(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	(void)user_data;
	launch_media_manager_sync_async(MEDIA(server), launch_control_invocation_get_string(inv, "server", FALSE, NULL),
	                                launch_control_invocation_get_bool(inv, "full", FALSE), NULL, on_media_synced,
	                                g_object_ref(inv));
}

static void
on_media_continue(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(LaunchControlInvocation) inv = user_data;
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) entries = NULL;

	entries = launch_media_manager_list_continue_finish(LAUNCH_MEDIA_MANAGER(source), result, &error);
	if (entries == NULL)
		launch_control_invocation_return_error(inv, error);
	else
		launch_control_invocation_return_value(inv, entries_to_array(entries));
}

/* media.continue {refresh}: what to resume and what is next, every server */
static void
m_media_continue(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	(void)user_data;
	launch_media_manager_list_continue_async(MEDIA(server), launch_control_invocation_get_bool(inv, "refresh", FALSE),
	                                         NULL, on_media_continue, g_object_ref(inv));
}

static void
on_media_children(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(LaunchControlInvocation) inv = user_data;
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) entries = NULL;

	entries = launch_media_manager_list_children_finish(LAUNCH_MEDIA_MANAGER(source), result, &error);
	if (entries == NULL)
		launch_control_invocation_return_error(inv, error);
	else
		launch_control_invocation_return_value(inv, entries_to_array(entries));
}

/* media.children {item, ref?}: a show's seasons (or a season's episodes), an album's tracks */
static void
m_media_children(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	LaunchItem *item;

	(void)user_data;
	item = param_item(server, inv);
	if (item == NULL)
		return;
	launch_media_manager_list_children_async(MEDIA(server), item,
	                                         launch_control_invocation_get_string(inv, "ref", FALSE, NULL), NULL,
	                                         on_media_children, g_object_ref(inv));
}

/* media.play {item, entry?, start? (ms; -1 resumes)}: returns the session */
static void
m_media_play(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	LaunchSession *session;
	LaunchItem *item;

	(void)user_data;
	item = param_item(server, inv);
	if (item == NULL)
		return;
	session = launch_media_manager_play(MEDIA(server), item, launch_control_invocation_get_string(inv, "entry", FALSE,
	                                                                                              NULL),
	                                    launch_control_invocation_get_int(inv, "start", -1), &error);
	if (session == NULL)
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	launch_control_invocation_return_value(inv, launch_session_to_json(session));
}

static void
on_media_played(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(LaunchControlInvocation) inv = user_data;
	g_autoptr(GError) error = NULL;

	if (!launch_media_manager_set_played_finish(LAUNCH_MEDIA_MANAGER(source), result, &error))
		launch_control_invocation_return_error(inv, error);
	else
		launch_control_invocation_return_value(inv, json_node_init_boolean(json_node_alloc(), TRUE));
}

/* media.set_played {item, entry?, played (default true)} */
static void
m_media_set_played(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	LaunchItem *item;

	(void)user_data;
	item = param_item(server, inv);
	if (item == NULL)
		return;
	launch_media_manager_set_played_async(MEDIA(server), item,
	                                      launch_control_invocation_get_string(inv, "entry", FALSE, NULL),
	                                      launch_control_invocation_get_bool(inv, "played", TRUE), NULL, on_media_played,
	                                      g_object_ref(inv));
}

/* -- registration ----------------------------------------------------------- */

void
launch_control_methods_register(
	LaunchControlServer *server
){
	static const struct
	{
		const gchar             *name;
		const gchar             *description;
		LaunchControlMethodFunc  func;
		gpointer                 data;
	} table[] = {
		{ "items.list", "Items: {kind, provider, tag, favorites, hidden, limit}", m_items_list, NULL },
		{ "items.get", "One item with profiles, notes, links, metadata, sessions: {item}", m_items_get, NULL },
		{ "items.search", "Full-text search: {text}", m_items_search, NULL },
		{ "items.add", "Add an item: {program, title, kind, provider}", m_items_add, NULL },
		{ "items.update", "Edit an item: {item, title, sort_title, kind, icon, description, favorite, hidden, rating, status}",
		  m_items_update, NULL },
		{ "items.remove", "Remove an item and its records: {item}", m_items_remove, NULL },
		{ "tags.list", "Every tag in use", m_tags_list, NULL },
		{ "tags.add", "Tag an item: {item, tag}", m_tags_change, GINT_TO_POINTER(TRUE) },
		{ "tags.remove", "Untag an item: {item, tag}", m_tags_change, GINT_TO_POINTER(FALSE) },
		{ "notes.list", "An item's notes: {item}", m_item_records, (gpointer)"notes" },
		{ "notes.add", "Add a note: {item, text}", m_notes_add, NULL },
		{ "notes.remove", "Remove a note: {id}", m_record_remove, (gpointer)"notes" },
		{ "links.list", "An item's links: {item}", m_item_records, (gpointer)"links" },
		{ "links.add", "Add a link: {item, url, label, kind}", m_links_add, NULL },
		{ "links.remove", "Remove a link: {id}", m_record_remove, (gpointer)"links" },
		{ "metadata.list", "An item's metadata: {item}", m_item_records, (gpointer)"metadata" },
		{ "metadata.set", "Set metadata: {item, key, value, source}", m_metadata_set, NULL },
		{ "profiles.list", "An item's launch profiles: {item}", m_item_records, (gpointer)"profiles" },
		{ "profiles.command", "The command a launch would run: {item, profile}", m_profiles_command, NULL },
		{ "collections.list", "Collections and smart collections", m_collections_list, NULL },
		{ "collections.items", "A collection's items: {collection}", m_collections_items, NULL },
		{ "collections.add-item", "Add an item to a collection: {collection, item}", m_collections_membership,
		  GINT_TO_POINTER(TRUE) },
		{ "collections.remove-item", "Remove an item from a collection: {collection, item}",
		  m_collections_membership, GINT_TO_POINTER(FALSE) },
		{ "launch", "Launch an item: {item, profile}; returns the session", m_launch, NULL },
		{ "sessions.list", "Running sessions, or stored history: {history, item, limit}", m_sessions_list, NULL },
		{ "sessions.stop", "Stop a session: {session | item, force}", m_sessions_stop, NULL },
		{ "scan", "Scan providers for new items: {provider}", m_scan, NULL },
		{ "query", "Run an LQL query: {query}", m_query, NULL },
		{ "providers.list", "Providers and whether they are enabled", m_providers_list, NULL },
		{ "config.get", "An option's value: {key}; every option without key", m_config_get, NULL },
		{ "config.set", "Set and save an option: {key, value, confirm}", m_config_set, NULL },
		{ "library.export", "The whole library as YAML", m_library_export, NULL },
		{ "library.health", "What is wrong: items that cannot launch, games without covers, duplicates",
		  m_library_health, NULL },
		{ "library.stats", "Playtime over the last weeks: {weeks (12), top (10), format (json, org)}", m_library_stats,
		  NULL },
		{ "items.random", "One item to play, the backlog and never played first: {kind, tag, any}", m_items_random, NULL },
		{ "runners.list", "Wine, Proton and umu runners found", m_runners_list, NULL },
		{ "systems.list", "Emulator systems", m_systems_list, NULL },
		{ "build", "Build a source item: {item, profile, update}; answers when done", m_build, NULL },
		{ "metadata.fetch", "Fetch and apply metadata: {item, force, sources}; answers when done", m_metadata_fetch, NULL },
		{ "artwork.choices", "Images the sources offer: {item, kind (cover), search}; answers when listed", m_artwork_choices,
		  NULL },
		{ "artwork.set", "Make an image the item's own: {item, kind (cover), url | file}", m_artwork_set, NULL },
		{ "metadata.sources", "Metadata sources, enabled and configured", m_metadata_sources, NULL },
		{ "plugins.list", "Plugins found: state, hooks, commands, granted capabilities", m_plugins_list, NULL },
		{ "saves.locate", "Where an item's saves are now: {item}", m_saves_locate, NULL },
		{ "saves.list", "Save backups, newest first: {item?}", m_saves_list, NULL },
		{ "saves.backup", "Back up saves: {items | item | all, changed, reason}; answers when done", m_saves_backup, NULL },
		{ "saves.restore", "Restore saves: {items | item, backup?, safety (default true)}", m_saves_restore, NULL },
		{ "saves.delete", "Delete a save backup: {backup}", m_saves_delete, NULL },
		{ "saves.paths", "An item's hand-added save paths: {item, add?, remove?}", m_saves_paths, NULL },
		{ "plugins.run", "Run a loaded plugin's command: {plugin, command, argument}", m_plugins_run, NULL },
		{ "media.backends", "Media-server backends and how they sign in", m_media_backends, NULL },
		{ "media.servers", "Media servers added (never their tokens): {backend?}", m_media_servers, NULL },
		{ "media.server_add", "Add a media server: {backend, url, name, method (password|token), user, secret, insecure, "
		  "sync}", m_media_server_add, NULL },
		{ "media.login_begin", "Start a sign-in with a code: {backend, url, name, method (quick-connect|pin), insecure}; "
		  "returns {login, code, link}", m_media_login_begin, NULL },
		{ "media.login_poll", "Poll a sign-in: {login}; {status: pending}, the server added, or {status: choose, servers}",
		  m_media_login_poll, NULL },
		{ "media.login_choose", "Add an account's server after a plex.tv sign-in: {login, server}", m_media_login_choose,
		  NULL },
		{ "media.server_update", "Change a media server: {server, name, url, enabled, verify_tls}", m_media_server_update,
		  NULL },
		{ "media.server_remove", "Remove a media server with its items and token: {server}", m_media_server_remove, NULL },
		{ "media.libraries", "Each media server's libraries (views, sections) with item counts: {server?}",
		  m_media_libraries, NULL },
		{ "media.library_update", "Put a media library in All items or keep it out: {server, library, in_all_items}",
		  m_media_library_update, NULL },
		{ "media.server_test", "Ask a media server who it is: {server}", m_media_server_test, NULL },
		{ "media.sync", "Sync media servers: {server?, full}; answers when merged", m_media_sync, NULL },
		{ "media.continue", "Continue watching across servers: {refresh}", m_media_continue, NULL },
		{ "media.children", "Seasons, episodes or tracks: {item, ref?}", m_media_children, NULL },
		{ "media.play", "Play a media item: {item, entry?, start? (ms)}; returns the session", m_media_play, NULL },
		{ "media.set_played", "Mark watched or unwatched: {item, entry?, played}", m_media_set_played, NULL },
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(table); i++)
		launch_control_server_register_method(server, table[i].name, table[i].description, table[i].func,
		                                      table[i].data, NULL);
}

/* -- events ----------------------------------------------------------------- */

typedef struct
{
	LaunchControlServer *server;    /* not owned: the server owns us */
	GPtrArray           *handlers;  /* GObject instance, then handler id, pairs */
	GHashTable          *watched;   /* LaunchSession -> exited handler id */
} Events;

static void
watch(
	Events   *events,
	gpointer  instance,
	gulong    handler
){
	g_ptr_array_add(events->handlers, g_object_ref(instance));
	g_ptr_array_add(events->handlers, GSIZE_TO_POINTER((gsize)handler));
}

static void
on_item_added(
	LaunchLibrary *library,
	LaunchItem    *item,
	gpointer       user_data
){
	Events *events = user_data;

	(void)library;
	launch_control_server_emit_event(events->server, "item", "added", launch_item_to_json(item));
}

static void
on_item_changed(
	LaunchLibrary *library,
	LaunchItem    *item,
	gpointer       user_data
){
	Events *events = user_data;

	(void)library;
	launch_control_server_emit_event(events->server, "item", "changed", launch_item_to_json(item));
}

static void
on_item_removed(
	LaunchLibrary *library,
	LaunchItem    *item,
	gpointer       user_data
){
	Events *events = user_data;

	(void)library;
	launch_control_server_emit_event(events->server, "item", "removed", launch_item_to_json(item));
}

static void
on_records_changed(
	LaunchLibrary *library,
	const gchar   *item_id,
	const gchar   *what,
	gpointer       user_data
){
	Events *events = user_data;
	JsonObject *object = json_object_new();

	(void)library;
	json_object_set_string_member(object, "item_id", item_id);
	json_object_set_string_member(object, "records", what);
	launch_control_server_emit_event(events->server, "item", "records-changed",
	                                 json_node_init_object(json_node_alloc(), object));
	json_object_unref(object);
}

static void
on_collections_changed(
	LaunchLibrary *library,
	gpointer       user_data
){
	Events *events = user_data;

	(void)library;
	launch_control_server_emit_event(events->server, "collection", "changed", NULL);
}

static void
on_session_exited(
	LaunchSession *session,
	gpointer       user_data
){
	Events *events = user_data;
	gpointer handler;

	launch_control_server_emit_event(events->server, "session", "exited", launch_session_to_json(session));
	/* a session exits once: stop watching it */
	if (g_hash_table_steal_extended(events->watched, session, NULL, &handler))
	{
		g_signal_handler_disconnect(session, (gulong)GPOINTER_TO_SIZE(handler));
		g_object_unref(session);
	}
}

/* new running sessions become "started" events; their exit "exited" */
static void
on_sessions_changed(
	GListModel *sessions,
	guint       position,
	guint       removed,
	guint       added,
	gpointer    user_data
){
	Events *events = user_data;
	guint i;

	(void)removed;
	for (i = position; i < position + added; i++)
	{
		g_autoptr(LaunchSession) session = g_list_model_get_item(sessions, i);

		if (g_hash_table_contains(events->watched, session))
			continue;
		g_hash_table_insert(events->watched, g_object_ref(session),
		                    GSIZE_TO_POINTER((gsize)g_signal_connect(session, "exited",
		                                                             G_CALLBACK(on_session_exited), events)));
		launch_control_server_emit_event(events->server, "session", "started", launch_session_to_json(session));
	}
}

static void
on_metadata_fetched(
	LaunchService *service,
	LaunchItem    *item,
	guint          changes,
	gpointer       user_data
){
	Events *events = user_data;
	JsonObject *object = json_object_new();
	JsonNode *node = json_node_new(JSON_NODE_OBJECT);

	(void)service;
	json_object_set_string_member(object, "item_id", launch_item_get_id(item));
	json_object_set_int_member(object, "changes", changes);
	json_node_take_object(node, object);
	launch_control_server_emit_event(events->server, "metadata", "fetched", node);
}

/* a backup made or restored: the "saves" topic */
static void
on_saves_event(
	LaunchSaves      *saves,
	LaunchSaveBackup *backup,
	gpointer          user_data
){
	Events *events = user_data;
	JsonNode *node = json_node_new(JSON_NODE_OBJECT);

	(void)saves;
	json_node_take_object(node, backup_to_json(backup));
	launch_control_server_emit_event(events->server, "saves", "backed-up", node);
}

static void
on_saves_restored(
	LaunchSaves      *saves,
	LaunchSaveBackup *backup,
	gpointer          user_data
){
	Events *events = user_data;
	JsonNode *node = json_node_new(JSON_NODE_OBJECT);

	(void)saves;
	json_node_take_object(node, backup_to_json(backup));
	launch_control_server_emit_event(events->server, "saves", "restored", node);
}

/* the "media" topic */
static void
on_media_synced_event(
	LaunchMediaManager *media,
	const gchar        *server_id,
	guint               added,
	guint               updated,
	guint               removed,
	gpointer            user_data
){
	Events *events = user_data;
	JsonObject *object = json_object_new();

	(void)media;
	json_object_set_string_member(object, "server", server_id);
	json_object_set_int_member(object, "added", added);
	json_object_set_int_member(object, "updated", updated);
	json_object_set_int_member(object, "removed", removed);
	launch_control_server_emit_event(events->server, "media", "synced", json_node_init_object(json_node_alloc(), object));
	json_object_unref(object);
}

/* a step of a sync's background artwork */
static void
on_media_artwork_event(
	LaunchMediaManager *media,
	const gchar        *server_id,
	guint               stored,
	guint               remaining,
	gpointer            user_data
){
	Events *events = user_data;
	JsonObject *object = json_object_new();

	(void)media;
	json_object_set_string_member(object, "server", server_id);
	json_object_set_int_member(object, "stored", stored);
	json_object_set_int_member(object, "remaining", remaining);
	launch_control_server_emit_event(events->server, "media", "artwork", json_node_init_object(json_node_alloc(), object));
	json_object_unref(object);
}

static void
on_media_progress(
	LaunchMediaManager *media,
	const gchar        *item_id,
	const gchar        *entry,
	gint64              position,
	gint64              duration,
	gboolean            paused,
	gpointer            user_data
){
	Events *events = user_data;
	JsonObject *object = json_object_new();

	(void)media;
	json_object_set_string_member(object, "item_id", item_id);
	json_object_set_string_member(object, "entry", entry);
	json_object_set_int_member(object, "position", position);
	json_object_set_int_member(object, "duration", duration);
	json_object_set_boolean_member(object, "paused", paused);
	launch_control_server_emit_event(events->server, "media", "progress", json_node_init_object(json_node_alloc(), object));
	json_object_unref(object);
}

static void
on_media_played_event(
	LaunchMediaManager *media,
	const gchar        *item_id,
	const gchar        *entry,
	gboolean            played,
	gpointer            user_data
){
	Events *events = user_data;
	JsonObject *object = json_object_new();

	(void)media;
	json_object_set_string_member(object, "item_id", item_id);
	json_object_set_string_member(object, "entry", entry);
	json_object_set_boolean_member(object, "played", played);
	launch_control_server_emit_event(events->server, "media", "played", json_node_init_object(json_node_alloc(), object));
	json_object_unref(object);
}

static void
on_media_servers_changed(
	LaunchMediaManager *media,
	gpointer            user_data
){
	Events *events = user_data;

	(void)media;
	launch_control_server_emit_event(events->server, "media", "servers-changed", NULL);
}

static void
on_media_libraries_changed(
	LaunchMediaManager *media,
	gpointer            user_data
){
	Events *events = user_data;

	(void)media;
	launch_control_server_emit_event(events->server, "media", "libraries-changed", NULL);
}

static void
on_media_continue_changed(
	LaunchMediaManager *media,
	gpointer            user_data
){
	Events *events = user_data;

	(void)media;
	launch_control_server_emit_event(events->server, "media", "continue-changed", NULL);
}

static void
on_config_changed(
	LaunchConfig *config,
	const gchar  *key,
	gpointer      user_data
){
	Events *events = user_data;
	JsonObject *object = json_object_new();
	g_autofree gchar *value = launch_config_get_value_text(config, key);

	json_object_set_string_member(object, "key", key);
	json_object_set_string_member(object, "value", value);
	launch_control_server_emit_event(events->server, "config", "changed",
	                                 json_node_init_object(json_node_alloc(), object));
	json_object_unref(object);
}

gpointer
launch_control_events_connect(
	LaunchControlServer *server
){
	Events *events;
	LaunchLibrary *library;
	GListModel *sessions;

	events = g_new0(Events, 1);
	events->server = server;
	events->handlers = g_ptr_array_new();
	events->watched = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, NULL);
	library = LIBRARY(server);
	watch(events, library, g_signal_connect(library, "item-added", G_CALLBACK(on_item_added), events));
	watch(events, library, g_signal_connect(library, "item-changed", G_CALLBACK(on_item_changed), events));
	watch(events, library, g_signal_connect(library, "item-removed", G_CALLBACK(on_item_removed), events));
	watch(events, library, g_signal_connect(library, "records-changed", G_CALLBACK(on_records_changed), events));
	watch(events, library, g_signal_connect(library, "collections-changed", G_CALLBACK(on_collections_changed), events));
	sessions = launch_service_get_sessions(SERVICE(server));
	watch(events, sessions, g_signal_connect(sessions, "items-changed", G_CALLBACK(on_sessions_changed), events));
	watch(events, CONFIG(server), g_signal_connect(CONFIG(server), "changed", G_CALLBACK(on_config_changed), events));
	watch(events, SERVICE(server), g_signal_connect(SERVICE(server), "metadata-fetched", G_CALLBACK(on_metadata_fetched),
	                                                events));
	if (SAVES(server) != NULL)
	{
		watch(events, SAVES(server), g_signal_connect(SAVES(server), "backed-up", G_CALLBACK(on_saves_event), events));
		watch(events, SAVES(server), g_signal_connect(SAVES(server), "restored", G_CALLBACK(on_saves_restored), events));
	}
	if (MEDIA(server) != NULL)
	{
		LaunchMediaManager *media = MEDIA(server);

		watch(events, media, g_signal_connect(media, "synced", G_CALLBACK(on_media_synced_event), events));
		watch(events, media, g_signal_connect(media, "artwork-fetched", G_CALLBACK(on_media_artwork_event), events));
		watch(events, media, g_signal_connect(media, "progress", G_CALLBACK(on_media_progress), events));
		watch(events, media, g_signal_connect(media, "played", G_CALLBACK(on_media_played_event), events));
		watch(events, media, g_signal_connect(media, "servers-changed", G_CALLBACK(on_media_servers_changed), events));
		watch(events, media, g_signal_connect(media, "continue-changed", G_CALLBACK(on_media_continue_changed), events));
		watch(events, media, g_signal_connect(media, "libraries-changed", G_CALLBACK(on_media_libraries_changed),
		                                      events));
	}
	return events;
}

void
launch_control_events_free(
	gpointer data
){
	Events *events = data;
	GHashTableIter iter;
	gpointer session;
	gpointer handler;
	guint i;

	for (i = 0; i + 1 < events->handlers->len; i += 2)
	{
		GObject *instance = g_ptr_array_index(events->handlers, i);

		g_signal_handler_disconnect(instance, (gulong)GPOINTER_TO_SIZE(g_ptr_array_index(events->handlers, i + 1)));
		g_object_unref(instance);
	}
	g_ptr_array_unref(events->handlers);
	g_hash_table_iter_init(&iter, events->watched);
	while (g_hash_table_iter_next(&iter, &session, &handler))
	{
		g_signal_handler_disconnect(session, (gulong)GPOINTER_TO_SIZE(handler));
		g_object_unref(session);
	}
	g_hash_table_unref(events->watched);
	g_free(events);
}
