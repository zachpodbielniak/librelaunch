/* launch-query.c - LQL over the library: smart collections and `query`
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Each query gets a fresh LQL environment whose source commands serve
 * snapshots of the library: `items`, `sessions`, `tags`, `collections`.
 * liblql is a private dependency: nothing of it appears in the public
 * API; results are a #LaunchQueryResult.
 */

#include <json-glib/json-glib.h>
#include <lql.h>
#include "librelaunch.h"

struct _LaunchQueryResult
{
	GObject   parent_instance;

	LqlTable *table;
};

G_DEFINE_FINAL_TYPE(LaunchQueryResult, launch_query_result, G_TYPE_OBJECT)

static void
launch_query_result_finalize(
	GObject *object
){
	g_clear_pointer(&LAUNCH_QUERY_RESULT(object)->table, lql_table_unref);
	G_OBJECT_CLASS(launch_query_result_parent_class)->finalize(object);
}

static void
launch_query_result_class_init(
	LaunchQueryResultClass *klass
){
	G_OBJECT_CLASS(klass)->finalize = launch_query_result_finalize;
}

static void
launch_query_result_init(
	LaunchQueryResult *self
){
	(void)self;
}

/* -- the sources ---------------------------------------------------------- */

/* Unix seconds as an LQL timestamp (microseconds); 0 is "never": NULL */
static LqlValue *
timestamp_or_null(
	gint64 seconds
){
	return seconds > 0 ? lql_value_new_timestamp(seconds * G_USEC_PER_SEC) : lql_value_new_null();
}

static LqlValue *
string_array(
	const gchar * const *strings
){
	g_autoptr(GPtrArray) items = NULL;
	guint i;

	items = g_ptr_array_new_with_free_func((GDestroyNotify)lql_value_unref);
	for (i = 0; strings != NULL && strings[i] != NULL; i++)
		g_ptr_array_add(items, lql_value_new_string(strings[i]));
	return lql_value_new_array(items);
}

/*
 * items_table:
 *
 * One row per item.  Columns are part of the query language users write
 * smart collections in: never rename one.
 */
/* metadata keys shown as item columns */
static const struct { const gchar *column; const gchar *key; } compat_columns[] = {
	{ "protondb", "protondb_tier" },
	{ "deck", "deck_compat" },
	{ "steamos", "steamos_compat" },
	{ "machine", "machine_compat" },
	{ "frame", "frame_compat" },
};

