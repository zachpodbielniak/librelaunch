/* launch-media-types.c - the records of the media-server layer
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Plain boxed records: servers, sign-ins, discovered servers, entries
 * (movies, episodes, tracks) and streams.  Each is copied deep, so a
 * worker thread can own its copy while the main context keeps another.
 */

#include <string.h>
#include "librelaunch.h"

/* Nicks are the wire and storage names: never change one once released. */
G_DEFINE_FLAGS_TYPE(LaunchMediaCapabilities, launch_media_capabilities,
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_CAN_VIDEO, "video"),
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_CAN_MUSIC, "music"),
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_CAN_CONTINUE, "continue"),
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_CAN_PASSWORD, "password"),
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_CAN_TOKEN, "token"),
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_CAN_QUICK_CONNECT, "quick-connect"),
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_CAN_PIN, "pin"),
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_CAN_DISCOVER, "discover"))

G_DEFINE_ENUM_TYPE(LaunchMediaLoginMethod, launch_media_login_method,
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_LOGIN_PASSWORD, "password"),
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_LOGIN_TOKEN, "token"),
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_LOGIN_QUICK_CONNECT, "quick-connect"),
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_LOGIN_PIN, "pin"))

G_DEFINE_ENUM_TYPE(LaunchMediaLoginStatus, launch_media_login_status,
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_LOGIN_FAILED, "failed"),
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_LOGIN_PENDING, "pending"),
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_LOGIN_DONE, "done"))

G_DEFINE_ENUM_TYPE(LaunchMediaEntryKind, launch_media_entry_kind,
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_ENTRY_MOVIE, "movie"),
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_ENTRY_SHOW, "show"),
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_ENTRY_SEASON, "season"),
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_ENTRY_EPISODE, "episode"),
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_ENTRY_ALBUM, "album"),
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_ENTRY_TRACK, "track"),
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_ENTRY_OTHER, "other"))

G_DEFINE_ENUM_TYPE(LaunchMediaLibraryKind, launch_media_library_kind,
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_LIBRARY_MOVIES, "movies"),
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_LIBRARY_SHOWS, "shows"),
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_LIBRARY_MUSIC, "music"),
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_LIBRARY_MIXED, "mixed"),
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_LIBRARY_OTHER, "other"))

G_DEFINE_ENUM_TYPE(LaunchMediaReport, launch_media_report,
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_REPORT_STARTED, "started"),
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_REPORT_PROGRESS, "progress"),
	G_DEFINE_ENUM_VALUE(LAUNCH_MEDIA_REPORT_STOPPED, "stopped"))

G_DEFINE_BOXED_TYPE(LaunchMediaServer, launch_media_server, launch_media_server_copy, launch_media_server_free)
G_DEFINE_BOXED_TYPE(LaunchMediaLogin, launch_media_login, launch_media_login_copy, launch_media_login_free)
G_DEFINE_BOXED_TYPE(LaunchMediaDiscovered, launch_media_discovered, launch_media_discovered_copy,
                    launch_media_discovered_free)
G_DEFINE_BOXED_TYPE(LaunchMediaLibrary, launch_media_library, launch_media_library_copy, launch_media_library_free)
G_DEFINE_BOXED_TYPE(LaunchMediaEntry, launch_media_entry, launch_media_entry_copy, launch_media_entry_free)
G_DEFINE_BOXED_TYPE(LaunchMediaStream, launch_media_stream, launch_media_stream_copy, launch_media_stream_free)

/* -- libraries ---------------------------------------------------------------- */

/**
 * launch_media_library_new:
 * @server_id: the server it belongs to
 * @id: the backend's id for it
 * @name: its name on the server
 * @kind: what it holds
 *
 * A library record, shown in "All items" until switched off.
 *
 * Returns: (transfer full): a new library
 */
LaunchMediaLibrary *
launch_media_library_new(
	const gchar            *server_id,
	const gchar            *id,
	const gchar            *name,
	LaunchMediaLibraryKind  kind
){
	LaunchMediaLibrary *library;

	g_return_val_if_fail(id != NULL, NULL);
	library = g_new0(LaunchMediaLibrary, 1);
	library->server_id = g_strdup(server_id != NULL ? server_id : "");
	library->id = g_strdup(id);
	library->name = g_strdup(name != NULL && *name != '\0' ? name : id);
	library->kind = kind;
	library->in_all_items = TRUE;
	return library;
}

