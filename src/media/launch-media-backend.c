/* launch-media-backend.c - what a kind of media server can do
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The wrappers check their arguments, fill the defaults of optional
 * methods and turn a missing required method into
 * %LAUNCH_ERROR_NOT_SUPPORTED, so callers never test vfuncs themselves.
 */

#include "librelaunch.h"

/**
 * LaunchMediaBackend:
 *
 * The interface of a kind of media server (Jellyfin, Plex, ...).
 */
G_DEFINE_INTERFACE(LaunchMediaBackend, launch_media_backend, G_TYPE_OBJECT)

static void
launch_media_backend_default_init(
	LaunchMediaBackendInterface *iface
){
	(void)iface;
}

/* the error for a required method the implementation lacks */
static void
set_unsupported(
	LaunchMediaBackend  *self,
	const gchar         *what,
	GError             **error
){
	g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_SUPPORTED, "the %s backend cannot %s",
	            launch_media_backend_get_id(self), what);
}

/**
 * launch_media_backend_get_id:
 * @self: a #LaunchMediaBackend
 *
 * Returns: (transfer none): the backend id, also its items' provider id
 */
const gchar *
launch_media_backend_get_id(
	LaunchMediaBackend *self
){
	LaunchMediaBackendInterface *iface;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_BACKEND(self), NULL);
	iface = LAUNCH_MEDIA_BACKEND_GET_IFACE(self);
	g_return_val_if_fail(iface->get_id != NULL, NULL);
	return iface->get_id(self);
}

/**
 * launch_media_backend_get_name:
 * @self: a #LaunchMediaBackend
 *
 * Returns: (transfer none): the display name
 */
const gchar *
launch_media_backend_get_name(
	LaunchMediaBackend *self
){
	LaunchMediaBackendInterface *iface;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_BACKEND(self), NULL);
	iface = LAUNCH_MEDIA_BACKEND_GET_IFACE(self);
	if (iface->get_name == NULL)
		return launch_media_backend_get_id(self);
	return iface->get_name(self);
}

/**
 * launch_media_backend_get_capabilities:
 * @self: a #LaunchMediaBackend
 *
 * Returns: what the backend can do
 */
LaunchMediaCapabilities
launch_media_backend_get_capabilities(
	LaunchMediaBackend *self
){
	LaunchMediaBackendInterface *iface;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_BACKEND(self), 0);
	iface = LAUNCH_MEDIA_BACKEND_GET_IFACE(self);
	if (iface->get_capabilities == NULL)
		return LAUNCH_MEDIA_CAN_VIDEO | LAUNCH_MEDIA_CAN_TOKEN;
	return iface->get_capabilities(self);
}

/**
 * launch_media_backend_login_begin:
 * @self: a #LaunchMediaBackend
 * @server: the server signed in to (for a backend that discovers servers,
 *   a placeholder with only its device id set)
 * @login: the sign-in; interactive methods get their code, link and
 *   handle here
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * Starts a sign-in.  Blocks on the network: call it from a worker thread
 * (or a command-line tool).
 *
 * Returns: %TRUE when launch_media_backend_login_finish() can follow
 */
gboolean
launch_media_backend_login_begin(
	LaunchMediaBackend  *self,
	LaunchMediaServer   *server,
	LaunchMediaLogin    *login,
	GCancellable        *cancellable,
	GError             **error
){
	LaunchMediaBackendInterface *iface;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_BACKEND(self), FALSE);
	g_return_val_if_fail(server != NULL, FALSE);
	g_return_val_if_fail(login != NULL, FALSE);

	iface = LAUNCH_MEDIA_BACKEND_GET_IFACE(self);
	if (iface->login_begin == NULL)
	{
		/* only the direct methods need no first step */
		if (login->method == LAUNCH_MEDIA_LOGIN_QUICK_CONNECT || login->method == LAUNCH_MEDIA_LOGIN_PIN)
		{
			set_unsupported(self, "sign in with a code", error);
			return FALSE;
		}
		return TRUE;
	}
	return iface->login_begin(self, server, login, cancellable, error);
}

/**
 * launch_media_backend_login_finish:
 * @self: a #LaunchMediaBackend
 * @server: the server signed in to; its user, machine id and (when empty)
 *   name may be filled
 * @login: the sign-in
 * @token: (out) (transfer full) (optional) (nullable): the token, once
 *   %LAUNCH_MEDIA_LOGIN_DONE
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * Completes a password or token sign-in, or polls an interactive one
 * (call again after @login's interval while it is pending).  A wrong
 * password is %LAUNCH_ERROR_AUTH.  Blocks on the network.
 *
 * Returns: where the sign-in is
 */