static LqlTable *
items_table(
	LaunchLibrary *library
){
	g_autoptr(GPtrArray) backups = NULL;
	GHashTable *compat[G_N_ELEMENTS(compat_columns)];
	GHashTable *backup_counts;
	GHashTable *backup_latest;
	g_autoptr(GHashTable) media_server = NULL;
	g_autoptr(GHashTable) media_library = NULL;
	g_autoptr(GHashTable) media_played = NULL;
	g_autoptr(GHashTable) media_position = NULL;
	g_autoptr(GHashTable) media_duration = NULL;
	g_autoptr(GHashTable) years = NULL;
	LqlTable *table;
	guint n;
	guint i;
	guint c;

	table = lql_table_new();
	lql_table_add_column(table, "id", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "title", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "sort_title", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "kind", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "provider", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "provider_ref", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "description", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "favorite", LQL_VALUE_TYPE_BOOLEAN);
	lql_table_add_column(table, "hidden", LQL_VALUE_TYPE_BOOLEAN);
	lql_table_add_column(table, "rating", LQL_VALUE_TYPE_INT);
	lql_table_add_column(table, "status", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "tags", LQL_VALUE_TYPE_ARRAY);
	lql_table_add_column(table, "added", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "updated", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "last_played", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "playtime", LQL_VALUE_TYPE_INT);
	lql_table_add_column(table, "playtime_h", LQL_VALUE_TYPE_DOUBLE);
	lql_table_add_column(table, "launch_count", LQL_VALUE_TYPE_INT);
	/* compatibility (the protondb and steam-compat metadata sources) */
	for (c = 0; c < G_N_ELEMENTS(compat_columns); c++)
	{
		lql_table_add_column(table, compat_columns[c].column, LQL_VALUE_TYPE_STRING);
		compat[c] = launch_library_get_metadata_column(library, compat_columns[c].key);
	}
	lql_table_add_column(table, "backups", LQL_VALUE_TYPE_INT);
	lql_table_add_column(table, "last_backup", LQL_VALUE_TYPE_TIMESTAMP);
	/* media servers: which one, watched, where it was left, how long */
	lql_table_add_column(table, "server", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "watched", LQL_VALUE_TYPE_BOOLEAN);
	lql_table_add_column(table, "position", LQL_VALUE_TYPE_INT);
	lql_table_add_column(table, "duration", LQL_VALUE_TYPE_INT);
	lql_table_add_column(table, "year", LQL_VALUE_TYPE_INT);
	lql_table_add_column(table, "library", LQL_VALUE_TYPE_STRING);
	media_server = launch_library_get_metadata_column(library, "server");
	media_library = launch_library_get_metadata_column(library, "media_library_name");
	media_played = launch_library_get_metadata_column(library, "media_played");
	media_position = launch_library_get_metadata_column(library, "media_position");
	media_duration = launch_library_get_metadata_column(library, "media_duration");
	years = launch_library_get_metadata_column(library, "year");
	backups = launch_library_list_save_backups(library, NULL);
	backup_counts = g_hash_table_new(g_str_hash, g_str_equal);
	backup_latest = g_hash_table_new(g_str_hash, g_str_equal);
	for (i = 0; i < backups->len; i++)
	{
		LaunchSaveBackup *b = g_ptr_array_index(backups, i);

		g_hash_table_insert(backup_counts, b->item_id,
		                    GUINT_TO_POINTER(GPOINTER_TO_UINT(g_hash_table_lookup(backup_counts, b->item_id)) + 1));
		/* newest first: the first seen is the latest */
		if (!g_hash_table_contains(backup_latest, b->item_id))
			g_hash_table_insert(backup_latest, b->item_id, b);
	}

	n = g_list_model_get_n_items(G_LIST_MODEL(library));
	for (i = 0; i < n; i++)
	{
		g_autoptr(LaunchItem) item = g_list_model_get_item(G_LIST_MODEL(library), i);
		LqlRecord *row = lql_record_new();

		lql_record_take(row, "id", lql_value_new_string(launch_item_get_id(item)));
		lql_record_take(row, "title", lql_value_new_string(launch_item_get_title(item)));
		lql_record_take(row, "sort_title", lql_value_new_string(launch_item_get_sort_title(item)));
		lql_record_take(row, "kind",
		                lql_value_new_string(launch_enum_to_nick(LAUNCH_TYPE_ITEM_KIND, launch_item_get_kind(item))));
		lql_record_take(row, "provider", lql_value_new_string(launch_item_get_provider(item)));
		lql_record_take(row, "provider_ref", lql_value_new_string(launch_item_get_provider_ref(item)));
		lql_record_take(row, "description", lql_value_new_string(launch_item_get_description(item)));
		lql_record_take(row, "favorite", lql_value_new_boolean(launch_item_get_favorite(item)));
		lql_record_take(row, "hidden", lql_value_new_boolean(launch_item_get_hidden(item)));
		lql_record_take(row, "rating", lql_value_new_int(launch_item_get_rating(item)));
		lql_record_take(row, "status",
		                lql_value_new_string(launch_enum_to_nick(LAUNCH_TYPE_ITEM_STATUS, launch_item_get_status(item))));
		lql_record_take(row, "tags", string_array(launch_item_get_tags(item)));
		lql_record_take(row, "added", timestamp_or_null(launch_item_get_added(item)));
		lql_record_take(row, "updated", timestamp_or_null(launch_item_get_updated(item)));
		lql_record_take(row, "last_played", timestamp_or_null(launch_item_get_last_played(item)));
		lql_record_take(row, "playtime", lql_value_new_int(launch_item_get_playtime(item)));
		lql_record_take(row, "playtime_h", lql_value_new_double((gdouble)launch_item_get_playtime(item) / 3600.0));
		lql_record_take(row, "launch_count", lql_value_new_int(launch_item_get_launch_count(item)));
		for (c = 0; c < G_N_ELEMENTS(compat_columns); c++)
		{
			const gchar *value = g_hash_table_lookup(compat[c], launch_item_get_id(item));

			lql_record_take(row, compat_columns[c].column, value != NULL ? lql_value_new_string(value)
			                                                             : lql_value_new_null());
		}
		{
			LaunchSaveBackup *latest = g_hash_table_lookup(backup_latest, launch_item_get_id(item));

			lql_record_take(row, "backups",
			                lql_value_new_int(GPOINTER_TO_UINT(g_hash_table_lookup(backup_counts, launch_item_get_id(item)))));
			lql_record_take(row, "last_backup", latest != NULL ? timestamp_or_null(latest->created) : lql_value_new_null());
		}
		{
			const gchar *id = launch_item_get_id(item);
			const gchar *server = g_hash_table_lookup(media_server, id);
			const gchar *played = g_hash_table_lookup(media_played, id);
			const gchar *position = g_hash_table_lookup(media_position, id);
			const gchar *duration = g_hash_table_lookup(media_duration, id);
			const gchar *year = g_hash_table_lookup(years, id);

			/* positions are stored in milliseconds; columns are seconds */
			lql_record_take(row, "server", server != NULL ? lql_value_new_string(server) : lql_value_new_null());
			lql_record_take(row, "watched", played != NULL ? lql_value_new_boolean(g_strcmp0(played, "true") == 0)
			                                               : lql_value_new_null());
			lql_record_take(row, "position", position != NULL
			                                 ? lql_value_new_int(g_ascii_strtoll(position, NULL, 10) / 1000)
			                                 : lql_value_new_null());
			lql_record_take(row, "duration", duration != NULL
			                                 ? lql_value_new_int(g_ascii_strtoll(duration, NULL, 10) / 1000)
			                                 : lql_value_new_null());
			lql_record_take(row, "year", year != NULL && g_ascii_strtoll(year, NULL, 10) > 0
			                             ? lql_value_new_int(g_ascii_strtoll(year, NULL, 10)) : lql_value_new_null());
			/* the server library it came from ("Movies", "Music") */
			lql_record_take(row, "library", g_hash_table_lookup(media_library, id) != NULL
			                                ? lql_value_new_string(g_hash_table_lookup(media_library, id))
			                                : lql_value_new_null());
		}
		lql_table_take_row(table, row);
	}
	for (c = 0; c < G_N_ELEMENTS(compat_columns); c++)
		g_hash_table_unref(compat[c]);
	g_hash_table_unref(backup_counts);
	g_hash_table_unref(backup_latest);
	return table;
}