/**
 * launch_media_library_copy:
 * @library: a #LaunchMediaLibrary
 *
 * Returns: (transfer full): an independent copy
 */
LaunchMediaLibrary *
launch_media_library_copy(
	const LaunchMediaLibrary *library
){
	LaunchMediaLibrary *copy;

	g_return_val_if_fail(library != NULL, NULL);
	copy = g_new0(LaunchMediaLibrary, 1);
	copy->server_id = g_strdup(library->server_id);
	copy->id = g_strdup(library->id);
	copy->name = g_strdup(library->name);
	copy->kind = library->kind;
	copy->in_all_items = library->in_all_items;
	copy->position = library->position;
	copy->items = library->items;
	return copy;
}

/**
 * launch_media_library_free:
 * @library: (nullable): a #LaunchMediaLibrary
 */
void
launch_media_library_free(
	LaunchMediaLibrary *library
){
	if (library == NULL)
		return;
	g_free(library->server_id);
	g_free(library->id);
	g_free(library->name);
	g_free(library);
}

/* -- servers ------------------------------------------------------------------ */

/**
 * launch_media_server_new:
 * @backend: the backend id ("jellyfin", "plex")
 * @name: the display name
 * @url: the base URL (a trailing "/" is dropped)
 *
 * A server record not yet added: launch_media_manager_add_server() gives
 * it its id.  It is enabled and verifies TLS.
 *
 * Returns: (transfer full): a new server
 */
LaunchMediaServer *
launch_media_server_new(
	const gchar *backend,
	const gchar *name,
	const gchar *url
){
	LaunchMediaServer *server;

	g_return_val_if_fail(backend != NULL, NULL);

	server = g_new0(LaunchMediaServer, 1);
	server->backend = g_strdup(backend);
	server->name = g_strdup(name != NULL ? name : "");
	server->url = g_strdup(url != NULL ? url : "");
	/* "https://host/" and "https://host" are the same server */
	while (*server->url != '\0' && g_str_has_suffix(server->url, "/"))
		server->url[strlen(server->url) - 1] = '\0';
	server->verify_tls = TRUE;
	server->enabled = TRUE;
	return server;
}

/**
 * launch_media_server_copy:
 * @server: a #LaunchMediaServer
 *
 * Returns: (transfer full): an independent copy
 */
LaunchMediaServer *
launch_media_server_copy(
	const LaunchMediaServer *server
){
	LaunchMediaServer *copy;

	g_return_val_if_fail(server != NULL, NULL);
	copy = g_new0(LaunchMediaServer, 1);
	copy->id = g_strdup(server->id);
	copy->backend = g_strdup(server->backend);
	copy->name = g_strdup(server->name);
	copy->url = g_strdup(server->url);
	copy->user_id = g_strdup(server->user_id);
	copy->user_name = g_strdup(server->user_name);
	copy->device_id = g_strdup(server->device_id);
	copy->machine_id = g_strdup(server->machine_id);
	copy->verify_tls = server->verify_tls;
	copy->enabled = server->enabled;
	copy->last_sync = server->last_sync;
	copy->added = server->added;
	return copy;
}

/**
 * launch_media_server_free:
 * @server: (nullable): a #LaunchMediaServer
 */
void
launch_media_server_free(
	LaunchMediaServer *server
){
	if (server == NULL)
		return;
	g_free(server->id);
	g_free(server->backend);
	g_free(server->name);
	g_free(server->url);
	g_free(server->user_id);
	g_free(server->user_name);
	g_free(server->device_id);
	g_free(server->machine_id);
	g_free(server);
}

/**
 * launch_media_server_build_url:
 * @server: a #LaunchMediaServer
 * @path: a path starting with "/" (with its query, if any)
 *
 * Returns: (transfer full): the server's base URL followed by @path
 */
