/* launch-library-media.c - the media servers you added
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Rows of the media_servers table (schema migration 4).  LaunchMediaManager
 * adds, updates and removes them; the items of a server are ordinary items
 * whose reference starts with the server's id.  No token is ever stored
 * here (they live in the secret store).
 */

#include "store/launch-library-private.h"

#define SERVER_COLUMNS \
	"id, backend, name, url, user_id, user_name, device_id, machine_id, verify_tls, enabled, last_sync, added_at"

static LaunchMediaServer *
server_from_row(
	OrmRow *row
){
	LaunchMediaServer *server = g_new0(LaunchMediaServer, 1);

	server->id = g_strdup(orm_row_get_string(row, 0));
	server->backend = g_strdup(orm_row_get_string(row, 1));
	server->name = g_strdup(orm_row_get_string(row, 2));
	server->url = g_strdup(orm_row_get_string(row, 3));
	server->user_id = g_strdup(orm_row_get_string(row, 4));
	server->user_name = g_strdup(orm_row_get_string(row, 5));
	server->device_id = g_strdup(orm_row_get_string(row, 6));
	server->machine_id = g_strdup(orm_row_get_string(row, 7));
	server->verify_tls = orm_row_get_integer(row, 8) != 0;
	server->enabled = orm_row_get_integer(row, 9) != 0;
	server->last_sync = orm_row_get_integer(row, 10);
	server->added = orm_row_get_integer(row, 11);
	return server;
}

/* "" for NULL: the columns are NOT NULL */
static const gchar *
or_empty(
	const gchar *text
){
	return text != NULL ? text : "";
}

/**
 * launch_library_add_media_server:
 * @self: a #LaunchLibrary
 * @server: the server; its @id must be set and unused, @added is set
 * @error: return location for a #GError
 *
 * Records a media server (use launch_media_manager_add_server(), which
 * also stores its token and chooses the id).
 *
 * Returns: %TRUE when recorded
 */
gboolean
launch_library_add_media_server(
	LaunchLibrary      *self,
	LaunchMediaServer  *server,
	GError            **error
){
	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);
	g_return_val_if_fail(server != NULL, FALSE);

	if (server->id == NULL || *server->id == '\0' || server->backend == NULL || *server->backend == '\0' ||
	    server->url == NULL || *server->url == '\0')
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "a media server needs an id, a backend and a URL");
		return FALSE;
	}
	if (server->added == 0)
		server->added = launch_library_now();
	return launch_store_exec(self->store, error,
	                         "INSERT INTO media_servers (" SERVER_COLUMNS ") VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
	                         LS_STR(server->id), LS_STR(server->backend), LS_STR(or_empty(server->name)),
	                         LS_STR(server->url), LS_STR(or_empty(server->user_id)), LS_STR(or_empty(server->user_name)),
	                         LS_STR(or_empty(server->device_id)), LS_STR(or_empty(server->machine_id)),
	                         LS_INT(server->verify_tls ? 1 : 0), LS_INT(server->enabled ? 1 : 0),
	                         LS_INT(server->last_sync), LS_INT(server->added), NULL);
}

/**
 * launch_library_update_media_server:
 * @self: a #LaunchLibrary
 * @server: the server with its new values (found by its id)
 * @error: return location for a #GError
 *
 * Returns: %TRUE when updated; %LAUNCH_ERROR_NOT_FOUND for an unknown id
 */
gboolean
launch_library_update_media_server(
	LaunchLibrary            *self,
	const LaunchMediaServer  *server,
	GError                  **error
){
	g_autoptr(LaunchMediaServer) existing = NULL;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);
	g_return_val_if_fail(server != NULL, FALSE);

	existing = launch_library_get_media_server(self, server->id);
	if (existing == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no media server \"%s\"", server->id);
		return FALSE;
	}
	return launch_store_exec(self->store, error,
	                         "UPDATE media_servers SET name = ?, url = ?, user_id = ?, user_name = ?, device_id = ?,"
	                         " machine_id = ?, verify_tls = ?, enabled = ?, last_sync = ? WHERE id = ?",
	                         LS_STR(or_empty(server->name)), LS_STR(server->url), LS_STR(or_empty(server->user_id)),
	                         LS_STR(or_empty(server->user_name)), LS_STR(or_empty(server->device_id)),
	                         LS_STR(or_empty(server->machine_id)), LS_INT(server->verify_tls ? 1 : 0),
	                         LS_INT(server->enabled ? 1 : 0), LS_INT(server->last_sync), LS_STR(server->id), NULL);
}

/**
 * launch_library_list_media_servers:
 * @self: a #LaunchLibrary
 * @backend: (nullable): one backend's servers, or every server
 *
 * Returns: (transfer container) (element-type LaunchMediaServer): the
 *   servers, by name
 */
GPtrArray *
launch_library_list_media_servers(
	LaunchLibrary *self,
	const gchar   *backend
){
	g_autoptr(OrmResult) result = NULL;
	GPtrArray *out;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);
	out = g_ptr_array_new_with_free_func((GDestroyNotify)launch_media_server_free);
	if (backend != NULL)
		result = launch_store_query(self->store, NULL,
		                            "SELECT " SERVER_COLUMNS " FROM media_servers WHERE backend = ?"
		                            " ORDER BY name COLLATE NOCASE, id", LS_STR(backend), NULL);
	else
		result = launch_store_query(self->store, NULL,
		                            "SELECT " SERVER_COLUMNS " FROM media_servers ORDER BY name COLLATE NOCASE, id",
		                            NULL);
	while (result != NULL && orm_result_next(result))
		g_ptr_array_add(out, server_from_row(orm_result_get_row(result)));
	return out;
}

/**
 * launch_library_get_media_server:
 * @self: a #LaunchLibrary
 * @id: a server id
 *
 * Returns: (transfer full) (nullable): the server
 */
LaunchMediaServer *
launch_library_get_media_server(
	LaunchLibrary *self,
	const gchar   *id
){
	g_autoptr(OrmResult) result = NULL;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);
	if (id == NULL)
		return NULL;
	result = launch_store_query(self->store, NULL, "SELECT " SERVER_COLUMNS " FROM media_servers WHERE id = ?",
	                            LS_STR(id), NULL);
	if (result == NULL || !orm_result_next(result))
		return NULL;
	return server_from_row(orm_result_get_row(result));
}

/**
 * launch_library_remove_media_server:
 * @self: a #LaunchLibrary
 * @id: a server id
 * @error: return location for a #GError
 *
 * Forgets the server row only (launch_media_manager_remove_server() also
 * removes its items and token).
 *
 * Returns: %TRUE when no such row remains
 */
gboolean
launch_library_remove_media_server(
	LaunchLibrary  *self,
	const gchar    *id,
	GError        **error
){
	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);
	g_return_val_if_fail(id != NULL, FALSE);
	return launch_store_exec(self->store, error, "DELETE FROM media_servers WHERE id = ?", LS_STR(id), NULL);
}