/* one row per media server (never its token) */
static LqlTable *
media_servers_table(
	LaunchLibrary *library
){
	g_autoptr(GPtrArray) servers = launch_library_list_media_servers(library, NULL);
	g_autoptr(GHashTable) counts = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	LqlTable *table = lql_table_new();
	guint n;
	guint i;

	lql_table_add_column(table, "id", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "backend", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "name", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "url", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "user", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "enabled", LQL_VALUE_TYPE_BOOLEAN);
	lql_table_add_column(table, "verify_tls", LQL_VALUE_TYPE_BOOLEAN);
	lql_table_add_column(table, "last_sync", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "items", LQL_VALUE_TYPE_INT);

	/* items per server, by the server id that starts their reference */
	n = g_list_model_get_n_items(G_LIST_MODEL(library));
	for (i = 0; i < n; i++)
	{
		g_autoptr(LaunchItem) item = g_list_model_get_item(G_LIST_MODEL(library), i);
		g_autofree gchar *server_id = NULL;

		guint count;

		if (!launch_media_parse_ref(launch_item_get_provider_ref(item), &server_id, NULL))
			continue;
		count = GPOINTER_TO_UINT(g_hash_table_lookup(counts, server_id)) + 1;
		g_hash_table_replace(counts, g_steal_pointer(&server_id), GUINT_TO_POINTER(count));
	}
	for (i = 0; i < servers->len; i++)
	{
		LaunchMediaServer *server = g_ptr_array_index(servers, i);
		LqlRecord *row = lql_record_new();

		lql_record_take(row, "id", lql_value_new_string(server->id));
		lql_record_take(row, "backend", lql_value_new_string(server->backend));
		lql_record_take(row, "name", lql_value_new_string(server->name));
		lql_record_take(row, "url", lql_value_new_string(server->url));
		lql_record_take(row, "user", server->user_name != NULL && *server->user_name != '\0'
		                             ? lql_value_new_string(server->user_name) : lql_value_new_null());
		lql_record_take(row, "enabled", lql_value_new_boolean(server->enabled));
		lql_record_take(row, "verify_tls", lql_value_new_boolean(server->verify_tls));
		lql_record_take(row, "last_sync", timestamp_or_null(server->last_sync));
		lql_record_take(row, "items", lql_value_new_int(GPOINTER_TO_UINT(g_hash_table_lookup(counts, server->id))));
		lql_table_take_row(table, row);
	}
	return table;
}