gchar *
launch_media_server_build_url(
	const LaunchMediaServer *server,
	const gchar             *path
){
	g_return_val_if_fail(server != NULL, NULL);
	g_return_val_if_fail(path != NULL, NULL);
	return g_strconcat(server->url != NULL ? server->url : "", path, NULL);
}

/* -- sign-ins ----------------------------------------------------------------- */

/**
 * launch_media_login_new:
 * @method: how to sign in
 * @user: (nullable): the user name
 * @secret: (nullable): the password, token or API key
 *
 * Returns: (transfer full): a new sign-in, polled every 2 seconds
 */
LaunchMediaLogin *
launch_media_login_new(
	LaunchMediaLoginMethod  method,
	const gchar            *user,
	const gchar            *secret
){
	LaunchMediaLogin *login;

	login = g_new0(LaunchMediaLogin, 1);
	login->method = method;
	login->user = g_strdup(user);
	login->secret = g_strdup(secret);
	login->interval = 2;
	return login;
}

/**
 * launch_media_login_copy:
 * @login: a #LaunchMediaLogin
 *
 * Returns: (transfer full): an independent copy
 */
LaunchMediaLogin *
launch_media_login_copy(
	const LaunchMediaLogin *login
){
	LaunchMediaLogin *copy;

	g_return_val_if_fail(login != NULL, NULL);
	copy = launch_media_login_new(login->method, login->user, login->secret);
	copy->code = g_strdup(login->code);
	copy->link = g_strdup(login->link);
	copy->handle = g_strdup(login->handle);
	copy->interval = login->interval;
	copy->expires = login->expires;
	return copy;
}

/**
 * launch_media_login_free:
 * @login: (nullable): a #LaunchMediaLogin
 *
 * Frees the sign-in, clearing its secret from memory first.
 */
void
launch_media_login_free(
	LaunchMediaLogin *login
){
	if (login == NULL)
		return;
	g_free(login->user);
	if (login->secret != NULL)
		memset(login->secret, 0, strlen(login->secret));
	g_free(login->secret);
	g_free(login->code);
	g_free(login->link);
	g_free(login->handle);
	g_free(login);
}

/* -- discovered servers ----------------------------------------------------------- */

/**
 * launch_media_discovered_copy:
 * @discovered: a #LaunchMediaDiscovered
 *
 * Returns: (transfer full): an independent copy
 */
LaunchMediaDiscovered *
launch_media_discovered_copy(
	const LaunchMediaDiscovered *discovered
){
	LaunchMediaDiscovered *copy;

	g_return_val_if_fail(discovered != NULL, NULL);
	copy = g_new0(LaunchMediaDiscovered, 1);
	copy->name = g_strdup(discovered->name);
	copy->machine_id = g_strdup(discovered->machine_id);
	copy->token = g_strdup(discovered->token);
	copy->uris = g_strdupv(discovered->uris);
	copy->owned = discovered->owned;
	return copy;
}

/**
 * launch_media_discovered_free:
 * @discovered: (nullable): a #LaunchMediaDiscovered
 */
void
launch_media_discovered_free(
	LaunchMediaDiscovered *discovered
){
	if (discovered == NULL)
		return;
	g_free(discovered->name);
	g_free(discovered->machine_id);
	if (discovered->token != NULL)
		memset(discovered->token, 0, strlen(discovered->token));
	g_free(discovered->token);
	g_strfreev(discovered->uris);
	g_free(discovered);
}

/* -- entries ------------------------------------------------------------------ */

/**
 * launch_media_entry_new:
 * @ref: the backend's id
 * @kind: what it is
 * @title: its title
 *
 * Returns: (transfer full): a new entry; fill the other fields directly
 */
LaunchMediaEntry *
launch_media_entry_new(
	const gchar          *ref,
	LaunchMediaEntryKind  kind,
	const gchar          *title
){
	LaunchMediaEntry *entry;

	g_return_val_if_fail(ref != NULL, NULL);
	entry = g_new0(LaunchMediaEntry, 1);
	entry->ref = g_strdup(ref);
	entry->kind = kind;
	entry->title = g_strdup(title != NULL ? title : "");
	return entry;
}

