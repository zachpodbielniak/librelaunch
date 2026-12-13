/* launch-json.c - JSON views of the library model
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "librelaunch.h"

/* builder shorthands: a NULL string becomes JSON null */
static void
add_str(
	JsonBuilder *b,
	const gchar *key,
	const gchar *value
){
	json_builder_set_member_name(b, key);
	if (value != NULL)
		json_builder_add_string_value(b, value);
	else
		json_builder_add_null_value(b);
}

static void
add_int(
	JsonBuilder *b,
	const gchar *key,
	gint64       value
){
	json_builder_set_member_name(b, key);
	json_builder_add_int_value(b, value);
}

static void
add_bool(
	JsonBuilder *b,
	const gchar *key,
	gboolean     value
){
	json_builder_set_member_name(b, key);
	json_builder_add_boolean_value(b, value);
}

static void
add_strv(
	JsonBuilder         *b,
	const gchar         *key,
	const gchar * const *values
){
	guint i;

	json_builder_set_member_name(b, key);
	json_builder_begin_array(b);
	for (i = 0; values != NULL && values[i] != NULL; i++)
		json_builder_add_string_value(b, values[i]);
	json_builder_end_array(b);
}

/**
 * launch_item_to_json:
 * @item: a #LaunchItem
 *
 * The item as a JSON object: id, title, sort_title, kind, provider,
 * provider_ref, icon, description, favorite, hidden, rating, status,
 * added, updated, last_played, playtime (seconds), launch_count, version
 * and tags.
 *
 * Returns: (transfer full): a new JSON node
 */