/* one row per media-server library (Jellyfin view, Plex section) */
static LqlTable *
media_libraries_table(
	LaunchLibrary *library
){
	g_autoptr(GPtrArray) libraries = launch_library_list_media_libraries(library, NULL);
	g_autoptr(GPtrArray) servers = launch_library_list_media_servers(library, NULL);
	g_autoptr(GHashTable) item_library = launch_library_get_metadata_column(library, "media_library");
	g_autoptr(GHashTable) counts = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	GHashTableIter iter;
	gpointer item_id;
	gpointer library_id;
	LqlTable *table = lql_table_new();
	guint i;

	lql_table_add_column(table, "server", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "server_id", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "id", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "name", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "kind", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "in_all_items", LQL_VALUE_TYPE_BOOLEAN);
	lql_table_add_column(table, "items", LQL_VALUE_TYPE_INT);

	/* items per "server\x1flibrary" */
	g_hash_table_iter_init(&iter, item_library);
	while (g_hash_table_iter_next(&iter, &item_id, &library_id))
	{
		LaunchItem *item = launch_library_get_item_by_id(library, item_id);
		g_autofree gchar *server_id = NULL;
		gchar *key;

		if (item == NULL || !launch_media_parse_ref(launch_item_get_provider_ref(item), &server_id, NULL))
			continue;
		key = g_strconcat(server_id, "\x1f", (const gchar *)library_id, NULL);
		g_hash_table_replace(counts, key, GUINT_TO_POINTER(GPOINTER_TO_UINT(g_hash_table_lookup(counts, key)) + 1));
	}
	for (i = 0; i < libraries->len; i++)
	{
		LaunchMediaLibrary *one = g_ptr_array_index(libraries, i);
		g_autofree gchar *key = g_strconcat(one->server_id, "\x1f", one->id, NULL);
		const gchar *server_name = one->server_id;
		LqlRecord *row = lql_record_new();
		guint s;

		for (s = 0; s < servers->len; s++)
		{
			LaunchMediaServer *server = g_ptr_array_index(servers, s);

			if (g_strcmp0(server->id, one->server_id) == 0)
				server_name = server->name;
		}
		lql_record_take(row, "server", lql_value_new_string(server_name));
		lql_record_take(row, "server_id", lql_value_new_string(one->server_id));
		lql_record_take(row, "id", lql_value_new_string(one->id));
		lql_record_take(row, "name", lql_value_new_string(one->name));
		lql_record_take(row, "kind", lql_value_new_string(launch_enum_to_nick(LAUNCH_TYPE_MEDIA_LIBRARY_KIND,
		                                                                      one->kind)));
		lql_record_take(row, "in_all_items", lql_value_new_boolean(one->in_all_items));
		lql_record_take(row, "items", lql_value_new_int(GPOINTER_TO_UINT(g_hash_table_lookup(counts, key))));
		lql_table_take_row(table, row);
	}
	return table;
}