LaunchMediaLoginStatus
launch_media_backend_login_finish(
	LaunchMediaBackend  *self,
	LaunchMediaServer   *server,
	LaunchMediaLogin    *login,
	gchar              **token,
	GCancellable        *cancellable,
	GError             **error
){
	LaunchMediaBackendInterface *iface;
	g_autofree gchar *found = NULL;
	LaunchMediaLoginStatus status;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_BACKEND(self), LAUNCH_MEDIA_LOGIN_FAILED);
	g_return_val_if_fail(server != NULL, LAUNCH_MEDIA_LOGIN_FAILED);
	g_return_val_if_fail(login != NULL, LAUNCH_MEDIA_LOGIN_FAILED);

	if (token != NULL)
		*token = NULL;
	iface = LAUNCH_MEDIA_BACKEND_GET_IFACE(self);
	if (iface->login_finish == NULL)
	{
		set_unsupported(self, "sign in", error);
		return LAUNCH_MEDIA_LOGIN_FAILED;
	}
	status = iface->login_finish(self, server, login, &found, cancellable, error);
	if (status == LAUNCH_MEDIA_LOGIN_DONE && found == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_AUTH, "the %s backend signed in but returned no token",
		            launch_media_backend_get_id(self));
		return LAUNCH_MEDIA_LOGIN_FAILED;
	}
	if (token != NULL)
		*token = g_steal_pointer(&found);
	return status;
}

/**
 * launch_media_backend_discover:
 * @self: a #LaunchMediaBackend
 * @server: a placeholder server (its device id identifies this client)
 * @account_token: the account's token from a sign-in
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * Returns: (transfer container) (element-type LaunchMediaDiscovered)
 *   (nullable): the servers the account can reach
 */
GPtrArray *
launch_media_backend_discover(
	LaunchMediaBackend  *self,
	LaunchMediaServer   *server,
	const gchar         *account_token,
	GCancellable        *cancellable,
	GError             **error
){
	LaunchMediaBackendInterface *iface;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_BACKEND(self), NULL);
	g_return_val_if_fail(server != NULL, NULL);
	g_return_val_if_fail(account_token != NULL, NULL);

	iface = LAUNCH_MEDIA_BACKEND_GET_IFACE(self);
	if (iface->discover == NULL)
	{
		set_unsupported(self, "discover servers", error);
		return NULL;
	}
	return iface->discover(self, server, account_token, cancellable, error);
}

/**
 * launch_media_backend_get_info:
 * @self: a #LaunchMediaBackend
 * @server: a server
 * @token: its token
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * Returns: (transfer full) (nullable): a one-line description of the
 *   server; failing means it is unreachable or the token is refused
 */
gchar *
launch_media_backend_get_info(
	LaunchMediaBackend  *self,
	LaunchMediaServer   *server,
	const gchar         *token,
	GCancellable        *cancellable,
	GError             **error
){
	LaunchMediaBackendInterface *iface;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_BACKEND(self), NULL);
	g_return_val_if_fail(server != NULL, NULL);

	iface = LAUNCH_MEDIA_BACKEND_GET_IFACE(self);
	if (iface->get_info == NULL)
	{
		set_unsupported(self, "describe a server", error);
		return NULL;
	}
	return iface->get_info(self, server, token, cancellable, error);
}

/**
 * launch_media_backend_scan:
 * @self: a #LaunchMediaBackend
 * @server: a server
 * @token: its token
 * @since: only what changed after this time, Unix seconds (0: everything)
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * Returns: (transfer container) (element-type LaunchScanResult) (nullable):
 *   the movies, shows and albums; references are the backend's ids (the
 *   manager prefixes the server id)
 */
GPtrArray *
launch_media_backend_scan(
	LaunchMediaBackend  *self,
	LaunchMediaServer   *server,
	const gchar         *token,
	gint64               since,
	GCancellable        *cancellable,
	GError             **error
){
	LaunchMediaBackendInterface *iface;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_BACKEND(self), NULL);
	g_return_val_if_fail(server != NULL, NULL);

	iface = LAUNCH_MEDIA_BACKEND_GET_IFACE(self);
	if (iface->scan == NULL)
	{
		set_unsupported(self, "list a library", error);
		return NULL;
	}
	return iface->scan(self, server, token, since, cancellable, error);
}

/**
 * launch_media_backend_list_children:
 * @self: a #LaunchMediaBackend
 * @server: a server
 * @token: its token
 * @ref: a show, season or album id
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * Returns: (transfer container) (element-type LaunchMediaEntry) (nullable):
 *   the seasons, episodes or tracks, in order
 */