JsonNode *
launch_item_to_json(
	LaunchItem *item
){
	g_autoptr(JsonBuilder) b = NULL;

	g_return_val_if_fail(LAUNCH_IS_ITEM(item), NULL);
	b = json_builder_new();
	json_builder_begin_object(b);
	add_str(b, "id", launch_item_get_id(item));
	add_str(b, "title", launch_item_get_title(item));
	add_str(b, "sort_title", launch_item_get_sort_title(item));
	add_str(b, "kind", launch_enum_to_nick(LAUNCH_TYPE_ITEM_KIND, launch_item_get_kind(item)));
	add_str(b, "provider", launch_item_get_provider(item));
	add_str(b, "provider_ref", launch_item_get_provider_ref(item));
	add_str(b, "icon", launch_item_get_icon(item));
	add_str(b, "description", launch_item_get_description(item));
	add_bool(b, "favorite", launch_item_get_favorite(item));
	add_bool(b, "hidden", launch_item_get_hidden(item));
	add_int(b, "rating", launch_item_get_rating(item));
	add_str(b, "status", launch_enum_to_nick(LAUNCH_TYPE_ITEM_STATUS, launch_item_get_status(item)));
	add_int(b, "added", launch_item_get_added(item));
	add_int(b, "updated", launch_item_get_updated(item));
	add_int(b, "last_played", launch_item_get_last_played(item));
	add_int(b, "playtime", launch_item_get_playtime(item));
	add_int(b, "launch_count", launch_item_get_launch_count(item));
	add_int(b, "version", launch_item_get_version(item));
	add_strv(b, "tags", launch_item_get_tags(item));
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

/**
 * launch_profile_to_json:
 * @profile: a #LaunchProfile
 *
 * Returns: (transfer full): the profile as a JSON object
 */
JsonNode *
launch_profile_to_json(
	LaunchProfile *profile
){
	g_autoptr(JsonBuilder) b = NULL;

	g_return_val_if_fail(LAUNCH_IS_PROFILE(profile), NULL);
	b = json_builder_new();
	json_builder_begin_object(b);
	add_str(b, "id", launch_profile_get_id(profile));
	add_str(b, "item_id", launch_profile_get_item_id(profile));
	add_str(b, "name", launch_profile_get_name(profile));
	add_bool(b, "default", launch_profile_get_is_default(profile));
	add_int(b, "position", launch_profile_get_position(profile));
	add_str(b, "command", launch_profile_get_command(profile));
	add_strv(b, "args", launch_profile_get_args(profile));
	add_strv(b, "env", launch_profile_get_env(profile));
	add_strv(b, "wrappers", launch_profile_get_wrappers(profile));
	add_str(b, "working_dir", launch_profile_get_working_dir(profile));
	add_str(b, "runner", launch_profile_get_runner(profile));
	add_str(b, "sandbox", launch_profile_get_sandbox(profile));
	add_str(b, "gpu", launch_profile_get_gpu(profile));
	add_str(b, "pre_launch", launch_profile_get_pre_launch(profile));
	add_str(b, "post_exit", launch_profile_get_post_exit(profile));
	add_str(b, "via_item", launch_profile_get_via_item(profile));
	add_int(b, "version", launch_profile_get_version(profile));
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

/**
 * launch_session_to_json:
 * @session: a live #LaunchSession
 *
 * Returns: (transfer full): the session as a JSON object (id, item_id,
 *   title, profile_id, pid, scope, log_path, started, ended, state,
 *   exit_status, elapsed)
 */
JsonNode *
launch_session_to_json(
	LaunchSession *session
){
	g_autoptr(JsonBuilder) b = NULL;
	LaunchItem *item;

	g_return_val_if_fail(LAUNCH_IS_SESSION(session), NULL);
	item = launch_session_get_item(session);
	b = json_builder_new();
	json_builder_begin_object(b);
	add_int(b, "id", launch_session_get_id(session));
	add_str(b, "item_id", item != NULL ? launch_item_get_id(item) : NULL);
	add_str(b, "title", item != NULL ? launch_item_get_title(item) : NULL);
	add_str(b, "profile_id", launch_session_get_profile_id(session));
	add_int(b, "pid", launch_session_get_pid(session));
	add_str(b, "scope", launch_session_get_scope(session));
	add_str(b, "log_path", launch_session_get_log_path(session));
	add_int(b, "started", launch_session_get_started(session));
	add_int(b, "ended", launch_session_get_ended(session));
	add_str(b, "state", launch_enum_to_nick(LAUNCH_TYPE_SESSION_STATE, launch_session_get_state(session)));
	add_int(b, "exit_status", launch_session_get_exit_status(session));
	add_int(b, "elapsed", launch_session_get_elapsed(session));
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

/**
 * launch_session_record_to_json:
 * @record: a stored session
 *
 * Returns: (transfer full): the record as a JSON object
 */
JsonNode *
launch_session_record_to_json(
	const LaunchSessionRecord *record
){
	g_autoptr(JsonBuilder) b = NULL;

	g_return_val_if_fail(record != NULL, NULL);
	b = json_builder_new();
	json_builder_begin_object(b);
	add_int(b, "id", record->id);
	add_str(b, "item_id", record->item_id);
	add_str(b, "profile_id", record->profile_id);
	add_int(b, "started", record->started);
	add_int(b, "ended", record->ended);
	add_int(b, "exit_status", record->exit_status);
	add_str(b, "scope", record->scope);
	add_str(b, "log_path", record->log_path);
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

/**
 * launch_note_to_json:
 * @note: a note
 *
 * Returns: (transfer full): the note as a JSON object
 */
JsonNode *
launch_note_to_json(
	const LaunchNote *note
){
	g_autoptr(JsonBuilder) b = NULL;

	g_return_val_if_fail(note != NULL, NULL);
	b = json_builder_new();
	json_builder_begin_object(b);
	add_int(b, "id", note->id);
	add_str(b, "item_id", note->item_id);
	add_str(b, "text", note->text);
	add_int(b, "created", note->created);
	add_int(b, "updated", note->updated);
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

/**
 * launch_link_to_json:
 * @link: a link
 *
 * Returns: (transfer full): the link as a JSON object
 */
JsonNode *
launch_link_to_json(
	const LaunchLink *link
){
	g_autoptr(JsonBuilder) b = NULL;

	g_return_val_if_fail(link != NULL, NULL);
	b = json_builder_new();
	json_builder_begin_object(b);
	add_int(b, "id", link->id);
	add_str(b, "item_id", link->item_id);
	add_str(b, "url", link->url);
	add_str(b, "label", link->label);
	add_str(b, "kind", link->kind);
	add_int(b, "position", link->position);
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

/**
 * launch_metadata_entry_to_json:
 * @entry: a metadata entry
 *
 * Returns: (transfer full): the entry as a JSON object
 */
JsonNode *
launch_metadata_entry_to_json(
	const LaunchMetadataEntry *entry
){
	g_autoptr(JsonBuilder) b = NULL;

	g_return_val_if_fail(entry != NULL, NULL);
	b = json_builder_new();
	json_builder_begin_object(b);
	add_str(b, "key", entry->key);
	add_str(b, "value", entry->value);
	add_str(b, "source", entry->source);
	add_int(b, "updated", entry->updated);
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

/**
 * launch_collection_to_json:
 * @collection: a #LaunchCollection
 *
 * Returns: (transfer full): the collection as a JSON object; smart
 *   collections carry their LQL query
 */
JsonNode *
launch_collection_to_json(
	LaunchCollection *collection
){
	g_autoptr(JsonBuilder) b = NULL;

	g_return_val_if_fail(LAUNCH_IS_COLLECTION(collection), NULL);
	b = json_builder_new();
	json_builder_begin_object(b);
	add_str(b, "id", launch_collection_get_id(collection));
	add_str(b, "name", launch_collection_get_name(collection));
	add_str(b, "description", launch_collection_get_description(collection));
	add_str(b, "icon", launch_collection_get_icon(collection));
	add_bool(b, "smart", launch_collection_is_smart(collection));
	add_str(b, "query", launch_collection_get_query(collection));
	add_int(b, "position", launch_collection_get_position(collection));
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

/**
 * launch_media_server_to_json:
 * @server: a media server
 *
 * The server without its token (which never leaves the secret store).
 *
 * Returns: (transfer full): the server as a JSON object
 */
JsonNode *
launch_media_server_to_json(
	const LaunchMediaServer *server
){
	g_autoptr(JsonBuilder) b = NULL;

	g_return_val_if_fail(server != NULL, NULL);
	b = json_builder_new();
	json_builder_begin_object(b);
	add_str(b, "id", server->id);
	add_str(b, "backend", server->backend);
	add_str(b, "name", server->name);
	add_str(b, "url", server->url);
	add_str(b, "user", server->user_name);
	add_str(b, "user_id", server->user_id);
	add_str(b, "machine_id", server->machine_id);
	add_bool(b, "verify_tls", server->verify_tls);
	add_bool(b, "enabled", server->enabled);
	add_int(b, "last_sync", server->last_sync);
	add_int(b, "added", server->added);
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

/**
 * launch_media_library_to_json:
 * @library: a media server's library
 *
 * Returns: (transfer full): the library as a JSON object
 *   ({server, id, name, kind, in_all_items, items, position})
 */
JsonNode *
launch_media_library_to_json(
	const LaunchMediaLibrary *library
){
	g_autoptr(JsonBuilder) b = NULL;

	g_return_val_if_fail(library != NULL, NULL);
	b = json_builder_new();
	json_builder_begin_object(b);
	add_str(b, "server", library->server_id);
	add_str(b, "id", library->id);
	add_str(b, "name", library->name);
	add_str(b, "kind", launch_enum_to_nick(LAUNCH_TYPE_MEDIA_LIBRARY_KIND, library->kind));
	add_bool(b, "in_all_items", library->in_all_items);
	add_int(b, "items", library->items);
	add_int(b, "position", library->position);
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

/* one entry: {item|week, title?, seconds, hours, sessions} */
static void
add_stats_entries(
	JsonBuilder   *b,
	const gchar   *member,
	GPtrArray     *entries,
	LaunchLibrary *library,
	guint          top
){
	guint i;

	json_builder_set_member_name(b, member);
	json_builder_begin_array(b);
	for (i = 0; entries != NULL && i < entries->len && (top == 0 || i < top); i++)
	{
		LaunchStatsEntry *entry = g_ptr_array_index(entries, i);

		json_builder_begin_object(b);
		if (library != NULL)
		{
			LaunchItem *item = launch_library_get_item_by_id(library, entry->key);

			add_str(b, "item", entry->key);
			add_str(b, "title", item != NULL ? launch_item_get_title(item) : "");
		}
		else
			add_str(b, "week", entry->key);
		add_int(b, "seconds", entry->seconds);
		json_builder_set_member_name(b, "hours");
		json_builder_add_double_value(b, (gdouble)entry->seconds / 3600.0);
		add_int(b, "sessions", entry->sessions);
		json_builder_end_object(b);
	}
	json_builder_end_array(b);
}

/**
 * launch_stats_to_json:
 * @stats: statistics from launch_library_get_stats()
 * @library: the library, to name the items
 * @top: how many items to list; 0 for all
 *
 * Returns: (transfer full): {since, until, seconds, hours, sessions,
 *   days, items: [{item, title, seconds, hours, sessions}], weeks:
 *   [{week, seconds, hours, sessions}]}
 */
JsonNode *
launch_stats_to_json(
	const LaunchStats *stats,
	LaunchLibrary     *library,
	guint              top
){
	g_autoptr(JsonBuilder) b = NULL;

	g_return_val_if_fail(stats != NULL, NULL);
	g_return_val_if_fail(LAUNCH_IS_LIBRARY(library), NULL);
	b = json_builder_new();
	json_builder_begin_object(b);
	add_int(b, "since", stats->since);
	add_int(b, "until", stats->until);
	add_int(b, "seconds", stats->seconds);
	json_builder_set_member_name(b, "hours");
	json_builder_add_double_value(b, (gdouble)stats->seconds / 3600.0);
	add_int(b, "sessions", stats->sessions);
	add_int(b, "days", stats->days);
	add_stats_entries(b, "items", stats->items, library, top);
	add_stats_entries(b, "weeks", stats->weeks, NULL, 0);
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

/**
 * launch_media_entry_to_json:
 * @entry: a movie, show, season, episode, album or track
 *
 * Returns: (transfer full): the entry as a JSON object (times in
 *   milliseconds, dates in Unix seconds)
 */
JsonNode *
launch_media_entry_to_json(
	const LaunchMediaEntry *entry
){
	g_autoptr(JsonBuilder) b = NULL;
	g_autofree gchar *label = NULL;

	g_return_val_if_fail(entry != NULL, NULL);
	label = launch_media_entry_get_label(entry);
	b = json_builder_new();
	json_builder_begin_object(b);
	add_str(b, "server", entry->server_id);
	add_str(b, "ref", entry->ref);
	add_str(b, "kind", launch_enum_to_nick(LAUNCH_TYPE_MEDIA_ENTRY_KIND, entry->kind));
	add_str(b, "title", entry->title);
	add_str(b, "label", label);
	add_str(b, "series", entry->series_title);
	add_str(b, "series_ref", entry->series_ref);
	add_str(b, "parent_ref", entry->parent_ref);
	add_int(b, "index", entry->index);
	add_int(b, "parent_index", entry->parent_index);
	add_int(b, "year", entry->year);
	add_int(b, "duration", entry->duration);
	add_int(b, "position", entry->position);
	add_bool(b, "played", entry->played);
	add_int(b, "play_count", entry->play_count);
	add_int(b, "last_played", entry->last_played);
	add_int(b, "unplayed", entry->unplayed);
	add_str(b, "image", entry->image);
	json_builder_end_object(b);
	return json_builder_get_root(b);
}