/* one row per save backup, newest first */
static LqlTable *
backups_table(
	LaunchLibrary *library
){
	g_autoptr(GPtrArray) backups = launch_library_list_save_backups(library, NULL);
	LqlTable *table = lql_table_new();
	guint i;

	lql_table_add_column(table, "id", LQL_VALUE_TYPE_INT);
	lql_table_add_column(table, "item_id", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "title", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "created", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "size", LQL_VALUE_TYPE_INT);
	lql_table_add_column(table, "files", LQL_VALUE_TYPE_INT);
	lql_table_add_column(table, "format", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "reason", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "path", LQL_VALUE_TYPE_STRING);
	for (i = 0; i < backups->len; i++)
	{
		LaunchSaveBackup *b = g_ptr_array_index(backups, i);
		LaunchItem *item = launch_library_get_item_by_id(library, b->item_id);
		LqlRecord *row = lql_record_new();

		lql_record_take(row, "id", lql_value_new_int(b->id));
		lql_record_take(row, "item_id", lql_value_new_string(b->item_id));
		lql_record_take(row, "title", lql_value_new_string(item != NULL ? launch_item_get_title(item) : ""));
		lql_record_take(row, "created", timestamp_or_null(b->created));
		lql_record_take(row, "size", lql_value_new_int(b->size));
		lql_record_take(row, "files", lql_value_new_int(b->files));
		lql_record_take(row, "format", lql_value_new_string(b->format));
		lql_record_take(row, "reason", lql_value_new_string(b->reason));
		lql_record_take(row, "path", lql_value_new_string(b->path));
		lql_table_take_row(table, row);
	}
	return table;
}

/* one row per recorded session, newest first */
static LqlTable *
sessions_table(
	LaunchLibrary *library
){
	g_autoptr(GPtrArray) sessions = NULL;
	LqlTable *table;
	guint i;

	table = lql_table_new();
	lql_table_add_column(table, "id", LQL_VALUE_TYPE_INT);
	lql_table_add_column(table, "item_id", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "title", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "profile_id", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "started", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "ended", LQL_VALUE_TYPE_TIMESTAMP);
	lql_table_add_column(table, "duration", LQL_VALUE_TYPE_INT);
	lql_table_add_column(table, "exit_status", LQL_VALUE_TYPE_INT);
	lql_table_add_column(table, "scope", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "log", LQL_VALUE_TYPE_STRING);

	sessions = launch_library_list_sessions(library, NULL, 0);
	for (i = 0; i < sessions->len; i++)
	{
		LaunchSessionRecord *record = g_ptr_array_index(sessions, i);
		LaunchItem *item = launch_library_get_item_by_id(library, record->item_id);
		LqlRecord *row = lql_record_new();

		lql_record_take(row, "id", lql_value_new_int(record->id));
		lql_record_take(row, "item_id", lql_value_new_string(record->item_id));
		lql_record_take(row, "title", lql_value_new_string(item != NULL ? launch_item_get_title(item) : ""));
		lql_record_take(row, "profile_id", lql_value_new_string(record->profile_id));
		lql_record_take(row, "started", timestamp_or_null(record->started));
		lql_record_take(row, "ended", timestamp_or_null(record->ended));
		lql_record_take(row, "duration", record->ended > 0 ? lql_value_new_int(record->ended - record->started)
		                                                     : lql_value_new_null());
		lql_record_take(row, "exit_status", record->ended > 0 ? lql_value_new_int(record->exit_status)
		                                                        : lql_value_new_null());
		lql_record_take(row, "scope", record->scope != NULL ? lql_value_new_string(record->scope) : lql_value_new_null());
		lql_record_take(row, "log", record->log_path != NULL ? lql_value_new_string(record->log_path)
		                                                     : lql_value_new_null());
		lql_table_take_row(table, row);
	}
	return table;
}

/* one row per tag with its item count */
static LqlTable *
tags_table(
	LaunchLibrary *library
){
	g_auto(GStrv) tags = NULL;
	LqlTable *table;
	guint n;
	guint i;
	guint j;

	table = lql_table_new();
	lql_table_add_column(table, "name", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "items", LQL_VALUE_TYPE_INT);
	tags = launch_library_list_tags(library);
	n = g_list_model_get_n_items(G_LIST_MODEL(library));
	for (i = 0; tags[i] != NULL; i++)
	{
		LqlRecord *row = lql_record_new();
		gint64 count = 0;

		for (j = 0; j < n; j++)
		{
			g_autoptr(LaunchItem) item = g_list_model_get_item(G_LIST_MODEL(library), j);

			if (launch_item_has_tag(item, tags[i]))
				count++;
		}
		lql_record_take(row, "name", lql_value_new_string(tags[i]));
		lql_record_take(row, "items", lql_value_new_int(count));
		lql_table_take_row(table, row);
	}
	return table;
}