GPtrArray *
launch_media_backend_list_children(
	LaunchMediaBackend  *self,
	LaunchMediaServer   *server,
	const gchar         *token,
	const gchar         *ref,
	GCancellable        *cancellable,
	GError             **error
){
	LaunchMediaBackendInterface *iface;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_BACKEND(self), NULL);
	g_return_val_if_fail(server != NULL, NULL);
	g_return_val_if_fail(ref != NULL, NULL);

	iface = LAUNCH_MEDIA_BACKEND_GET_IFACE(self);
	if (iface->list_children == NULL)
	{
		set_unsupported(self, "list seasons, episodes or tracks", error);
		return NULL;
	}
	return iface->list_children(self, server, token, ref, cancellable, error);
}

/**
 * launch_media_backend_list_continue:
 * @self: a #LaunchMediaBackend
 * @server: a server
 * @token: its token
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * Returns: (transfer container) (element-type LaunchMediaEntry) (nullable):
 *   what to resume and what is next, most recent first
 */
GPtrArray *
launch_media_backend_list_continue(
	LaunchMediaBackend  *self,
	LaunchMediaServer   *server,
	const gchar         *token,
	GCancellable        *cancellable,
	GError             **error
){
	LaunchMediaBackendInterface *iface;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_BACKEND(self), NULL);
	g_return_val_if_fail(server != NULL, NULL);

	iface = LAUNCH_MEDIA_BACKEND_GET_IFACE(self);
	if (iface->list_continue == NULL)
		return g_ptr_array_new_with_free_func((GDestroyNotify)launch_media_entry_free);
	return iface->list_continue(self, server, token, cancellable, error);
}

/**
 * launch_media_backend_list_libraries:
 * @self: a #LaunchMediaBackend
 * @server: a server
 * @token: its token
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * The server's libraries (Jellyfin views, Plex sections), each with
 * @server_id empty: the manager fills it in.  A backend that has none
 * returns an empty array.
 *
 * Returns: (transfer container) (element-type LaunchMediaLibrary) (nullable):
 *   the libraries in the server's order
 */
GPtrArray *
launch_media_backend_list_libraries(
	LaunchMediaBackend  *self,
	LaunchMediaServer   *server,
	const gchar         *token,
	GCancellable        *cancellable,
	GError             **error
){
	LaunchMediaBackendInterface *iface;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_BACKEND(self), NULL);
	g_return_val_if_fail(server != NULL, NULL);

	iface = LAUNCH_MEDIA_BACKEND_GET_IFACE(self);
	if (iface->list_libraries == NULL)
		return g_ptr_array_new_with_free_func((GDestroyNotify)launch_media_library_free);
	return iface->list_libraries(self, server, token, cancellable, error);
}

/* the default next-up: the first episode not watched, season by season */
static LaunchMediaEntry *
first_unplayed(
	LaunchMediaBackend  *self,
	LaunchMediaServer   *server,
	const gchar         *token,
	const gchar         *show_ref,
	GCancellable        *cancellable,
	GError             **error
){
	g_autoptr(GPtrArray) seasons = NULL;
	LaunchMediaEntry *first;
	guint i;

	seasons = launch_media_backend_list_children(self, server, token, show_ref, cancellable, error);
	if (seasons == NULL)
		return NULL;
	first = NULL;
	for (i = 0; i < seasons->len; i++)
	{
		LaunchMediaEntry *season = g_ptr_array_index(seasons, i);
		g_autoptr(GPtrArray) episodes = NULL;
		guint e;

		episodes = launch_media_backend_list_children(self, server, token, season->ref, cancellable, error);
		if (episodes == NULL)
		{
			launch_media_entry_free(first);
			return NULL;
		}
		for (e = 0; e < episodes->len; e++)
		{
			LaunchMediaEntry *episode = g_ptr_array_index(episodes, e);

			if (!episode->played)
			{
				launch_media_entry_free(first);
				return launch_media_entry_copy(episode);
			}
			if (first == NULL)
				first = launch_media_entry_copy(episode);
		}
	}
	/* everything watched: start over */
	if (first == NULL)
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "the show has no episodes");
	return first;
}

/**
 * launch_media_backend_next_up:
 * @self: a #LaunchMediaBackend
 * @server: a server
 * @token: its token
 * @show_ref: a show id
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * The episode to play when the show is launched: the one in progress or
 * next after the last watched, else the first not watched, else the
 * first.
 *
 * Returns: (transfer full) (nullable): the episode
 */