/**
 * launch_media_entry_copy:
 * @entry: a #LaunchMediaEntry
 *
 * Returns: (transfer full): an independent copy
 */
LaunchMediaEntry *
launch_media_entry_copy(
	const LaunchMediaEntry *entry
){
	LaunchMediaEntry *copy;

	g_return_val_if_fail(entry != NULL, NULL);
	copy = launch_media_entry_new(entry->ref, entry->kind, entry->title);
	copy->server_id = g_strdup(entry->server_id);
	copy->series_title = g_strdup(entry->series_title);
	copy->series_ref = g_strdup(entry->series_ref);
	copy->parent_ref = g_strdup(entry->parent_ref);
	copy->index = entry->index;
	copy->parent_index = entry->parent_index;
	copy->year = entry->year;
	copy->duration = entry->duration;
	copy->position = entry->position;
	copy->played = entry->played;
	copy->play_count = entry->play_count;
	copy->last_played = entry->last_played;
	copy->unplayed = entry->unplayed;
	copy->image = g_strdup(entry->image);
	return copy;
}

/**
 * launch_media_entry_free:
 * @entry: (nullable): a #LaunchMediaEntry
 */
void
launch_media_entry_free(
	LaunchMediaEntry *entry
){
	if (entry == NULL)
		return;
	g_free(entry->server_id);
	g_free(entry->ref);
	g_free(entry->title);
	g_free(entry->series_title);
	g_free(entry->series_ref);
	g_free(entry->parent_ref);
	g_free(entry->image);
	g_free(entry);
}

/**
 * launch_media_entry_get_label:
 * @entry: a #LaunchMediaEntry
 *
 * A one-line name for lists: "Show · S01E02 · Pilot" for an episode,
 * "Album · 3. Track" for a track, the title otherwise.
 *
 * Returns: (transfer full): the label
 */
gchar *
launch_media_entry_get_label(
	const LaunchMediaEntry *entry
){
	g_return_val_if_fail(entry != NULL, NULL);

	if (entry->kind == LAUNCH_MEDIA_ENTRY_EPISODE)
	{
		if (entry->series_title != NULL && *entry->series_title != '\0')
			return g_strdup_printf("%s · S%02dE%02d · %s", entry->series_title, entry->parent_index, entry->index,
			                       entry->title);
		return g_strdup_printf("S%02dE%02d · %s", entry->parent_index, entry->index, entry->title);
	}
	if (entry->kind == LAUNCH_MEDIA_ENTRY_TRACK && entry->series_title != NULL && *entry->series_title != '\0')
		return g_strdup_printf("%s · %d. %s", entry->series_title, entry->index, entry->title);
	return g_strdup(entry->title);
}

/* -- streams ------------------------------------------------------------------ */

/**
 * launch_media_stream_copy:
 * @stream: a #LaunchMediaStream
 *
 * Returns: (transfer full): an independent copy
 */
LaunchMediaStream *
launch_media_stream_copy(
	const LaunchMediaStream *stream
){
	LaunchMediaStream *copy;

	g_return_val_if_fail(stream != NULL, NULL);
	copy = g_new0(LaunchMediaStream, 1);
	copy->ref = g_strdup(stream->ref);
	copy->title = g_strdup(stream->title);
	copy->url = g_strdup(stream->url);
	copy->headers = g_strdupv(stream->headers);
	copy->token_url = g_strdup(stream->token_url);
	copy->duration = stream->duration;
	copy->start = stream->start;
	copy->session_id = g_strdup(stream->session_id);
	copy->media_source = g_strdup(stream->media_source);
	copy->audio = stream->audio;
	return copy;
}

/**
 * launch_media_stream_free:
 * @stream: (nullable): a #LaunchMediaStream
 */
void
launch_media_stream_free(
	LaunchMediaStream *stream
){
	if (stream == NULL)
		return;
	g_free(stream->ref);
	g_free(stream->title);
	g_free(stream->url);
	g_strfreev(stream->headers);
	g_free(stream->token_url);
	g_free(stream->session_id);
	g_free(stream->media_source);
	g_free(stream);
}