/* one row per collection */
static LqlTable *
collections_table(
	LaunchLibrary *library
){
	GListModel *collections;
	LqlTable *table;
	guint i;

	table = lql_table_new();
	lql_table_add_column(table, "id", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "name", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "description", LQL_VALUE_TYPE_STRING);
	lql_table_add_column(table, "smart", LQL_VALUE_TYPE_BOOLEAN);
	lql_table_add_column(table, "query", LQL_VALUE_TYPE_STRING);
	collections = launch_library_get_collections(library);
	for (i = 0; i < g_list_model_get_n_items(collections); i++)
	{
		g_autoptr(LaunchCollection) collection = g_list_model_get_item(collections, i);
		LqlRecord *row = lql_record_new();

		lql_record_take(row, "id", lql_value_new_string(launch_collection_get_id(collection)));
		lql_record_take(row, "name", lql_value_new_string(launch_collection_get_name(collection)));
		lql_record_take(row, "description", lql_value_new_string(launch_collection_get_description(collection)));
		lql_record_take(row, "smart", lql_value_new_boolean(launch_collection_is_smart(collection)));
		lql_record_take(row, "query", lql_value_new_string(launch_collection_get_query(collection)));
		lql_table_take_row(table, row);
	}
	return table;
}

/* registers one snapshot table as a source command */
static gboolean
register_table(
	LqlEnvironment  *env,
	const gchar     *name,
	LqlTable        *table,
	GError         **error
){
	g_autoptr(LqlMemorySource) source = NULL;
	gboolean ok;

	source = lql_memory_source_new(name, table);
	ok = lql_environment_register_source_command(env, name, LQL_SOURCE(source), error);
	lql_table_unref(table);
	return ok;
}

/**
 * launch_query_list_sources:
 *
 * Returns: (transfer full) (array zero-terminated=1): the source commands
 *   queries can start with: "items", "sessions", "tags", "collections", "backups",
 *   "media_servers", "media_libraries"
 */
gchar **
launch_query_list_sources(
	void
){
	const gchar *names[] = { "items", "sessions", "tags", "collections", "backups", "media_servers", "media_libraries",
	                         NULL };

	return g_strdupv((gchar **)names);
}

/**
 * launch_query_run:
 * @library: the library to query
 * @text: an LQL query (`items | filter favorite | sort last_played DESC`)
 * @error: return location for a #GError
 *
 * Runs @text against snapshots of the library.  The sources are `items`,
 * `sessions`, `tags`, `collections`, `backups` and `media_servers` (see
 * docs/library/lql.org for their columns); everything else is standard LQL.
 *
 * Returns: (transfer full) (nullable): the result
 */
LaunchQueryResult *
launch_query_run(
	LaunchLibrary  *library,
	const gchar    *text,
	GError        **error
){
	g_autoptr(LqlEnvironment) env = NULL;
	g_autoptr(GError) local = NULL;
	LaunchQueryResult *result;
	LqlTable *table;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(library), NULL);

	if (text == NULL || *text == '\0')
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "empty query");
		return NULL;
	}
	env = lql_environment_new();
	if (!register_table(env, "items", items_table(library), &local) ||
	    !register_table(env, "sessions", sessions_table(library), &local) ||
	    !register_table(env, "tags", tags_table(library), &local) ||
	    !register_table(env, "collections", collections_table(library), &local) ||
	    !register_table(env, "backups", backups_table(library), &local) ||
	    !register_table(env, "media_servers", media_servers_table(library), &local) ||
	    !register_table(env, "media_libraries", media_libraries_table(library), &local))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_FAILED, "cannot set up the query sources: %s", local->message);
		return NULL;
	}
	table = lql_environment_run_sync(env, text, NULL, NULL, &local);
	if (table == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "%s", local != NULL ? local->message : "query failed");
		return NULL;
	}
	result = g_object_new(LAUNCH_TYPE_QUERY_RESULT, NULL);
	result->table = table;
	return result;
}