LaunchMediaEntry *
launch_media_backend_next_up(
	LaunchMediaBackend  *self,
	LaunchMediaServer   *server,
	const gchar         *token,
	const gchar         *show_ref,
	GCancellable        *cancellable,
	GError             **error
){
	LaunchMediaBackendInterface *iface;
	g_autoptr(GError) local = NULL;
	LaunchMediaEntry *entry;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_BACKEND(self), NULL);
	g_return_val_if_fail(server != NULL, NULL);
	g_return_val_if_fail(show_ref != NULL, NULL);

	iface = LAUNCH_MEDIA_BACKEND_GET_IFACE(self);
	if (iface->next_up != NULL)
	{
		entry = iface->next_up(self, server, token, show_ref, cancellable, &local);
		if (entry != NULL)
			return entry;
		/* the server's answer was "nothing": fall back to the list */
		if (local != NULL && !g_error_matches(local, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND))
		{
			g_propagate_error(error, g_steal_pointer(&local));
			return NULL;
		}
	}
	return first_unplayed(self, server, token, show_ref, cancellable, error);
}

/**
 * launch_media_backend_get_stream:
 * @self: a #LaunchMediaBackend
 * @server: a server
 * @token: its token
 * @entry: a movie, episode or track
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * Returns: (transfer full) (nullable): how to play @entry
 */
LaunchMediaStream *
launch_media_backend_get_stream(
	LaunchMediaBackend  *self,
	LaunchMediaServer   *server,
	const gchar         *token,
	LaunchMediaEntry    *entry,
	GCancellable        *cancellable,
	GError             **error
){
	LaunchMediaBackendInterface *iface;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_BACKEND(self), NULL);
	g_return_val_if_fail(server != NULL, NULL);
	g_return_val_if_fail(entry != NULL, NULL);

	iface = LAUNCH_MEDIA_BACKEND_GET_IFACE(self);
	if (iface->get_stream == NULL)
	{
		set_unsupported(self, "play", error);
		return NULL;
	}
	return iface->get_stream(self, server, token, entry, cancellable, error);
}

/**
 * launch_media_backend_report:
 * @self: a #LaunchMediaBackend
 * @server: a server
 * @token: its token
 * @stream: what is playing
 * @report: what happened
 * @position: where playback is, milliseconds
 * @paused: whether it is paused
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * Returns: %TRUE when the server took the report (or the backend reports
 *   nothing)
 */
gboolean
launch_media_backend_report(
	LaunchMediaBackend  *self,
	LaunchMediaServer   *server,
	const gchar         *token,
	LaunchMediaStream   *stream,
	LaunchMediaReport    report,
	gint64               position,
	gboolean             paused,
	GCancellable        *cancellable,
	GError             **error
){
	LaunchMediaBackendInterface *iface;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_BACKEND(self), FALSE);
	g_return_val_if_fail(server != NULL, FALSE);
	g_return_val_if_fail(stream != NULL, FALSE);

	iface = LAUNCH_MEDIA_BACKEND_GET_IFACE(self);
	if (iface->report == NULL)
		return TRUE;
	return iface->report(self, server, token, stream, report, position, paused, cancellable, error);
}

/**
 * launch_media_backend_set_played:
 * @self: a #LaunchMediaBackend
 * @server: a server
 * @token: its token
 * @ref: an entry id
 * @played: watched or not
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * Returns: %TRUE when the server took it
 */
gboolean
launch_media_backend_set_played(
	LaunchMediaBackend  *self,
	LaunchMediaServer   *server,
	const gchar         *token,
	const gchar         *ref,
	gboolean             played,
	GCancellable        *cancellable,
	GError             **error
){
	LaunchMediaBackendInterface *iface;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_BACKEND(self), FALSE);
	g_return_val_if_fail(server != NULL, FALSE);
	g_return_val_if_fail(ref != NULL, FALSE);

	iface = LAUNCH_MEDIA_BACKEND_GET_IFACE(self);
	if (iface->set_played == NULL)
	{
		set_unsupported(self, "mark items watched", error);
		return FALSE;
	}
	return iface->set_played(self, server, token, ref, played, cancellable, error);
}

/**
 * launch_media_backend_get_image_headers:
 * @self: a #LaunchMediaBackend
 * @server: a server
 * @token: its token
 *
 * Returns: (transfer full) (array zero-terminated=1) (nullable): request
 *   headers for the server's images, each "Name: value"
 */
gchar **
launch_media_backend_get_image_headers(
	LaunchMediaBackend *self,
	LaunchMediaServer  *server,
	const gchar        *token
){
	LaunchMediaBackendInterface *iface;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_BACKEND(self), NULL);
	g_return_val_if_fail(server != NULL, NULL);

	iface = LAUNCH_MEDIA_BACKEND_GET_IFACE(self);
	if (iface->get_image_headers == NULL)
		return NULL;
	return iface->get_image_headers(self, server, token);
}