/**
 * launch_query_items:
 * @library: the library to query
 * @text: an LQL query whose rows have an `id` column of item ids
 * @error: return location for a #GError
 *
 * Runs @text and maps its rows back to items, in the query's order: how
 * a smart collection gets its contents.  A query without an `id` column
 * is %LAUNCH_ERROR_INVALID.
 *
 * Returns: (transfer full) (nullable): a #GListModel of the canonical
 *   #LaunchItem objects
 */
GListModel *
launch_query_items(
	LaunchLibrary  *library,
	const gchar    *text,
	GError        **error
){
	g_autoptr(LaunchQueryResult) result = NULL;
	GListStore *store;
	gint column;
	guint i;

	result = launch_query_run(library, text, error);
	if (result == NULL)
		return NULL;
	column = launch_query_result_find_column(result, "id");
	if (column < 0)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "the query has no id column to find items by");
		return NULL;
	}
	store = g_list_store_new(LAUNCH_TYPE_ITEM);
	for (i = 0; i < launch_query_result_get_n_rows(result); i++)
	{
		g_autofree gchar *id = launch_query_result_get_text(result, i, (guint)column);
		LaunchItem *item = launch_library_get_item_by_id(library, id);

		if (item != NULL)
			g_list_store_append(store, item);
	}
	return G_LIST_MODEL(store);
}

/**
 * launch_query_result_get_n_columns:
 * @self: a #LaunchQueryResult
 *
 * Returns: the number of columns
 */
guint
launch_query_result_get_n_columns(
	LaunchQueryResult *self
){
	g_return_val_if_fail(LAUNCH_IS_QUERY_RESULT(self), 0);
	return lql_table_get_n_columns(self->table);
}

/**
 * launch_query_result_get_column_name:
 * @self: a #LaunchQueryResult
 * @column: a column index
 *
 * Returns: (transfer none) (nullable): the column's name
 */
const gchar *
launch_query_result_get_column_name(
	LaunchQueryResult *self,
	guint              column
){
	g_return_val_if_fail(LAUNCH_IS_QUERY_RESULT(self), NULL);
	if (column >= lql_table_get_n_columns(self->table))
		return NULL;
	return lql_column_get_name(lql_table_get_column(self->table, column));
}

/**
 * launch_query_result_find_column:
 * @self: a #LaunchQueryResult
 * @name: a column name
 *
 * Returns: the column's index, or -1
 */
gint
launch_query_result_find_column(
	LaunchQueryResult *self,
	const gchar       *name
){
	guint i;

	g_return_val_if_fail(LAUNCH_IS_QUERY_RESULT(self), -1);
	for (i = 0; i < lql_table_get_n_columns(self->table); i++)
	{
		if (g_strcmp0(lql_column_get_name(lql_table_get_column(self->table, i)), name) == 0)
			return (gint)i;
	}
	return -1;
}

/**
 * launch_query_result_get_n_rows:
 * @self: a #LaunchQueryResult
 *
 * Returns: the number of rows
 */
guint
launch_query_result_get_n_rows(
	LaunchQueryResult *self
){
	g_return_val_if_fail(LAUNCH_IS_QUERY_RESULT(self), 0);
	return lql_table_get_n_rows(self->table);
}

/* the value at (@row, @column), or NULL */
static LqlValue *
cell(
	LaunchQueryResult *self,
	guint              row,
	guint              column
){
	const gchar *name;

	if (row >= lql_table_get_n_rows(self->table) || column >= lql_table_get_n_columns(self->table))
		return NULL;
	name = lql_column_get_name(lql_table_get_column(self->table, column));
	return lql_record_get(lql_table_get_row(self->table, row), name);
}

/**
 * launch_query_result_get_text:
 * @self: a #LaunchQueryResult
 * @row: a row index
 * @column: a column index
 *
 * Returns: (transfer full): the value as text ("" for null or out of
 *   range)
 */
gchar *
launch_query_result_get_text(
	LaunchQueryResult *self,
	guint              row,
	guint              column
){
	LqlValue *value;

	g_return_val_if_fail(LAUNCH_IS_QUERY_RESULT(self), NULL);
	value = cell(self, row, column);
	if (value == NULL || lql_value_is_null(value))
		return g_strdup("");
	if (lql_value_get_value_type(value) == LQL_VALUE_TYPE_STRING)
		return g_strdup(lql_value_get_string(value));
	return lql_value_to_string(value);
}

/**
 * launch_query_result_to_text:
 * @self: a #LaunchQueryResult
 *
 * Returns: (transfer full): an aligned text table, as `lql` prints it
 */
gchar *
launch_query_result_to_text(
	LaunchQueryResult *self
){
	g_return_val_if_fail(LAUNCH_IS_QUERY_RESULT(self), NULL);
	return lql_table_to_text(self->table);
}

/**
 * launch_query_result_to_csv:
 * @self: a #LaunchQueryResult
 *
 * Returns: (transfer full): the rows as CSV with a header line
 */
gchar *
launch_query_result_to_csv(
	LaunchQueryResult *self
){
	g_return_val_if_fail(LAUNCH_IS_QUERY_RESULT(self), NULL);
	return lql_table_to_csv(self->table);
}

/* an LQL value as a JSON node: native scalars, arrays, else text */
static JsonNode *
value_to_json(
	LqlValue *value
){
	JsonNode *node;

	if (value == NULL || lql_value_is_null(value))
		return json_node_new(JSON_NODE_NULL);
	switch (lql_value_get_value_type(value))
	{
	case LQL_VALUE_TYPE_BOOLEAN:
		node = json_node_new(JSON_NODE_VALUE);
		json_node_set_boolean(node, lql_value_get_boolean(value));
		return node;
	case LQL_VALUE_TYPE_INT:
		node = json_node_new(JSON_NODE_VALUE);
		json_node_set_int(node, lql_value_get_int(value));
		return node;
	case LQL_VALUE_TYPE_DOUBLE:
		node = json_node_new(JSON_NODE_VALUE);
		json_node_set_double(node, lql_value_get_double(value));
		return node;
	case LQL_VALUE_TYPE_ARRAY:
		{
			GPtrArray *items = lql_value_get_array(value);
			JsonArray *array = json_array_new();
			guint i;

			for (i = 0; items != NULL && i < items->len; i++)
				json_array_add_element(array, value_to_json(g_ptr_array_index(items, i)));
			node = json_node_new(JSON_NODE_ARRAY);
			json_node_take_array(node, array);
			return node;
		}
	case LQL_VALUE_TYPE_STRING:
		node = json_node_new(JSON_NODE_VALUE);
		json_node_set_string(node, lql_value_get_string(value));
		return node;
	default:
		{
			g_autofree gchar *text = lql_value_to_string(value);

			node = json_node_new(JSON_NODE_VALUE);
			json_node_set_string(node, text);
			return node;
		}
	}
}

/**
 * launch_query_result_to_json:
 * @self: a #LaunchQueryResult
 *
 * Returns: (transfer full): the rows as a JSON array of objects, with
 *   native booleans and numbers and timestamps as ISO 8601 text
 */
gchar *
launch_query_result_to_json(
	LaunchQueryResult *self
){
	g_autoptr(JsonNode) root = NULL;
	JsonArray *rows;
	guint r;
	guint c;

	g_return_val_if_fail(LAUNCH_IS_QUERY_RESULT(self), NULL);

	rows = json_array_new();
	for (r = 0; r < lql_table_get_n_rows(self->table); r++)
	{
		JsonObject *object = json_object_new();

		for (c = 0; c < lql_table_get_n_columns(self->table); c++)
			json_object_set_member(object, lql_column_get_name(lql_table_get_column(self->table, c)),
			                       value_to_json(cell(self, r, c)));
		json_array_add_object_element(rows, object);
	}
	root = json_node_new(JSON_NODE_ARRAY);
	json_node_take_array(root, rows);
	return json_to_string(root, TRUE);
}
