/* launch-media-manager.c - media servers: backends, servers, sync, playback
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The manager ties the media layer together:
 *
 * - backends: each kind of server (#LaunchMediaBackend) gets a
 *   #LaunchMediaProvider registered under its id, so its items launch like
 *   any other;
 * - servers: rows of `media_servers`, any number per backend, each with its
 *   token in the secret store as `media-<id>`;
 * - sync: every enabled server's movies, shows and albums become items whose
 *   reference is "<server-id>:<entry-id>", merged on the main context after
 *   the network work ran on a worker thread; a full sync also removes what
 *   a server no longer has;
 * - browsing: continue watching across servers, the seasons, episodes and
 *   tracks of an item;
 * - playback: the player command for an item, and a bridge that follows mpv
 *   over its IPC socket and reports progress to the server.
 *
 * Network calls never run on the main context except when building a
 * command (a launch blocks briefly while the server answers, as reading a
 * file would) and in the blocking wrappers meant for command-line tools.
 */

#include <string.h>
#include <glib/gstdio.h>
#include "media/launch-media-private.h"

#define PLAYBACK_ENV           "LAUNCH_MEDIA_PLAYBACK"
#define PENDING_TTL_US         (300 * G_USEC_PER_SEC)
#define SHOW_PLAYLIST          (10)
#define ALBUM_PLAYLIST         (300)
#define SYNC_SLACK             (120)
#define FULL_SYNC_SECONDS      (24 * 60 * 60)
#define ART_WORKERS            (6)  /* artwork downloads at once */
#define ART_CHUNK              (48) /* artwork downloaded before it is stored */
#define MERGE_SLICE            (200) /* scan results merged per main-loop turn */

struct _LaunchMediaManager
{
	GObject             parent_instance;

	LaunchConfig       *config;
	LaunchLibrary      *library;
	LaunchService      *service;
	GPtrArray          *backends;       /* LaunchMediaBackend, in the order added */
	GHashTable         *pending;        /* nonce -> LaunchMediaPlayback, built but not started */
	GHashTable         *sessions;       /* LaunchSession -> SessionState */
	GPtrArray          *continue_cache; /* LaunchMediaEntry, or NULL */
	gint64              continue_time;  /* monotonic time of the cache */
	guint               sync_timer;
	gint64              last_full;      /* real time of the last full scheduled sync */
	gboolean            syncing;
	GQueue             *sync_queue;     /* QueuedSync: requests made while a sync ran */
	GQueue             *art_queue;      /* ArtBatch: artwork still to download, oldest first */
	GHashTable         *art_wanted;     /* URLs queued or downloading, so none is fetched twice */
	GCancellable       *art_cancellable;
	gboolean            art_running;    /* a chunk is downloading */
	GHashTable         *item_library;   /* item id -> library id (media_library metadata); NULL: read again */
	GHashTable         *hidden_libraries; /* "server\x1flibrary" kept out of All items; NULL: read again */
};

enum
{
	SIGNAL_SERVERS_CHANGED,
	SIGNAL_SYNCED,
	SIGNAL_PROGRESS,
	SIGNAL_PLAYED,
	SIGNAL_CONTINUE_CHANGED,
	SIGNAL_ARTWORK_FETCHED,
	SIGNAL_LIBRARIES_CHANGED,
	N_SIGNALS
};

static guint signals[N_SIGNALS];

G_DEFINE_FINAL_TYPE(LaunchMediaManager, launch_media_manager, G_TYPE_OBJECT)

static void art_batch_free(gpointer data);
static void queued_sync_free(gpointer data);

/* one running session of a media item */
typedef struct
{
	LaunchMediaManager  *manager;
	LaunchMediaPlayback *playback;
	LaunchMediaPlayer   *player; /* NULL without IPC */
} SessionState;

static void on_session_started(LaunchService *service, LaunchSession *session, gpointer user_data);
static void on_session_ended(LaunchService *service, LaunchSession *session, gpointer user_data);
static gboolean on_launch_hook(LaunchService *service, LaunchItem *item, LaunchCommand *command, gpointer user_data,
                               GError **error);

/* -- playback records ---------------------------------------------------------- */

LaunchMediaPlayback *
launch_media_playback_ref(
	LaunchMediaPlayback *playback
){
	g_atomic_int_inc(&playback->refs);
	return playback;
}

void
launch_media_playback_unref(
	LaunchMediaPlayback *playback
){
	if (playback == NULL || !g_atomic_int_dec_and_test(&playback->refs))
		return;
	/* the files exist only for this launch: the token file goes first */
	if (playback->include_path != NULL)
		g_unlink(playback->include_path);
	if (playback->ipc_path != NULL)
		g_unlink(playback->ipc_path);
	g_free(playback->nonce);
	g_free(playback->item_id);
	launch_media_server_free(playback->server);
	if (playback->token != NULL)
		memset(playback->token, 0, strlen(playback->token));
	g_free(playback->token);
	g_clear_object(&playback->backend);
	g_clear_pointer(&playback->streams, g_ptr_array_unref);
	g_free(playback->ipc_path);
	g_free(playback->include_path);
	g_free(playback);
}

static void
session_state_free(
	gpointer data
){
	SessionState *state = data;

	launch_media_playback_unref(state->playback);
	g_clear_object(&state->player);
	g_free(state);
}

/* -- GObject ------------------------------------------------------------------ */

static void
launch_media_manager_dispose(
	GObject *object
){
	LaunchMediaManager *self = LAUNCH_MEDIA_MANAGER(object);

	if (self->library != NULL)
		g_signal_handlers_disconnect_by_data(self->library, self);
	g_clear_pointer(&self->item_library, g_hash_table_unref);
	g_clear_pointer(&self->hidden_libraries, g_hash_table_unref);
	if (self->service != NULL)
	{
		launch_service_remove_launch_hook(self->service, on_launch_hook, self);
		g_signal_handlers_disconnect_by_data(self->service, self);
		g_clear_object(&self->service);
	}
	g_clear_handle_id(&self->sync_timer, g_source_remove);
	g_clear_pointer(&self->pending, g_hash_table_unref);
	g_clear_pointer(&self->sessions, g_hash_table_unref);
	g_clear_pointer(&self->continue_cache, g_ptr_array_unref);
	g_clear_pointer(&self->backends, g_ptr_array_unref);
	/* artwork not yet downloaded is fetched again by the next sync */
	if (self->art_cancellable != NULL)
		g_cancellable_cancel(self->art_cancellable);
	g_clear_object(&self->art_cancellable);
	if (self->art_queue != NULL)
		g_queue_free_full(g_steal_pointer(&self->art_queue), art_batch_free);
	g_clear_pointer(&self->art_wanted, g_hash_table_unref);
	if (self->sync_queue != NULL)
		g_queue_free_full(g_steal_pointer(&self->sync_queue), queued_sync_free);
	g_clear_object(&self->library);
	g_clear_object(&self->config);
	G_OBJECT_CLASS(launch_media_manager_parent_class)->dispose(object);
}

static void
launch_media_manager_class_init(
	LaunchMediaManagerClass *klass
){
	GObjectClass *object_class = G_OBJECT_CLASS(klass);

	object_class->dispose = launch_media_manager_dispose;

	/**
	 * LaunchMediaManager::servers-changed:
	 * @self: the manager
	 *
	 * A server was added, changed or removed.
	 */
	signals[SIGNAL_SERVERS_CHANGED] = g_signal_new("servers-changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0,
	                                               NULL, NULL, NULL, G_TYPE_NONE, 0);

	/**
	 * LaunchMediaManager::synced:
	 * @self: the manager
	 * @server_id: the server synced
	 * @added: new items
	 * @updated: changed items
	 * @removed: items the server no longer has (full syncs only)
	 *
	 * One server's sync was merged into the library.
	 */
	signals[SIGNAL_SYNCED] = g_signal_new("synced", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
	                                      G_TYPE_NONE, 4, G_TYPE_STRING, G_TYPE_UINT, G_TYPE_UINT, G_TYPE_UINT);

	/**
	 * LaunchMediaManager::progress:
	 * @self: the manager
	 * @item_id: the library item playing
	 * @entry_ref: the movie, episode or track playing
	 * @position: where playback is, milliseconds
	 * @duration: its length, milliseconds
	 * @paused: whether it is paused
	 *
	 * The player moved (emitted as progress is reported to the server).
	 */
	signals[SIGNAL_PROGRESS] = g_signal_new("progress", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL,
	                                        NULL, G_TYPE_NONE, 5, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_INT64,
	                                        G_TYPE_INT64, G_TYPE_BOOLEAN);

	/**
	 * LaunchMediaManager::played:
	 * @self: the manager
	 * @item_id: the library item
	 * @entry_ref: the movie, episode or track
	 * @played: watched or not
	 *
	 * An entry was marked watched (by playing past `media.watched_percent`
	 * or by request) or unwatched.
	 */
	signals[SIGNAL_PLAYED] = g_signal_new("played", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
	                                      G_TYPE_NONE, 3, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_BOOLEAN);

	/**
	 * LaunchMediaManager::continue-changed:
	 * @self: the manager
	 *
	 * The continue-watching list may have changed (after playback or a
	 * sync): read it again.
	 */
	signals[SIGNAL_CONTINUE_CHANGED] = g_signal_new("continue-changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0,
	                                                NULL, NULL, NULL, G_TYPE_NONE, 0);

	/**
	 * LaunchMediaManager::artwork-fetched:
	 * @self: the manager
	 * @server_id: the server the artwork came from
	 * @stored: pictures downloaded and stored by this step
	 * @remaining: pictures still to download, from every server
	 *
	 * A sync stores its items first and downloads their artwork after,
	 * a few dozen pictures at a time; this is emitted after each step
	 * (@remaining 0: all done).
	 */
	/**
	 * LaunchMediaManager::libraries-changed:
	 * @self: the manager
	 *
	 * A server's libraries, the library of some items, or a library's
	 * "show in All items" switch may have changed: read them again.
	 */
	signals[SIGNAL_LIBRARIES_CHANGED] = g_signal_new("libraries-changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST,
	                                                 0, NULL, NULL, NULL, G_TYPE_NONE, 0);

	signals[SIGNAL_ARTWORK_FETCHED] = g_signal_new("artwork-fetched", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0,
	                                               NULL, NULL, NULL, G_TYPE_NONE, 3, G_TYPE_STRING, G_TYPE_UINT,
	                                               G_TYPE_UINT);
}

static void
launch_media_manager_init(
	LaunchMediaManager *self
){
	self->backends = g_ptr_array_new_with_free_func(g_object_unref);
	self->pending = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
	                                      (GDestroyNotify)launch_media_playback_unref);
	self->sessions = g_hash_table_new_full(g_direct_hash, g_direct_equal, g_object_unref, session_state_free);
	self->sync_queue = g_queue_new();
	self->art_queue = g_queue_new();
	self->art_wanted = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	self->art_cancellable = g_cancellable_new();
}

/* items came or went, or an item's library may have changed: the
 * item -> library map is read again when next needed */
static void
on_library_item(
	LaunchLibrary *library,
	LaunchItem    *item,
	gpointer       user_data
){
	LaunchMediaManager *self = user_data;

	(void)library;
	(void)item;
	g_clear_pointer(&self->item_library, g_hash_table_unref);
}

static void
on_library_records(
	LaunchLibrary *library,
	const gchar   *item_id,
	const gchar   *what,
	gpointer       user_data
){
	LaunchMediaManager *self = user_data;

	(void)library;
	(void)item_id;
	(void)what;
	g_clear_pointer(&self->item_library, g_hash_table_unref);
}

/* the library was reloaded (another process wrote it: a CLI sync, a
 * library switched off with the CLI): read everything again */
static void
on_library_reloaded(
	LaunchLibrary *library,
	gpointer       user_data
){
	LaunchMediaManager *self = user_data;

	(void)library;
	g_clear_pointer(&self->item_library, g_hash_table_unref);
	g_clear_pointer(&self->hidden_libraries, g_hash_table_unref);
	g_signal_emit(self, signals[SIGNAL_LIBRARIES_CHANGED], 0);
}

/**
 * launch_media_manager_new:
 * @config: the configuration (`media.*`)
 * @library: the library the items go to
 * @service: the service that launches them (its providers get one per
 *   backend)
 *
 * Creates the manager with the built-in backends (Jellyfin, Plex).
 *
 * Returns: (transfer full): a new manager
 */
LaunchMediaManager *
launch_media_manager_new(
	LaunchConfig  *config,
	LaunchLibrary *library,
	LaunchService *service
){
	LaunchMediaManager *self;
	g_autoptr(LaunchMediaBackend) jellyfin = NULL;
	g_autoptr(LaunchMediaBackend) plex = NULL;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(config), NULL);
	g_return_val_if_fail(LAUNCH_IS_LIBRARY(library), NULL);
	g_return_val_if_fail(LAUNCH_IS_SERVICE(service), NULL);

	self = g_object_new(LAUNCH_TYPE_MEDIA_MANAGER, NULL);
	self->config = g_object_ref(config);
	self->library = g_object_ref(library);
	self->service = g_object_ref(service);
	g_signal_connect(service, "session-started", G_CALLBACK(on_session_started), self);
	g_signal_connect(service, "session-ended", G_CALLBACK(on_session_ended), self);
	launch_service_add_launch_hook(service, on_launch_hook, self, NULL);
	g_signal_connect(library, "item-added", G_CALLBACK(on_library_item), self);
	g_signal_connect(library, "item-removed", G_CALLBACK(on_library_item), self);
	g_signal_connect(library, "records-changed::metadata", G_CALLBACK(on_library_records), self);
	g_signal_connect(library, "collections-changed", G_CALLBACK(on_library_reloaded), self);

	jellyfin = launch_media_jellyfin_new();
	plex = launch_media_plex_new();
	launch_media_manager_add_backend(self, jellyfin, NULL);
	launch_media_manager_add_backend(self, plex, NULL);
	return self;
}

/* -- backends ------------------------------------------------------------------- */

/**
 * launch_media_manager_add_backend:
 * @self: a #LaunchMediaManager
 * @backend: a backend (a plugin's, or a built-in one)
 * @error: return location for a #GError
 *
 * Adds a kind of media server and registers the provider of its items
 * under the backend's id.  Its servers can then be added, synced and
 * played like the built-in ones.
 *
 * Returns: %TRUE when added; %LAUNCH_ERROR_CONFLICT when a backend or
 *   provider already has that id
 */
gboolean
launch_media_manager_add_backend(
	LaunchMediaManager  *self,
	LaunchMediaBackend  *backend,
	GError             **error
){
	g_autoptr(LaunchProvider) provider = NULL;
	const gchar *id;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), FALSE);
	g_return_val_if_fail(LAUNCH_IS_MEDIA_BACKEND(backend), FALSE);

	id = launch_media_backend_get_id(backend);
	if (id == NULL || *id == '\0' || launch_media_manager_get_backend(self, id) != NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFLICT, "a media backend \"%s\" exists already",
		            id != NULL ? id : "");
		return FALSE;
	}
	provider = launch_media_provider_new(self, backend, self->config);
	if (!launch_provider_registry_register(launch_service_get_providers(self->service), provider, error))
		return FALSE;
	g_ptr_array_add(self->backends, g_object_ref(backend));
	return TRUE;
}

/**
 * launch_media_manager_get_backend:
 * @self: a #LaunchMediaManager
 * @id: a backend id
 *
 * Returns: (transfer none) (nullable): the backend
 */
LaunchMediaBackend *
launch_media_manager_get_backend(
	LaunchMediaManager *self,
	const gchar        *id
){
	guint i;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), NULL);
	for (i = 0; id != NULL && i < self->backends->len; i++)
	{
		LaunchMediaBackend *backend = g_ptr_array_index(self->backends, i);

		if (g_strcmp0(launch_media_backend_get_id(backend), id) == 0)
			return backend;
	}
	return NULL;
}

/**
 * launch_media_manager_list_backends:
 * @self: a #LaunchMediaManager
 *
 * Returns: (transfer container) (element-type LaunchMediaBackend): the
 *   backends, in the order added
 */
GPtrArray *
launch_media_manager_list_backends(
	LaunchMediaManager *self
){
	GPtrArray *out;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), NULL);
	out = g_ptr_array_new_with_free_func(g_object_unref);
	for (i = 0; i < self->backends->len; i++)
		g_ptr_array_add(out, g_object_ref(g_ptr_array_index(self->backends, i)));
	return out;
}

/**
 * launch_media_manager_owns_item:
 * @self: a #LaunchMediaManager
 * @item: an item
 *
 * Returns: whether @item comes from a media server
 */
gboolean
launch_media_manager_owns_item(
	LaunchMediaManager *self,
	LaunchItem         *item
){
	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), FALSE);
	g_return_val_if_fail(LAUNCH_IS_ITEM(item), FALSE);
	return launch_media_manager_get_backend(self, launch_item_get_provider(item)) != NULL;
}

/**
 * launch_media_parse_ref:
 * @provider_ref: a media item's reference ("1a2b3c4d:ITEM")
 * @server_id: (out) (optional) (transfer full): the server id
 * @ref: (out) (optional) (transfer full): the entry id on that server
 *
 * Returns: %TRUE when @provider_ref has both parts
 */
gboolean
launch_media_parse_ref(
	const gchar  *provider_ref,
	gchar       **server_id,
	gchar       **ref
){
	const gchar *colon;

	if (server_id != NULL)
		*server_id = NULL;
	if (ref != NULL)
		*ref = NULL;
	if (provider_ref == NULL)
		return FALSE;
	colon = strchr(provider_ref, ':');
	if (colon == NULL || colon == provider_ref || colon[1] == '\0')
		return FALSE;
	if (server_id != NULL)
		*server_id = g_strndup(provider_ref, (gsize)(colon - provider_ref));
	if (ref != NULL)
		*ref = g_strdup(colon + 1);
	return TRUE;
}

/* -- servers ------------------------------------------------------------------- */

/**
 * launch_media_manager_list_servers:
 * @self: a #LaunchMediaManager
 * @backend: (nullable): one backend's, or every server
 *
 * Returns: (transfer container) (element-type LaunchMediaServer): the
 *   servers, by name
 */
GPtrArray *
launch_media_manager_list_servers(
	LaunchMediaManager *self,
	const gchar        *backend
){
	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), NULL);
	return launch_library_list_media_servers(self->library, backend);
}

/**
 * launch_media_manager_get_server:
 * @self: a #LaunchMediaManager
 * @id: a server id
 *
 * Returns: (transfer full) (nullable): the server
 */
LaunchMediaServer *
launch_media_manager_get_server(
	LaunchMediaManager *self,
	const gchar        *id
){
	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), NULL);
	return launch_library_get_media_server(self->library, id);
}

/**
 * launch_media_manager_find_server:
 * @self: a #LaunchMediaManager
 * @id_or_name: a server id, or a name (case-insensitive)
 *
 * Returns: (transfer full) (nullable): the server; %NULL also when two
 *   servers share the name
 */
LaunchMediaServer *
launch_media_manager_find_server(
	LaunchMediaManager *self,
	const gchar        *id_or_name
){
	g_autoptr(GPtrArray) servers = NULL;
	LaunchMediaServer *found;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), NULL);
	if (id_or_name == NULL)
		return NULL;
	found = launch_library_get_media_server(self->library, id_or_name);
	if (found != NULL)
		return found;
	servers = launch_library_list_media_servers(self->library, NULL);
	for (i = 0; i < servers->len; i++)
	{
		LaunchMediaServer *server = g_ptr_array_index(servers, i);

		if (g_ascii_strcasecmp(server->name, id_or_name) != 0)
			continue;
		if (found != NULL)
		{
			launch_media_server_free(found);
			return NULL;
		}
		found = launch_media_server_copy(server);
	}
	return found;
}

/**
 * launch_media_manager_get_item_server:
 * @self: a #LaunchMediaManager
 * @item: a media item
 *
 * Returns: (transfer full) (nullable): the server the item is on
 */
LaunchMediaServer *
launch_media_manager_get_item_server(
	LaunchMediaManager *self,
	LaunchItem         *item
){
	g_autofree gchar *server_id = NULL;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), NULL);
	g_return_val_if_fail(LAUNCH_IS_ITEM(item), NULL);
	if (!launch_media_manager_owns_item(self, item) ||
	    !launch_media_parse_ref(launch_item_get_provider_ref(item), &server_id, NULL))
		return NULL;
	return launch_library_get_media_server(self->library, server_id);
}

/* an unused server id: eight hex digits */
static gchar *
new_server_id(
	LaunchMediaManager *self
){
	for (;;)
	{
		g_autofree gchar *id = launch_media_random_hex(8);
		g_autoptr(LaunchMediaServer) existing = launch_library_get_media_server(self->library, id);

		if (existing == NULL)
			return g_steal_pointer(&id);
	}
}

/**
 * launch_media_manager_new_server:
 * @self: a #LaunchMediaManager
 * @backend: a backend id
 * @name: (nullable): the display name (empty: the server's own name, set
 *   when signing in)
 * @url: (nullable): the base URL (%NULL for a backend that discovers its
 *   servers)
 * @error: return location for a #GError
 *
 * A server record ready to sign in with: its id and a device id are
 * chosen, nothing is stored yet (launch_media_manager_add_server() does).
 *
 * Returns: (transfer full) (nullable): the server; %NULL for an unknown
 *   backend or a URL that is not http(s)
 */
LaunchMediaServer *
launch_media_manager_new_server(
	LaunchMediaManager  *self,
	const gchar         *backend,
	const gchar         *name,
	const gchar         *url,
	GError             **error
){
	LaunchMediaServer *server;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), NULL);

	if (launch_media_manager_get_backend(self, backend) == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no media backend \"%s\"",
		            backend != NULL ? backend : "");
		return NULL;
	}
	if (url != NULL && *url != '\0' && !g_str_has_prefix(url, "http://") && !g_str_has_prefix(url, "https://"))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "%s is not an http(s) URL", url);
		return NULL;
	}
	server = launch_media_server_new(backend, name, url);
	server->id = new_server_id(self);
	server->device_id = launch_media_random_hex(32);
	return server;
}

/* the token of a server, or a LAUNCH_ERROR_AUTH telling how to sign in */
static gchar *
server_token(
	const LaunchMediaServer  *server,
	GError                  **error
){
	g_autofree gchar *name = launch_media_secret_name(server->id);
	gchar *token = launch_secret_lookup(name, NULL);

	if (token == NULL || *token == '\0')
	{
		g_free(token);
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_AUTH,
		            "no token for %s (%s): sign in again (librelaunch media server login %s)", server->name,
		            server->id, server->id);
		return NULL;
	}
	return token;
}

/**
 * launch_media_manager_add_server:
 * @self: a #LaunchMediaManager
 * @server: a signed-in server from launch_media_manager_new_server()
 * @token: its token, kept in the secret store (never in the database)
 * @error: return location for a #GError
 *
 * Returns: %TRUE when added (sync it next)
 */
gboolean
launch_media_manager_add_server(
	LaunchMediaManager  *self,
	LaunchMediaServer   *server,
	const gchar         *token,
	GError             **error
){
	g_autofree gchar *name = NULL;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), FALSE);
	g_return_val_if_fail(server != NULL, FALSE);

	if (token == NULL || *token == '\0')
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_AUTH, "a server needs a token: sign in first");
		return FALSE;
	}
	if (server->id == NULL)
		server->id = new_server_id(self);
	if (server->device_id == NULL || *server->device_id == '\0')
	{
		g_free(server->device_id);
		server->device_id = launch_media_random_hex(32);
	}
	if (server->name == NULL || *server->name == '\0')
	{
		g_free(server->name);
		server->name = g_strdup(launch_media_backend_get_name(launch_media_manager_get_backend(self,
		                                                                                        server->backend)));
	}
	/* the token first: a server row without one could not be synced */
	name = launch_media_secret_name(server->id);
	if (!launch_secret_store(name, token, NULL, error))
		return FALSE;
	if (!launch_library_add_media_server(self->library, server, error))
	{
		launch_secret_delete(name, NULL);
		return FALSE;
	}
	g_signal_emit(self, signals[SIGNAL_SERVERS_CHANGED], 0);
	return TRUE;
}

/**
 * launch_media_manager_update_server:
 * @self: a #LaunchMediaManager
 * @server: the server with its new name, URL, TLS choice or enabled state
 * @error: return location for a #GError
 *
 * Returns: %TRUE when updated
 */
gboolean
launch_media_manager_update_server(
	LaunchMediaManager       *self,
	const LaunchMediaServer  *server,
	GError                  **error
){
	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), FALSE);
	g_return_val_if_fail(server != NULL, FALSE);
	if (!launch_library_update_media_server(self->library, server, error))
		return FALSE;
	g_signal_emit(self, signals[SIGNAL_SERVERS_CHANGED], 0);
	return TRUE;
}

/**
 * launch_media_manager_set_token:
 * @self: a #LaunchMediaManager
 * @server_id: a server id
 * @token: the new token (after signing in again)
 * @error: return location for a #GError
 *
 * Returns: %TRUE when stored
 */
gboolean
launch_media_manager_set_token(
	LaunchMediaManager  *self,
	const gchar         *server_id,
	const gchar         *token,
	GError             **error
){
	g_autoptr(LaunchMediaServer) server = NULL;
	g_autofree gchar *name = NULL;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), FALSE);
	server = launch_library_get_media_server(self->library, server_id);
	if (server == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no media server \"%s\"", server_id);
		return FALSE;
	}
	if (token == NULL || *token == '\0')
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "an empty token");
		return FALSE;
	}
	name = launch_media_secret_name(server->id);
	return launch_secret_store(name, token, NULL, error);
}

/* the library items of one server */
static GPtrArray *
server_items(
	LaunchMediaManager      *self,
	const LaunchMediaServer *server
){
	g_autofree gchar *prefix = g_strdup_printf("%s:", server->id);
	GPtrArray *out = g_ptr_array_new_with_free_func(g_object_unref);
	guint n = g_list_model_get_n_items(G_LIST_MODEL(self->library));
	guint i;

	for (i = 0; i < n; i++)
	{
		g_autoptr(LaunchItem) item = g_list_model_get_item(G_LIST_MODEL(self->library), i);

		if (g_strcmp0(launch_item_get_provider(item), server->backend) == 0 &&
		    g_str_has_prefix(launch_item_get_provider_ref(item), prefix))
			g_ptr_array_add(out, g_steal_pointer(&item));
	}
	return out;
}

/**
 * launch_media_manager_remove_server:
 * @self: a #LaunchMediaManager
 * @id: a server id
 * @removed: (out) (optional): how many items were removed with it
 * @error: return location for a #GError
 *
 * Removes the server, its items (with their notes, tags and history) and
 * its token.
 *
 * Returns: %TRUE when removed
 */
gboolean
launch_media_manager_remove_server(
	LaunchMediaManager  *self,
	const gchar         *id,
	guint               *removed,
	GError             **error
){
	g_autoptr(LaunchMediaServer) server = NULL;
	g_autoptr(GPtrArray) items = NULL;
	g_autofree gchar *name = NULL;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), FALSE);
	if (removed != NULL)
		*removed = 0;
	server = launch_library_get_media_server(self->library, id);
	if (server == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no media server \"%s\"", id != NULL ? id : "");
		return FALSE;
	}
	items = server_items(self, server);
	for (i = 0; i < items->len; i++)
	{
		if (!launch_library_remove_item(self->library, launch_item_get_id(g_ptr_array_index(items, i)), error))
			return FALSE;
		if (removed != NULL)
			(*removed)++;
	}
	if (!launch_library_remove_media_server(self->library, server->id, error))
		return FALSE;
	name = launch_media_secret_name(server->id);
	launch_secret_delete(name, NULL);
	g_clear_pointer(&self->continue_cache, g_ptr_array_unref);
	g_signal_emit(self, signals[SIGNAL_SERVERS_CHANGED], 0);
	g_signal_emit(self, signals[SIGNAL_CONTINUE_CHANGED], 0);
	return TRUE;
}

/* the backend and token of a stored server, or an error */
static LaunchMediaBackend *
server_backend(
	LaunchMediaManager       *self,
	const LaunchMediaServer  *server,
	GError                  **error
){
	LaunchMediaBackend *backend = launch_media_manager_get_backend(self, server->backend);

	if (backend == NULL)
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_SUPPORTED,
		            "the media backend \"%s\" of %s is not available (a plugin not loaded?)", server->backend,
		            server->name);
	return backend;
}

/**
 * launch_media_manager_test_server:
 * @self: a #LaunchMediaManager
 * @id: a server id or name
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * Asks the server who it is with the stored token (blocking).
 *
 * Returns: (transfer full) (nullable): a one-line description; failing
 *   means unreachable (%LAUNCH_ERROR_NETWORK) or signed out
 *   (%LAUNCH_ERROR_AUTH)
 */
gchar *
launch_media_manager_test_server(
	LaunchMediaManager  *self,
	const gchar         *id,
	GCancellable        *cancellable,
	GError             **error
){
	g_autoptr(LaunchMediaServer) server = NULL;
	g_autofree gchar *token = NULL;
	LaunchMediaBackend *backend;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), NULL);
	server = launch_media_manager_find_server(self, id);
	if (server == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no media server \"%s\"", id != NULL ? id : "");
		return NULL;
	}
	backend = server_backend(self, server, error);
	if (backend == NULL || (token = server_token(server, error)) == NULL)
		return NULL;
	return launch_media_backend_get_info(backend, server, token, cancellable, error);
}

/* -- signing in ----------------------------------------------------------------- */

/**
 * launch_media_manager_login_begin:
 * @self: a #LaunchMediaManager
 * @server: the server (from launch_media_manager_new_server())
 * @login: the sign-in
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * See launch_media_backend_login_begin().  Blocking; thread-safe.
 *
 * Returns: %TRUE when launch_media_manager_login_finish() can follow
 */
gboolean
launch_media_manager_login_begin(
	LaunchMediaManager  *self,
	LaunchMediaServer   *server,
	LaunchMediaLogin    *login,
	GCancellable        *cancellable,
	GError             **error
){
	LaunchMediaBackend *backend;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), FALSE);
	g_return_val_if_fail(server != NULL, FALSE);
	backend = server_backend(self, server, error);
	return backend != NULL && launch_media_backend_login_begin(backend, server, login, cancellable, error);
}

/**
 * launch_media_manager_login_finish:
 * @self: a #LaunchMediaManager
 * @server: the server
 * @login: the sign-in
 * @token: (out) (transfer full) (optional) (nullable): the token once done
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * See launch_media_backend_login_finish().  Blocking; thread-safe.
 *
 * Returns: where the sign-in is
 */
LaunchMediaLoginStatus
launch_media_manager_login_finish(
	LaunchMediaManager  *self,
	LaunchMediaServer   *server,
	LaunchMediaLogin    *login,
	gchar              **token,
	GCancellable        *cancellable,
	GError             **error
){
	LaunchMediaBackend *backend;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), LAUNCH_MEDIA_LOGIN_FAILED);
	g_return_val_if_fail(server != NULL, LAUNCH_MEDIA_LOGIN_FAILED);
	if (token != NULL)
		*token = NULL;
	backend = server_backend(self, server, error);
	if (backend == NULL)
		return LAUNCH_MEDIA_LOGIN_FAILED;
	return launch_media_backend_login_finish(backend, server, login, token, cancellable, error);
}

/**
 * launch_media_manager_discover:
 * @self: a #LaunchMediaManager
 * @server: a placeholder server of the backend
 * @account_token: the account token from a PIN sign-in
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * Returns: (transfer container) (element-type LaunchMediaDiscovered)
 *   (nullable): the servers the account reaches
 */
GPtrArray *
launch_media_manager_discover(
	LaunchMediaManager  *self,
	LaunchMediaServer   *server,
	const gchar         *account_token,
	GCancellable        *cancellable,
	GError             **error
){
	LaunchMediaBackend *backend;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), NULL);
	g_return_val_if_fail(server != NULL, NULL);
	backend = server_backend(self, server, error);
	return backend != NULL ? launch_media_backend_discover(backend, server, account_token, cancellable, error) : NULL;
}

/**
 * launch_media_manager_choose_address:
 * @self: a #LaunchMediaManager
 * @server: the placeholder server; its URL, machine id and (when empty)
 *   name are set from the address that answers
 * @discovered: a server from launch_media_manager_discover()
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * Tries @discovered's addresses in order (local first) and keeps the
 * first that answers with its token.  Blocking; thread-safe.
 *
 * Returns: %TRUE when one answered
 */
gboolean
launch_media_manager_choose_address(
	LaunchMediaManager           *self,
	LaunchMediaServer            *server,
	const LaunchMediaDiscovered  *discovered,
	GCancellable                 *cancellable,
	GError                      **error
){
	g_autoptr(GString) failures = g_string_new(NULL);
	LaunchMediaBackend *backend;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), FALSE);
	g_return_val_if_fail(server != NULL, FALSE);
	g_return_val_if_fail(discovered != NULL, FALSE);

	backend = server_backend(self, server, error);
	if (backend == NULL)
		return FALSE;
	for (i = 0; discovered->uris != NULL && discovered->uris[i] != NULL; i++)
	{
		g_autoptr(LaunchMediaServer) probe = launch_media_server_new(server->backend, discovered->name,
		                                                             discovered->uris[i]);
		g_autoptr(GError) local = NULL;
		g_autofree gchar *info = NULL;

		probe->device_id = g_strdup(server->device_id);
		probe->verify_tls = server->verify_tls;
		info = launch_media_backend_get_info(backend, probe, discovered->token, cancellable, &local);
		if (info == NULL)
		{
			g_string_append_printf(failures, "%s%s", failures->len > 0 ? "; " : "", local->message);
			continue;
		}
		g_free(server->url);
		server->url = g_strdup(probe->url);
		if (server->name == NULL || *server->name == '\0')
		{
			g_free(server->name);
			server->name = g_strdup(discovered->name);
		}
		g_free(server->machine_id);
		server->machine_id = g_strdup(discovered->machine_id);
		return TRUE;
	}
	g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NETWORK, "no address of %s answers: %s",
	            discovered->name != NULL ? discovered->name : "the server",
	            failures->len > 0 ? failures->str : "it has none");
	return FALSE;
}

/* -- libraries ------------------------------------------------------------------ */

/* "server\x1flibrary" */
static gchar *
library_key(
	const gchar *server_id,
	const gchar *library_id
){
	return g_strconcat(server_id, "\x1f", library_id, NULL);
}

/* item id -> library id, read once and kept until something changes */
static GHashTable *
item_libraries(
	LaunchMediaManager *self
){
	if (self->item_library == NULL)
		self->item_library = launch_library_get_metadata_column(self->library, "media_library");
	return self->item_library;
}

/* the libraries switched out of All items */
static GHashTable *
hidden_libraries(
	LaunchMediaManager *self
){
	if (self->hidden_libraries == NULL)
	{
		g_autoptr(GPtrArray) libraries = launch_library_list_media_libraries(self->library, NULL);
		guint i;

		self->hidden_libraries = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
		for (i = 0; i < libraries->len; i++)
		{
			const LaunchMediaLibrary *library = g_ptr_array_index(libraries, i);

			if (!library->in_all_items)
				g_hash_table_add(self->hidden_libraries, library_key(library->server_id, library->id));
		}
	}
	return self->hidden_libraries;
}

/**
 * launch_media_manager_list_libraries:
 * @self: a #LaunchMediaManager
 * @server: (nullable): one server (id or name), or every server
 *
 * The libraries the last sync of each server found (Jellyfin views, Plex
 * sections), with how many library items each holds.
 *
 * Returns: (transfer container) (element-type LaunchMediaLibrary): the
 *   libraries, by server and in each server's order; empty for an unknown
 *   server
 */
GPtrArray *
launch_media_manager_list_libraries(
	LaunchMediaManager *self,
	const gchar        *server
){
	g_autoptr(LaunchMediaServer) one = NULL;
	g_autoptr(GHashTable) counts = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	GHashTableIter iter;
	gpointer item_id;
	gpointer library_id;
	GPtrArray *libraries;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), NULL);
	if (server != NULL)
	{
		one = launch_media_manager_find_server(self, server);
		if (one == NULL)
			return g_ptr_array_new_with_free_func((GDestroyNotify)launch_media_library_free);
	}
	libraries = launch_library_list_media_libraries(self->library, one != NULL ? one->id : NULL);

	/* items per library: one pass over the item -> library map */
	g_hash_table_iter_init(&iter, item_libraries(self));
	while (g_hash_table_iter_next(&iter, &item_id, &library_id))
	{
		LaunchItem *item = launch_library_get_item_by_id(self->library, item_id);
		g_autofree gchar *server_id = NULL;
		gchar *key;

		if (item == NULL || !launch_media_parse_ref(launch_item_get_provider_ref(item), &server_id, NULL))
			continue;
		key = library_key(server_id, library_id);
		g_hash_table_replace(counts, key, GUINT_TO_POINTER(GPOINTER_TO_UINT(g_hash_table_lookup(counts, key)) + 1));
	}
	for (i = 0; i < libraries->len; i++)
	{
		LaunchMediaLibrary *library = g_ptr_array_index(libraries, i);
		g_autofree gchar *key = library_key(library->server_id, library->id);

		library->items = GPOINTER_TO_UINT(g_hash_table_lookup(counts, key));
	}
	return libraries;
}

/**
 * launch_media_manager_find_library:
 * @self: a #LaunchMediaManager
 * @server: a server (id or name)
 * @library: one of its libraries (id or name, any case)
 *
 * Returns: (transfer full) (nullable): the library, with its item count;
 *   %NULL when unknown or when two libraries share the name
 */
LaunchMediaLibrary *
launch_media_manager_find_library(
	LaunchMediaManager *self,
	const gchar        *server,
	const gchar        *library
){
	g_autoptr(GPtrArray) libraries = NULL;
	LaunchMediaLibrary *found = NULL;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), NULL);
	if (server == NULL || library == NULL)
		return NULL;
	libraries = launch_media_manager_list_libraries(self, server);
	/* the id first, then a unique name */
	for (i = 0; i < libraries->len; i++)
	{
		LaunchMediaLibrary *candidate = g_ptr_array_index(libraries, i);

		if (g_strcmp0(candidate->id, library) == 0)
			return launch_media_library_copy(candidate);
	}
	for (i = 0; i < libraries->len; i++)
	{
		LaunchMediaLibrary *candidate = g_ptr_array_index(libraries, i);

		if (g_ascii_strcasecmp(candidate->name, library) != 0)
			continue;
		if (found != NULL)
		{
			launch_media_library_free(found);
			return NULL;
		}
		found = launch_media_library_copy(candidate);
	}
	return found;
}

/**
 * launch_media_manager_get_item_library:
 * @self: a #LaunchMediaManager
 * @item: a library item
 *
 * Returns: (transfer full) (nullable): the id of the server library a
 *   media item came from (its server is in its reference); %NULL for
 *   other items and for media synced before libraries were known
 */
gchar *
launch_media_manager_get_item_library(
	LaunchMediaManager *self,
	LaunchItem         *item
){
	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), NULL);
	g_return_val_if_fail(LAUNCH_IS_ITEM(item), NULL);
	return g_strdup(g_hash_table_lookup(item_libraries(self), launch_item_get_id(item)));
}

/**
 * launch_media_manager_set_library_in_all_items:
 * @self: a #LaunchMediaManager
 * @server: a server (id or name)
 * @library: one of its libraries (id or name)
 * @in_all_items: whether its items show in "All items"
 * @error: return location for a #GError
 *
 * A library kept out of All items still has its items: its own view, its
 * server's, searches and queries show them.
 *
 * Returns: %TRUE on success; %LAUNCH_ERROR_NOT_FOUND for an unknown server
 *   or library
 */
gboolean
launch_media_manager_set_library_in_all_items(
	LaunchMediaManager  *self,
	const gchar         *server,
	const gchar         *library,
	gboolean             in_all_items,
	GError             **error
){
	g_autoptr(LaunchMediaLibrary) found = NULL;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), FALSE);
	found = launch_media_manager_find_library(self, server, library);
	if (found == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no library \"%s\" on media server \"%s\"",
		            library != NULL ? library : "", server != NULL ? server : "");
		return FALSE;
	}
	if (!launch_library_set_media_library_in_all_items(self->library, found->server_id, found->id, in_all_items,
	                                                   error))
		return FALSE;
	g_clear_pointer(&self->hidden_libraries, g_hash_table_unref);
	g_signal_emit(self, signals[SIGNAL_LIBRARIES_CHANGED], 0);
	return TRUE;
}

/**
 * launch_media_manager_item_in_all_items:
 * @self: a #LaunchMediaManager
 * @item: a library item
 *
 * Returns: %FALSE for a media item whose server library is switched out
 *   of "All items"; %TRUE otherwise
 */
gboolean
launch_media_manager_item_in_all_items(
	LaunchMediaManager *self,
	LaunchItem         *item
){
	g_autofree gchar *server_id = NULL;
	g_autofree gchar *key = NULL;
	GHashTable *hidden;
	const gchar *library_id;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), TRUE);
	g_return_val_if_fail(LAUNCH_IS_ITEM(item), TRUE);
	hidden = hidden_libraries(self);
	if (g_hash_table_size(hidden) == 0 || !launch_media_manager_owns_item(self, item))
		return TRUE;
	library_id = g_hash_table_lookup(item_libraries(self), launch_item_get_id(item));
	if (library_id == NULL || !launch_media_parse_ref(launch_item_get_provider_ref(item), &server_id, NULL))
		return TRUE;
	key = library_key(server_id, library_id);
	return !g_hash_table_contains(hidden, key);
}

/* -- sync ----------------------------------------------------------------------- */

/* one server's part of a sync: filled on the worker, merged on the main context */
typedef struct
{
	LaunchMediaBackend *backend;
	LaunchMediaServer  *server;
	gchar              *token;
	gint64              since;    /* 0: everything (a full sync) */
	gint64              started;  /* real time the listing began, Unix seconds */
	GPtrArray          *results;  /* LaunchScanResult, references prefixed */
	GPtrArray          *art;      /* ArtWant: pictures not in the cache yet */
	GPtrArray          *libraries; /* LaunchMediaLibrary the server lists now */
	gchar             **image_headers; /* for downloading them (may hold the token) */
	GError             *error;
} SyncJob;

/* one picture to download for an item, after the sync stored the item */
typedef struct
{
	gchar             *ref;   /* the item's provider reference (prefixed) */
	LaunchArtworkKind  kind;
	gchar             *url;
	gchar             *path;  /* the cached file, once downloaded */
} ArtWant;

/* a server's pictures still to download */
typedef struct
{
	LaunchMediaServer  *server;
	gchar             **headers;
	GPtrArray          *wants;  /* ArtWant */
} ArtBatch;

/* request headers may carry a token: wiped before they are freed */
static void
headers_free(
	gchar **headers
){
	guint i;

	for (i = 0; headers != NULL && headers[i] != NULL; i++)
		memset(headers[i], 0, strlen(headers[i]));
	g_strfreev(headers);
}

static void
art_want_free(
	gpointer data
){
	ArtWant *want = data;

	if (want == NULL)
		return;
	g_free(want->ref);
	g_free(want->url);
	g_free(want->path);
	g_free(want);
}

static void
art_batch_free(
	gpointer data
){
	ArtBatch *batch = data;

	launch_media_server_free(batch->server);
	headers_free(batch->headers);
	g_ptr_array_unref(batch->wants);
	g_free(batch);
}

typedef struct
{
	GPtrArray *jobs;
	gboolean   full;
	guint      added;
	guint      updated;
	guint      removed;
	/* the merge, which may run in slices (see sync_merge_step()) */
	guint      job_index;     /* the job being merged */
	guint      result_index;  /* its next scan result */
	guint      job_added;
	guint      job_updated;
	guint      failed;        /* jobs that failed */
	GString   *failures;      /* their messages */
	GError    *first;         /* the first failure (its code is kept) */
} SyncData;

static void
sync_job_free(
	gpointer data
){
	SyncJob *job = data;

	g_clear_object(&job->backend);
	launch_media_server_free(job->server);
	if (job->token != NULL)
		memset(job->token, 0, strlen(job->token));
	g_free(job->token);
	g_clear_pointer(&job->results, g_ptr_array_unref);
	g_clear_pointer(&job->art, g_ptr_array_unref);
	g_clear_pointer(&job->libraries, g_ptr_array_unref);
	headers_free(job->image_headers);
	g_clear_error(&job->error);
	g_free(job);
}

static void
sync_data_free(
	gpointer data
){
	SyncData *sync = data;

	g_ptr_array_unref(sync->jobs);
	if (sync->failures != NULL)
		g_string_free(sync->failures, TRUE);
	g_clear_error(&sync->first);
	g_free(sync);
}

/* the jobs of a sync, chosen on the main context (tokens are read here) */
static SyncData *
sync_prepare(
	LaunchMediaManager  *self,
	const gchar         *server_id,
	gboolean             full,
	GError             **error
){
	g_autoptr(GPtrArray) servers = NULL;
	SyncData *sync;
	guint i;

	if (!self->config->media.enabled)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_SUPPORTED, "media servers are turned off (media.enabled)");
		return NULL;
	}
	if (server_id != NULL)
	{
		LaunchMediaServer *one = launch_media_manager_find_server(self, server_id);

		if (one == NULL)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no media server \"%s\"", server_id);
			return NULL;
		}
		servers = g_ptr_array_new_with_free_func((GDestroyNotify)launch_media_server_free);
		g_ptr_array_add(servers, one);
	}
	else
		servers = launch_library_list_media_servers(self->library, NULL);

	sync = g_new0(SyncData, 1);
	sync->full = full;
	sync->jobs = g_ptr_array_new_with_free_func(sync_job_free);
	for (i = 0; i < servers->len; i++)
	{
		LaunchMediaServer *server = g_ptr_array_index(servers, i);
		LaunchMediaBackend *backend = launch_media_manager_get_backend(self, server->backend);
		SyncJob *job;

		/* naming a server syncs it even when it or its backend is off */
		if (server_id == NULL && (!server->enabled || backend == NULL ||
		                          !launch_service_is_provider_enabled(self->service, server->backend)))
			continue;
		job = g_new0(SyncJob, 1);
		job->server = launch_media_server_copy(server);
		job->backend = backend != NULL ? g_object_ref(backend) : NULL;
		if (backend == NULL)
			server_backend(self, server, &job->error);
		else
			job->token = server_token(server, &job->error);
		/* a little overlap: changes made while the last sync ran are seen;
		 * a server whose libraries are not known yet (synced by an older
		 * version) is listed whole once, so every item learns its library */
		{
			g_autoptr(GPtrArray) known = launch_library_list_media_libraries(self->library, server->id);

			job->since = full || server->last_sync == 0 || known->len == 0
			             ? 0 : MAX(server->last_sync - SYNC_SLACK, 1);
		}
		g_ptr_array_add(sync->jobs, job);
	}
	return sync;
}

/* downloads one picture into the art cache; the local path, or NULL */
static gchar *
fetch_art(
	SoupSession          *session,
	const gchar          *url,
	const gchar * const  *headers,
	GCancellable         *cancellable
){
	g_autoptr(GError) error = NULL;
	gchar *path;

	if (url == NULL)
		return NULL;
	/* the URL holds no token (that is a header), so it is the cache key */
	path = launch_art_cache_fetch_full(G_OBJECT(session), url, headers, NULL, cancellable, &error);
	if (path == NULL)
		g_debug("media artwork %s: %s", url, error->message);
	return path;
}

/* a picture of a scan result: the cached file when it was downloaded
 * before, else NULL and the URL set aside for after the merge (a sync
 * never waits for artwork) */
static void
take_art(
	SyncJob            *job,
	const gchar        *ref,
	gchar             **slot,
	LaunchArtworkKind   kind
){
	ArtWant *want;
	gchar *cached;

	if (*slot == NULL)
		return;
	/* the URL holds no token (that is a header), so it is the cache key */
	cached = launch_art_cache_get_path(*slot);
	if (cached != NULL)
	{
		g_free(*slot);
		*slot = cached;
		return;
	}
	want = g_new0(ArtWant, 1);
	want->ref = g_strdup(ref);
	want->kind = kind;
	want->url = g_steal_pointer(slot);
	g_ptr_array_add(job->art, want);
}

/* a title for an entry the server names with nothing but spaces
 * (mis-tagged music, mostly): "<artist> — untitled album", or "Untitled
 * movie"; such items would otherwise sort first, as blank rows */
static void
fill_blank_title(
	LaunchScanResult *result
){
	g_autofree gchar *trimmed = g_strstrip(g_strdup(result->title != NULL ? result->title : ""));
	const gchar *artist;
	const gchar *kind;

	if (*trimmed != '\0')
		return;
	artist = result->fields != NULL ? g_hash_table_lookup(result->fields, "artist") : NULL;
	kind = result->kind == LAUNCH_ITEM_KIND_ALBUM ? "album"
	       : result->kind == LAUNCH_ITEM_KIND_SHOW ? "show" : "movie";
	g_free(result->title);
	if (artist != NULL && *artist != '\0')
		result->title = g_strdup_printf("%s \xe2\x80\x94 untitled %s", artist, kind);
	else
		result->title = g_strdup_printf("Untitled %s", kind);
}

/* the worker: list each server; artwork comes later (art_pump()) */
static void
sync_fetch(
	SyncData     *sync,
	GCancellable *cancellable
){
	guint i;

	for (i = 0; i < sync->jobs->len; i++)
	{
		SyncJob *job = g_ptr_array_index(sync->jobs, i);
		guint r;

		if (job->error != NULL)
			continue;
		job->started = g_get_real_time() / G_USEC_PER_SEC;
		/* the libraries first: a server that cannot list them fails here */
		job->libraries = launch_media_backend_list_libraries(job->backend, job->server, job->token, cancellable,
		                                                     &job->error);
		if (job->libraries == NULL)
		{
			if (job->error == NULL)
				g_set_error(&job->error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "the libraries could not be listed");
			continue;
		}
		for (r = 0; r < job->libraries->len; r++)
		{
			LaunchMediaLibrary *library = g_ptr_array_index(job->libraries, r);

			g_free(library->server_id);
			library->server_id = g_strdup(job->server->id);
		}
		job->results = launch_media_backend_scan(job->backend, job->server, job->token, job->since, cancellable,
		                                         &job->error);
		if (job->results == NULL)
		{
			if (job->error == NULL)
				g_set_error(&job->error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "the scan returned nothing");
			continue;
		}
		job->art = g_ptr_array_new_with_free_func(art_want_free);
		job->image_headers = launch_media_backend_get_image_headers(job->backend, job->server, job->token);
		for (r = 0; r < job->results->len; r++)
		{
			LaunchScanResult *result = g_ptr_array_index(job->results, r);
			gchar *prefixed = g_strdup_printf("%s:%s", job->server->id, result->provider_ref);

			g_free(result->provider_ref);
			result->provider_ref = prefixed;
			launch_scan_result_set_field(result, "server", job->server->name);
			fill_blank_title(result);
			take_art(job, prefixed, &result->cover, LAUNCH_ARTWORK_COVER);
			take_art(job, prefixed, &result->hero, LAUNCH_ARTWORK_HERO);
			take_art(job, prefixed, &result->logo, LAUNCH_ARTWORK_LOGO);
		}
	}
}

/* -- artwork after a sync ------------------------------------------------------- */

/* a step of artwork: one server's next pictures, downloaded together */
typedef struct
{
	LaunchMediaServer  *server;
	gchar             **headers;
	GPtrArray          *wants;      /* ArtWant */
	gint                next;       /* the next want a worker takes (atomic) */
	GCancellable       *cancellable;
} ArtChunk;

static void
art_chunk_free(
	gpointer data
){
	ArtChunk *chunk = data;

	launch_media_server_free(chunk->server);
	headers_free(chunk->headers);
	g_ptr_array_unref(chunk->wants);
	g_clear_object(&chunk->cancellable);
	g_free(chunk);
}

/* a sync's pictures join the queue; a URL already queued is skipped */
static void
art_enqueue(
	LaunchMediaManager *self,
	SyncJob            *job
){
	ArtBatch *batch;
	guint i;

	if (job->art == NULL || job->art->len == 0)
		return;
	batch = g_new0(ArtBatch, 1);
	batch->server = launch_media_server_copy(job->server);
	batch->headers = g_strdupv(job->image_headers);
	batch->wants = g_ptr_array_new_with_free_func(art_want_free);
	for (i = 0; i < job->art->len; i++)
	{
		ArtWant *want = g_ptr_array_index(job->art, i);

		if (g_hash_table_contains(self->art_wanted, want->url))
			continue;
		/* moved to the batch: the job's slot is left empty */
		g_hash_table_add(self->art_wanted, g_strdup(want->url));
		g_ptr_array_add(batch->wants, want);
		job->art->pdata[i] = NULL;
	}
	if (batch->wants->len == 0)
	{
		art_batch_free(batch);
		return;
	}
	g_queue_push_tail(self->art_queue, batch);
}

/* how many pictures are still queued */
static guint
art_remaining(
	LaunchMediaManager *self
){
	GList *link;
	guint n = 0;

	for (link = self->art_queue->head; link != NULL; link = link->next)
		n += ((ArtBatch *)link->data)->wants->len;
	return n;
}

/* the next step: up to ART_CHUNK pictures of the oldest server, or NULL */
static ArtChunk *
art_take_chunk(
	LaunchMediaManager *self
){
	ArtBatch *batch = g_queue_peek_head(self->art_queue);
	ArtChunk *chunk;
	guint n;
	guint i;

	if (batch == NULL)
		return NULL;
	chunk = g_new0(ArtChunk, 1);
	chunk->server = launch_media_server_copy(batch->server);
	chunk->headers = g_strdupv(batch->headers);
	chunk->wants = g_ptr_array_new_with_free_func(art_want_free);
	chunk->cancellable = g_object_ref(self->art_cancellable);
	n = MIN(batch->wants->len, ART_CHUNK);
	for (i = 0; i < n; i++)
		g_ptr_array_add(chunk->wants, g_ptr_array_steal_index(batch->wants, 0));
	if (batch->wants->len == 0)
		art_batch_free(g_queue_pop_head(self->art_queue));
	return chunk;
}

/* one download thread: takes wants until none is left (its own session:
 * a synchronous #SoupSession belongs to one thread) */
static gpointer
art_worker(
	gpointer data
){
	ArtChunk *chunk = data;
	g_autoptr(SoupSession) session = launch_media_http_session(chunk->server);
	gint i;

	while ((i = g_atomic_int_add(&chunk->next, 1)) < (gint)chunk->wants->len)
	{
		ArtWant *want = g_ptr_array_index(chunk->wants, i);

		if (g_cancellable_is_cancelled(chunk->cancellable))
			break;
		want->path = fetch_art(session, want->url, (const gchar * const *)chunk->headers, chunk->cancellable);
	}
	return NULL;
}

/* downloads a step's pictures, ART_WORKERS at a time; blocks until done */
static void
art_download(
	ArtChunk *chunk
){
	GThread *threads[ART_WORKERS];
	guint n = MIN((guint)ART_WORKERS, chunk->wants->len);
	guint i;

	for (i = 0; i < n; i++)
		threads[i] = g_thread_new("launch-media-art", art_worker, chunk);
	for (i = 0; i < n; i++)
		g_thread_join(threads[i]);
}

/* on the main context: records a downloaded step on its items (a picture
 * the user chose is kept: launch_library_set_artwork() sees to that) */
static void
art_store(
	LaunchMediaManager *self,
	ArtChunk           *chunk
){
	guint stored = 0;
	guint i;

	for (i = 0; i < chunk->wants->len; i++)
	{
		ArtWant *want = g_ptr_array_index(chunk->wants, i);
		LaunchItem *item;

		g_hash_table_remove(self->art_wanted, want->url);
		if (want->path == NULL)
			continue;
		item = launch_library_find_item(self->library, chunk->server->backend, want->ref);
		if (item == NULL)
			continue;
		if (launch_library_set_artwork(self->library, launch_item_get_id(item), want->kind, want->path, NULL,
		                               chunk->server->backend, NULL))
			stored++;
	}
	g_signal_emit(self, signals[SIGNAL_ARTWORK_FETCHED], 0, chunk->server->id, stored, art_remaining(self));
}

static void art_pump(LaunchMediaManager *self);

static void
art_thread(
	GTask        *task,
	gpointer      source,
	gpointer      task_data,
	GCancellable *cancellable
){
	(void)source;
	(void)cancellable;
	art_download(task_data);
	g_task_return_boolean(task, TRUE);
}

/* a step is downloaded: store it, then the next one */
static void
on_art_downloaded(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	LaunchMediaManager *self = LAUNCH_MEDIA_MANAGER(source);
	ArtChunk *chunk = g_task_get_task_data(G_TASK(result));

	(void)user_data;
	self->art_running = FALSE;
	/* disposed meanwhile: the next sync fetches what is missing */
	if (self->library == NULL || g_cancellable_is_cancelled(chunk->cancellable))
		return;
	art_store(self, chunk);
	art_pump(self);
}

/* downloads queued artwork in the background, a step at a time */
static void
art_pump(
	LaunchMediaManager *self
){
	g_autoptr(GTask) task = NULL;
	ArtChunk *chunk;

	if (self->art_running || self->art_queue == NULL)
		return;
	chunk = art_take_chunk(self);
	if (chunk == NULL)
		return;
	self->art_running = TRUE;
	task = g_task_new(self, NULL, on_art_downloaded, NULL);
	g_task_set_task_data(task, chunk, art_chunk_free);
	g_task_run_in_thread(task, art_thread);
}

/* the blocking variant, for command-line tools: everything queued, now */
static void
art_drain(
	LaunchMediaManager *self
){
	ArtChunk *chunk;

	/* a background step in flight owns its own pictures: only the rest */
	while ((chunk = art_take_chunk(self)) != NULL)
	{
		art_download(chunk);
		art_store(self, chunk);
		art_chunk_free(chunk);
	}
}

/**
 * launch_media_manager_is_fetching_artwork:
 * @self: a #LaunchMediaManager
 *
 * A sync stores its items at once and downloads their artwork afterwards
 * (see #LaunchMediaManager::artwork-fetched).
 *
 * Returns: whether artwork is still downloading or queued
 */
gboolean
launch_media_manager_is_fetching_artwork(
	LaunchMediaManager *self
){
	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), FALSE);
	return self->art_running || !g_queue_is_empty(self->art_queue);
}

/* the value of a scan field, or NULL */
static const gchar *
result_field(
	LaunchScanResult *result,
	const gchar      *key
){
	return result->fields != NULL ? g_hash_table_lookup(result->fields, key) : NULL;
}

/* a watched item is completed; one in progress is playing (statuses the
 * user chose themselves, abandoned or wishlist, are left alone) */
static void
apply_status(
	LaunchMediaManager *self,
	LaunchItem         *item,
	LaunchScanResult   *result
){
	g_autoptr(GError) error = NULL;
	LaunchItemStatus status = launch_item_get_status(item);
	gboolean played = g_strcmp0(result_field(result, "media_played"), "true") == 0;
	gint64 position = result_field(result, "media_position") != NULL
	                  ? g_ascii_strtoll(result_field(result, "media_position"), NULL, 10) : 0;
	LaunchItemStatus wanted = status;

	if (played && (status == LAUNCH_ITEM_STATUS_NONE || status == LAUNCH_ITEM_STATUS_BACKLOG ||
	               status == LAUNCH_ITEM_STATUS_PLAYING))
		wanted = LAUNCH_ITEM_STATUS_COMPLETED;
	else if (!played && position > 0 && (status == LAUNCH_ITEM_STATUS_NONE || status == LAUNCH_ITEM_STATUS_BACKLOG))
		wanted = LAUNCH_ITEM_STATUS_PLAYING;
	if (wanted == status)
		return;
	launch_item_set_status(item, wanted);
	if (!launch_library_save_item(self->library, item, &error))
		g_debug("media: cannot set the status of %s: %s", launch_item_get_title(item), error->message);
}

/* the end of a job's merge: prune (full listings), status, sync time */
static gboolean
sync_merge_job_finish(
	LaunchMediaManager  *self,
	SyncData            *sync,
	SyncJob             *job,
	GError             **error
){
	g_autoptr(LaunchMediaServer) current = NULL;
	guint removed = 0;
	guint i;

	/* the items are stored: their missing artwork is downloaded next */
	art_enqueue(self, job);

	/* the server's libraries as it lists them now (your switches kept) */
	if (job->libraries != NULL)
	{
		g_autoptr(GError) local = NULL;

		if (!launch_library_store_media_libraries(self->library, job->server->id, job->libraries, &local))
			g_message("media: cannot store the libraries of %s: %s", job->server->name, local->message);
	}
	g_clear_pointer(&self->item_library, g_hash_table_unref);
	g_clear_pointer(&self->hidden_libraries, g_hash_table_unref);

	/* a full listing is the whole server: what it lacks is gone */
	if (job->since == 0)
	{
		g_autoptr(GHashTable) present = g_hash_table_new(g_str_hash, g_str_equal);
		g_autoptr(GPtrArray) items = server_items(self, job->server);

		for (i = 0; i < job->results->len; i++)
			g_hash_table_add(present, ((LaunchScanResult *)g_ptr_array_index(job->results, i))->provider_ref);
		for (i = 0; i < items->len; i++)
		{
			LaunchItem *item = g_ptr_array_index(items, i);
			g_autoptr(GError) local = NULL;

			if (g_hash_table_contains(present, launch_item_get_provider_ref(item)))
				continue;
			if (launch_library_remove_item(self->library, launch_item_get_id(item), &local))
				removed++;
			else
				g_message("media: cannot remove %s: %s", launch_item_get_title(item), local->message);
		}
		sync->removed += removed;
	}
	g_signal_emit(self, signals[SIGNAL_SYNCED], 0, job->server->id, sync->job_added, sync->job_updated, removed);

	/* remember when this listing began: the next sync asks from there */
	current = launch_library_get_media_server(self->library, job->server->id);
	if (current != NULL)
	{
		current->last_sync = job->started;
		if (!launch_library_update_media_server(self->library, current, error))
			return FALSE;
	}
	return TRUE;
}

/* a job failed: remembered, and the merge goes on with the next one */
static void
sync_merge_fail(
	SyncData *sync,
	GError   *error
){
	if (sync->failures == NULL)
		sync->failures = g_string_new(NULL);
	sync->failed++;
	g_string_append_printf(sync->failures, "%s%s", sync->failures->len > 0 ? "; " : "", error->message);
	if (sync->first == NULL)
		sync->first = g_error_copy(error);
}

/*
 * merges up to @budget scan results into the library (G_MAXUINT: all of
 * them); TRUE once every job is merged.  The window merges a large sync
 * in slices from an idle source, so it never stops answering for long.
 */
static gboolean
sync_merge_step(
	LaunchMediaManager *self,
	SyncData           *sync,
	guint               budget
){
	while (sync->job_index < sync->jobs->len && budget > 0)
	{
		SyncJob *job = g_ptr_array_index(sync->jobs, sync->job_index);
		g_autoptr(GError) error = NULL;
		g_autoptr(GPtrArray) slice = NULL;
		guint end;
		guint added = 0;
		guint updated = 0;
		guint i;

		if (job->error != NULL)
		{
			g_prefix_error(&job->error, "%s: ", job->server->name);
			sync_merge_fail(sync, job->error);
			sync->job_index++;
			continue;
		}

		/* removed while it was being listed: nothing of it comes back */
		if (sync->result_index == 0)
		{
			g_autoptr(LaunchMediaServer) still = launch_library_get_media_server(self->library, job->server->id);

			if (still == NULL)
			{
				sync->job_index++;
				continue;
			}
		}

		/* the next slice of this job: stored, then its watched state */
		end = MIN(job->results->len, sync->result_index + MIN(budget, job->results->len - sync->result_index));
		slice = g_ptr_array_new();
		for (i = sync->result_index; i < end; i++)
			g_ptr_array_add(slice, g_ptr_array_index(job->results, i));
		if (slice->len > 0 &&
		    !launch_library_merge_scan(self->library, job->server->backend, slice, &added, &updated, &error))
		{
			g_prefix_error(&error, "%s: ", job->server->name);
			sync_merge_fail(sync, error);
			sync->job_index++;
			sync->result_index = 0;
			sync->job_added = sync->job_updated = 0;
			continue;
		}
		for (i = 0; i < slice->len; i++)
		{
			LaunchScanResult *result = g_ptr_array_index(slice, i);
			LaunchItem *item = launch_library_find_item(self->library, job->server->backend, result->provider_ref);

			if (item != NULL)
				apply_status(self, item, result);
		}
		sync->added += added;
		sync->updated += updated;
		sync->job_added += added;
		sync->job_updated += updated;
		budget = budget == G_MAXUINT ? budget : budget - slice->len;
		sync->result_index = end;
		if (sync->result_index < job->results->len)
			continue;

		/* the whole job is in */
		if (!sync_merge_job_finish(self, sync, job, &error))
			sync_merge_fail(sync, error);
		sync->job_index++;
		sync->result_index = 0;
		sync->job_added = sync->job_updated = 0;
	}
	return sync->job_index >= sync->jobs->len;
}

/* after the last step: an error only when every server failed */
static gboolean
sync_merge_end(
	LaunchMediaManager  *self,
	SyncData            *sync,
	GError             **error
){
	g_clear_pointer(&self->continue_cache, g_ptr_array_unref);
	if (sync->jobs->len > 0)
	{
		g_signal_emit(self, signals[SIGNAL_CONTINUE_CHANGED], 0);
		g_signal_emit(self, signals[SIGNAL_LIBRARIES_CHANGED], 0);
	}
	if (sync->failed > 0 && sync->failed == sync->jobs->len)
	{
		/* keep the first failure's code (AUTH tells the caller to sign in) */
		g_set_error_literal(error, sync->first->domain, sync->first->code, sync->failures->str);
		return FALSE;
	}
	if (sync->failed > 0)
		g_message("media sync: %s", sync->failures->str);
	return TRUE;
}

/* merges every job at once (the blocking sync) */
static gboolean
sync_merge(
	LaunchMediaManager  *self,
	SyncData            *sync,
	GError             **error
){
	sync_merge_step(self, sync, G_MAXUINT);
	return sync_merge_end(self, sync, error);
}

/**
 * launch_media_manager_sync:
 * @self: a #LaunchMediaManager
 * @server_id: (nullable): one server (by id or name, even a disabled
 *   one), or every enabled server
 * @full: list everything and remove what a server no longer has, instead
 *   of only what changed since the last sync
 * @cancellable: (nullable): a #GCancellable
 * @added: (out) (optional): new items
 * @updated: (out) (optional): changed items
 * @removed: (out) (optional): removed items
 * @error: return location for a #GError
 *
 * Syncs blocking the calling (main) thread: for command-line tools.
 * Clients use launch_media_manager_sync_async().  The items are stored
 * as soon as the servers have listed them; their artwork is downloaded
 * after (several pictures at once) and is in the library when this
 * returns.
 *
 * Returns: %TRUE unless every server failed
 */
gboolean
launch_media_manager_sync(
	LaunchMediaManager  *self,
	const gchar         *server_id,
	gboolean             full,
	GCancellable        *cancellable,
	guint               *added,
	guint               *updated,
	guint               *removed,
	GError             **error
){
	SyncData *sync;
	gboolean ok;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), FALSE);
	sync = sync_prepare(self, server_id, full, error);
	if (sync == NULL)
		return FALSE;
	sync_fetch(sync, cancellable);
	ok = sync_merge(self, sync, error);
	art_drain(self);
	if (added != NULL)
		*added = sync->added;
	if (updated != NULL)
		*updated = sync->updated;
	if (removed != NULL)
		*removed = sync->removed;
	sync_data_free(sync);
	return ok;
}

static void
sync_thread(
	GTask        *task,
	gpointer      source,
	gpointer      task_data,
	GCancellable *cancellable
){
	(void)source;
	sync_fetch(task_data, cancellable);
	g_task_return_boolean(task, TRUE);
}

/* a sync asked for while another ran: started when that one is merged */
typedef struct
{
	gchar    *server_id;
	gboolean  full;
	GTask    *outer;
} QueuedSync;

static void
queued_sync_free(
	gpointer data
){
	QueuedSync *queued = data;

	g_free(queued->server_id);
	/* never started (the manager went away): the caller still hears back */
	if (queued->outer != NULL)
	{
		g_task_return_new_error(queued->outer, G_IO_ERROR, G_IO_ERROR_CANCELLED, "the media manager was disposed");
		g_object_unref(queued->outer);
	}
	g_free(queued);
}

static void on_sync_fetched(GObject *source, GAsyncResult *result, gpointer user_data);

/* lists the servers on a worker for @outer (which it takes); FALSE when
 * nothing could start, @outer then has its error */
static gboolean
sync_start(
	LaunchMediaManager *self,
	const gchar        *server_id,
	gboolean            full,
	GTask              *outer
){
	g_autoptr(GTask) worker = NULL;
	g_autoptr(GError) error = NULL;
	SyncData *sync;

	sync = sync_prepare(self, server_id, full, &error);
	if (sync == NULL)
	{
		g_task_return_error(outer, g_steal_pointer(&error));
		g_object_unref(outer);
		return FALSE;
	}
	self->syncing = TRUE;
	worker = g_task_new(self, g_task_get_cancellable(outer), on_sync_fetched, outer);
	g_task_set_task_data(worker, sync, sync_data_free);
	g_task_run_in_thread(worker, sync_thread);
	return TRUE;
}

/* the next queued sync, if any (skipping those that cannot start) */
static void
sync_next(
	LaunchMediaManager *self
){
	QueuedSync *queued;

	while (!self->syncing && (queued = g_queue_pop_head(self->sync_queue)) != NULL)
	{
		GTask *outer = g_steal_pointer(&queued->outer);

		sync_start(self, queued->server_id, queued->full, outer);
		queued_sync_free(queued);
	}
}

/* a fetched sync being merged on the main context, a slice per idle */
typedef struct
{
	LaunchMediaManager *self;
	GTask              *worker;  /* owns the SyncData */
	GTask              *outer;   /* the caller's */
} MergeIdle;

static void
merge_idle_free(
	gpointer data
){
	MergeIdle *merge = data;

	g_object_unref(merge->self);
	g_object_unref(merge->worker);
	g_clear_object(&merge->outer);
	g_free(merge);
}

/* one slice; at the end: start the artwork and the next queued sync, then
 * finish the caller's task (whose callback may ask again: that request
 * queues behind the one started here) */
static gboolean
on_merge_idle(
	gpointer user_data
){
	MergeIdle *merge = user_data;
	LaunchMediaManager *self = merge->self;
	SyncData *sync = g_task_get_task_data(merge->worker);
	g_autoptr(GTask) outer = NULL;
	g_autoptr(GError) error = NULL;
	guint *counts;

	/* disposed meanwhile: nothing to merge into */
	if (self->library == NULL)
	{
		self->syncing = FALSE;
		g_task_return_new_error(merge->outer, G_IO_ERROR, G_IO_ERROR_CANCELLED, "the media manager was disposed");
		return G_SOURCE_REMOVE;
	}
	if (!sync_merge_step(self, sync, MERGE_SLICE))
		return G_SOURCE_CONTINUE;

	outer = g_steal_pointer(&merge->outer);
	self->syncing = FALSE;
	if (!sync_merge_end(self, sync, &error))
	{
		art_pump(self);
		sync_next(self);
		g_task_return_error(outer, g_steal_pointer(&error));
		return G_SOURCE_REMOVE;
	}
	art_pump(self);
	sync_next(self);
	counts = g_new0(guint, 3);
	counts[0] = sync->added;
	counts[1] = sync->updated;
	counts[2] = sync->removed;
	g_task_return_pointer(outer, counts, g_free);
	return G_SOURCE_REMOVE;
}

/* back on the main context with the listings: merge them in slices */
static void
on_sync_fetched(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	LaunchMediaManager *self = LAUNCH_MEDIA_MANAGER(source);
	g_autoptr(GTask) outer = user_data;
	g_autoptr(GError) error = NULL;
	MergeIdle *merge;

	if (!g_task_propagate_boolean(G_TASK(result), &error))
	{
		self->syncing = FALSE;
		sync_next(self);
		g_task_return_error(outer, g_steal_pointer(&error));
		return;
	}
	merge = g_new0(MergeIdle, 1);
	merge->self = g_object_ref(self);
	merge->worker = g_object_ref(G_TASK(result));
	merge->outer = g_steal_pointer(&outer);
	/* on the context the caller's task returns to (this callback's) */
	{
		g_autoptr(GSource) idle = g_idle_source_new();

		g_source_set_priority(idle, G_PRIORITY_DEFAULT_IDLE);
		g_source_set_callback(idle, on_merge_idle, merge, merge_idle_free);
		g_source_attach(idle, g_task_get_context(merge->outer));
	}
}

/**
 * launch_media_manager_sync_async:
 * @self: a #LaunchMediaManager
 * @server_id: (nullable): one server, or every enabled server
 * @full: a full sync (see launch_media_manager_sync())
 * @cancellable: (nullable): a #GCancellable
 * @callback: (scope async): called when merged
 * @user_data: data for @callback
 *
 * Lists the servers on a worker thread and merges on the main context.
 * @callback runs once the items are stored; their artwork keeps
 * downloading in the background (#LaunchMediaManager::artwork-fetched).
 * Asked for while another sync runs, this one starts when that one ends.
 */
void
launch_media_manager_sync_async(
	LaunchMediaManager  *self,
	const gchar         *server_id,
	gboolean             full,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	GTask *outer;

	g_return_if_fail(LAUNCH_IS_MEDIA_MANAGER(self));
	outer = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(outer, launch_media_manager_sync_async);
	if (self->syncing)
	{
		QueuedSync *queued = g_new0(QueuedSync, 1);

		queued->server_id = g_strdup(server_id);
		queued->full = full;
		queued->outer = outer;
		g_queue_push_tail(self->sync_queue, queued);
		return;
	}
	sync_start(self, server_id, full, outer);
}

/**
 * launch_media_manager_sync_finish:
 * @self: a #LaunchMediaManager
 * @result: the #GAsyncResult
 * @added: (out) (optional): new items
 * @updated: (out) (optional): changed items
 * @removed: (out) (optional): removed items
 * @error: return location for a #GError
 *
 * Returns: %TRUE unless every server failed
 */
gboolean
launch_media_manager_sync_finish(
	LaunchMediaManager  *self,
	GAsyncResult        *result,
	guint               *added,
	guint               *updated,
	guint               *removed,
	GError             **error
){
	guint *counts;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), FALSE);
	g_return_val_if_fail(g_task_is_valid(result, self), FALSE);
	counts = g_task_propagate_pointer(G_TASK(result), error);
	if (counts == NULL)
		return FALSE;
	if (added != NULL)
		*added = counts[0];
	if (updated != NULL)
		*updated = counts[1];
	if (removed != NULL)
		*removed = counts[2];
	g_free(counts);
	return TRUE;
}

/* a scheduled sync finished: failures are logged, nobody waits */
static void
on_scheduled_synced(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GError) error = NULL;

	(void)user_data;
	if (!launch_media_manager_sync_finish(LAUNCH_MEDIA_MANAGER(source), result, NULL, NULL, NULL, &error))
		g_message("media sync: %s", error->message);
}

/* the routine: incremental each tick, full once a day */
static gboolean
on_sync_timer(
	gpointer user_data
){
	LaunchMediaManager *self = user_data;
	gint64 now = g_get_real_time() / G_USEC_PER_SEC;
	gboolean full;
	g_autoptr(GPtrArray) servers = NULL;

	if (self->syncing || !self->config->media.enabled)
		return G_SOURCE_CONTINUE;
	servers = launch_library_list_media_servers(self->library, NULL);
	if (servers->len == 0)
		return G_SOURCE_CONTINUE;
	full = now - self->last_full >= FULL_SYNC_SECONDS;
	if (full)
		self->last_full = now;
	launch_media_manager_sync_async(self, NULL, full, NULL, on_scheduled_synced, NULL);
	return G_SOURCE_CONTINUE;
}

/* (re)arms the routine from media.sync_minutes */
static void
arm_sync_timer(
	LaunchMediaManager *self
){
	g_clear_handle_id(&self->sync_timer, g_source_remove);
	if (self->config->media.sync_minutes > 0)
		self->sync_timer = g_timeout_add_seconds((guint)self->config->media.sync_minutes * 60, on_sync_timer, self);
}

static void
on_media_config_changed(
	LaunchConfig *config,
	const gchar  *key,
	gpointer      user_data
){
	LaunchMediaManager *self = user_data;

	(void)config;
	if (g_strcmp0(key, "media.sync_minutes") == 0 && self->sync_timer != 0)
		arm_sync_timer(self);
}

/**
 * launch_media_manager_set_scheduled:
 * @self: a #LaunchMediaManager
 * @scheduled: run the sync routine in this process
 *
 * The primary instance syncs every `media.sync_minutes` (only what
 * changed) and once a day in full.
 */
void
launch_media_manager_set_scheduled(
	LaunchMediaManager *self,
	gboolean            scheduled
){
	g_return_if_fail(LAUNCH_IS_MEDIA_MANAGER(self));
	if (!scheduled)
	{
		g_clear_handle_id(&self->sync_timer, g_source_remove);
		return;
	}
	if (self->sync_timer != 0)
		return;
	self->last_full = g_get_real_time() / G_USEC_PER_SEC;
	arm_sync_timer(self);
	g_signal_handlers_disconnect_by_func(self->config, on_media_config_changed, self);
	g_signal_connect_object(self->config, "changed", G_CALLBACK(on_media_config_changed), self, 0);
}

/* -- browsing ------------------------------------------------------------------- */

/* one server's request, done on a worker: its backend, copy and token */
typedef struct
{
	LaunchMediaBackend *backend;
	LaunchMediaServer  *server;
	gchar              *token;
	gchar              *ref;
	gchar              *item_id;
	gboolean            played;
	GPtrArray          *entries;
	GError             *error;
} ServerWork;

static void
server_work_free(
	gpointer data
){
	ServerWork *work = data;

	g_clear_object(&work->backend);
	launch_media_server_free(work->server);
	if (work->token != NULL)
		memset(work->token, 0, strlen(work->token));
	g_free(work->token);
	g_free(work->ref);
	g_free(work->item_id);
	g_clear_pointer(&work->entries, g_ptr_array_unref);
	g_clear_error(&work->error);
	g_free(work);
}

/* the work for one stored server (main context: reads the token) */
static ServerWork *
server_work_new(
	LaunchMediaManager       *self,
	const LaunchMediaServer  *server,
	GError                  **error
){
	g_autofree gchar *token = NULL;
	LaunchMediaBackend *backend;
	ServerWork *work;

	backend = server_backend(self, server, error);
	if (backend == NULL || (token = server_token(server, error)) == NULL)
		return NULL;
	work = g_new0(ServerWork, 1);
	work->backend = g_object_ref(backend);
	work->server = launch_media_server_copy(server);
	work->token = g_steal_pointer(&token);
	return work;
}

/* the work for an item's server, with the item's entry id as @ref */
static ServerWork *
item_work_new(
	LaunchMediaManager  *self,
	LaunchItem          *item,
	const gchar         *ref,
	GError             **error
){
	g_autoptr(LaunchMediaServer) server = NULL;
	g_autofree gchar *own_ref = NULL;
	ServerWork *work;

	if (!launch_media_manager_owns_item(self, item))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "%s is not on a media server",
		            launch_item_get_title(item));
		return NULL;
	}
	server = launch_media_manager_get_item_server(self, item);
	if (server == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "the server of %s was removed",
		            launch_item_get_title(item));
		return NULL;
	}
	work = server_work_new(self, server, error);
	if (work == NULL)
		return NULL;
	launch_media_parse_ref(launch_item_get_provider_ref(item), NULL, &own_ref);
	work->ref = g_strdup(ref != NULL && *ref != '\0' ? ref : own_ref);
	work->item_id = g_strdup(launch_item_get_id(item));
	return work;
}

/* marks each entry with its server */
static void
tag_entries(
	GPtrArray   *entries,
	const gchar *server_id
){
	guint i;

	for (i = 0; entries != NULL && i < entries->len; i++)
	{
		LaunchMediaEntry *entry = g_ptr_array_index(entries, i);

		g_free(entry->server_id);
		entry->server_id = g_strdup(server_id);
	}
}

/* newest first; entries never played keep the servers' order */
static gint
compare_continue(
	gconstpointer a,
	gconstpointer b
){
	const LaunchMediaEntry *x = *(LaunchMediaEntry * const *)a;
	const LaunchMediaEntry *y = *(LaunchMediaEntry * const *)b;

	if (x->last_played != y->last_played)
		return x->last_played > y->last_played ? -1 : 1;
	return 0;
}

/* the worker of continue watching: every server, then one sorted list */
static GPtrArray *
continue_fetch(
	GPtrArray     *works,
	GCancellable  *cancellable,
	GError       **error
){
	g_autoptr(GString) failures = g_string_new(NULL);
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)launch_media_entry_free);
	guint failed = 0;
	guint i;

	for (i = 0; i < works->len; i++)
	{
		ServerWork *work = g_ptr_array_index(works, i);
		g_autoptr(GError) local = NULL;
		g_autoptr(GPtrArray) entries = NULL;
		guint e;

		entries = launch_media_backend_list_continue(work->backend, work->server, work->token, cancellable, &local);
		if (entries == NULL)
		{
			failed++;
			g_string_append_printf(failures, "%s%s: %s", failures->len > 0 ? "; " : "", work->server->name,
			                       local->message);
			continue;
		}
		tag_entries(entries, work->server->id);
		for (e = 0; e < entries->len; e++)
			g_ptr_array_add(out, launch_media_entry_copy(g_ptr_array_index(entries, e)));
	}
	if (failed > 0 && failed == works->len)
	{
		g_ptr_array_unref(out);
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_NETWORK, failures->str);
		return NULL;
	}
	if (failed > 0)
		g_message("continue watching: %s", failures->str);
	g_ptr_array_sort(out, compare_continue);
	return out;
}

/* the works for every enabled server that knows what to continue */
static GPtrArray *
continue_works(
	LaunchMediaManager *self
){
	g_autoptr(GPtrArray) servers = launch_library_list_media_servers(self->library, NULL);
	GPtrArray *works = g_ptr_array_new_with_free_func(server_work_free);
	guint i;

	for (i = 0; self->config->media.enabled && i < servers->len; i++)
	{
		LaunchMediaServer *server = g_ptr_array_index(servers, i);
		LaunchMediaBackend *backend = launch_media_manager_get_backend(self, server->backend);
		g_autoptr(GError) error = NULL;
		ServerWork *work;

		if (!server->enabled || backend == NULL ||
		    !(launch_media_backend_get_capabilities(backend) & LAUNCH_MEDIA_CAN_CONTINUE) ||
		    !launch_service_is_provider_enabled(self->service, server->backend))
			continue;
		work = server_work_new(self, server, &error);
		if (work == NULL)
		{
			g_message("continue watching: %s", error->message);
			continue;
		}
		g_ptr_array_add(works, work);
	}
	return works;
}

/* a copy of an entry list */
static GPtrArray *
copy_entries(
	GPtrArray *entries
){
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)launch_media_entry_free);
	guint i;

	for (i = 0; entries != NULL && i < entries->len; i++)
		g_ptr_array_add(out, launch_media_entry_copy(g_ptr_array_index(entries, i)));
	return out;
}

/* the cache, if still fresh */
static gboolean
continue_cache_fresh(
	LaunchMediaManager *self
){
	return self->continue_cache != NULL &&
	       g_get_monotonic_time() - self->continue_time <
	       (gint64)self->config->media.continue_minutes * 60 * G_USEC_PER_SEC;
}

/**
 * launch_media_manager_get_cached_continue:
 * @self: a #LaunchMediaManager
 *
 * The continue-watching list as last read, without asking any server.
 *
 * Returns: (transfer container) (element-type LaunchMediaEntry) (nullable):
 *   the entries, or %NULL when nothing was read yet
 */
GPtrArray *
launch_media_manager_get_cached_continue(
	LaunchMediaManager *self
){
	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), NULL);
	return self->continue_cache != NULL ? copy_entries(self->continue_cache) : NULL;
}

/**
 * launch_media_manager_list_continue:
 * @self: a #LaunchMediaManager
 * @refresh: ask the servers even when the cache is fresh
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * What to resume and what is next on every enabled server, newest first
 * (blocking: for command-line tools).
 *
 * Returns: (transfer container) (element-type LaunchMediaEntry) (nullable):
 *   the entries; an error only when every server failed
 */
GPtrArray *
launch_media_manager_list_continue(
	LaunchMediaManager  *self,
	gboolean             refresh,
	GCancellable        *cancellable,
	GError             **error
){
	g_autoptr(GPtrArray) works = NULL;
	GPtrArray *entries;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), NULL);
	if (!refresh && continue_cache_fresh(self))
		return copy_entries(self->continue_cache);
	works = continue_works(self);
	entries = continue_fetch(works, cancellable, error);
	if (entries == NULL)
		return NULL;
	g_clear_pointer(&self->continue_cache, g_ptr_array_unref);
	self->continue_cache = copy_entries(entries);
	self->continue_time = g_get_monotonic_time();
	return entries;
}

static void
continue_thread(
	GTask        *task,
	gpointer      source,
	gpointer      task_data,
	GCancellable *cancellable
){
	GError *error = NULL;
	GPtrArray *entries;

	(void)source;
	entries = continue_fetch(task_data, cancellable, &error);
	if (entries == NULL)
		g_task_return_error(task, error);
	else
		g_task_return_pointer(task, entries, (GDestroyNotify)g_ptr_array_unref);
}

/**
 * launch_media_manager_list_continue_async:
 * @self: a #LaunchMediaManager
 * @refresh: ask the servers even when the cache is fresh
 * @cancellable: (nullable): a #GCancellable
 * @callback: (scope async): called with the list
 * @user_data: data for @callback
 */
void
launch_media_manager_list_continue_async(
	LaunchMediaManager  *self,
	gboolean             refresh,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autoptr(GTask) task = NULL;

	g_return_if_fail(LAUNCH_IS_MEDIA_MANAGER(self));
	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, launch_media_manager_list_continue_async);
	if (!refresh && continue_cache_fresh(self))
	{
		g_task_return_pointer(task, copy_entries(self->continue_cache), (GDestroyNotify)g_ptr_array_unref);
		return;
	}
	g_task_set_task_data(task, continue_works(self), (GDestroyNotify)g_ptr_array_unref);
	g_task_run_in_thread(task, continue_thread);
}

/**
 * launch_media_manager_list_continue_finish:
 * @self: a #LaunchMediaManager
 * @result: the #GAsyncResult
 * @error: return location for a #GError
 *
 * Returns: (transfer container) (element-type LaunchMediaEntry) (nullable):
 *   the entries, newest first
 */
GPtrArray *
launch_media_manager_list_continue_finish(
	LaunchMediaManager  *self,
	GAsyncResult        *result,
	GError             **error
){
	GPtrArray *entries;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), NULL);
	g_return_val_if_fail(g_task_is_valid(result, self), NULL);
	entries = g_task_propagate_pointer(G_TASK(result), error);
	if (entries != NULL)
	{
		g_clear_pointer(&self->continue_cache, g_ptr_array_unref);
		self->continue_cache = copy_entries(entries);
		self->continue_time = g_get_monotonic_time();
	}
	return entries;
}

/* the worker of children */
static GPtrArray *
children_fetch(
	ServerWork    *work,
	GCancellable  *cancellable,
	GError       **error
){
	GPtrArray *entries;

	entries = launch_media_backend_list_children(work->backend, work->server, work->token, work->ref, cancellable,
	                                             error);
	tag_entries(entries, work->server->id);
	return entries;
}

/**
 * launch_media_manager_list_children:
 * @self: a #LaunchMediaManager
 * @item: a show or album (or any media item)
 * @ref: (nullable): a season's id to list its episodes; %NULL lists the
 *   item's own children (a show's seasons, an album's tracks)
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * Blocking: for command-line tools (clients use the async variant).
 *
 * Returns: (transfer container) (element-type LaunchMediaEntry) (nullable):
 *   the entries, in order
 */
GPtrArray *
launch_media_manager_list_children(
	LaunchMediaManager  *self,
	LaunchItem          *item,
	const gchar         *ref,
	GCancellable        *cancellable,
	GError             **error
){
	ServerWork *work;
	GPtrArray *entries;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), NULL);
	g_return_val_if_fail(LAUNCH_IS_ITEM(item), NULL);
	work = item_work_new(self, item, ref, error);
	if (work == NULL)
		return NULL;
	entries = children_fetch(work, cancellable, error);
	server_work_free(work);
	return entries;
}

static void
children_thread(
	GTask        *task,
	gpointer      source,
	gpointer      task_data,
	GCancellable *cancellable
){
	GError *error = NULL;
	GPtrArray *entries;

	(void)source;
	entries = children_fetch(task_data, cancellable, &error);
	if (entries == NULL)
		g_task_return_error(task, error);
	else
		g_task_return_pointer(task, entries, (GDestroyNotify)g_ptr_array_unref);
}

/**
 * launch_media_manager_list_children_async:
 * @self: a #LaunchMediaManager
 * @item: a show or album
 * @ref: (nullable): a season's id, or %NULL for the item's own children
 * @cancellable: (nullable): a #GCancellable
 * @callback: (scope async): called with the entries
 * @user_data: data for @callback
 */
void
launch_media_manager_list_children_async(
	LaunchMediaManager  *self,
	LaunchItem          *item,
	const gchar         *ref,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autoptr(GTask) task = NULL;
	g_autoptr(GError) error = NULL;
	ServerWork *work;

	g_return_if_fail(LAUNCH_IS_MEDIA_MANAGER(self));
	g_return_if_fail(LAUNCH_IS_ITEM(item));
	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, launch_media_manager_list_children_async);
	work = item_work_new(self, item, ref, &error);
	if (work == NULL)
	{
		g_task_return_error(task, g_steal_pointer(&error));
		return;
	}
	g_task_set_task_data(task, work, server_work_free);
	g_task_run_in_thread(task, children_thread);
}

/**
 * launch_media_manager_list_children_finish:
 * @self: a #LaunchMediaManager
 * @result: the #GAsyncResult
 * @error: return location for a #GError
 *
 * Returns: (transfer container) (element-type LaunchMediaEntry) (nullable):
 *   the entries, in order
 */
GPtrArray *
launch_media_manager_list_children_finish(
	LaunchMediaManager  *self,
	GAsyncResult        *result,
	GError             **error
){
	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), NULL);
	g_return_val_if_fail(g_task_is_valid(result, self), NULL);
	return g_task_propagate_pointer(G_TASK(result), error);
}

/* "S01E02" (or "s1e2") as season and episode numbers */
static gboolean
parse_episode_spec(
	const gchar *spec,
	gint        *season,
	gint        *episode
){
	const gchar *p = spec;
	gchar *end;

	if (*p != 's' && *p != 'S')
		return FALSE;
	*season = (gint)g_ascii_strtoll(p + 1, &end, 10);
	if (end == p + 1 || (*end != 'e' && *end != 'E'))
		return FALSE;
	p = end + 1;
	*episode = (gint)g_ascii_strtoll(p, &end, 10);
	return end != p && *end == '\0';
}

/**
 * launch_media_manager_find_entry:
 * @self: a #LaunchMediaManager
 * @item: a show, album or movie
 * @spec: "S01E02" for an episode of a show, a track number for an album,
 *   or an entry id
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * Finds one entry of an item (blocking: for command-line tools).
 *
 * Returns: (transfer full) (nullable): the entry
 */
LaunchMediaEntry *
launch_media_manager_find_entry(
	LaunchMediaManager  *self,
	LaunchItem          *item,
	const gchar         *spec,
	GCancellable        *cancellable,
	GError             **error
){
	g_autoptr(GPtrArray) children = NULL;
	gint season = 0;
	gint episode = 0;
	gchar *end = NULL;
	gint64 track;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), NULL);
	g_return_val_if_fail(LAUNCH_IS_ITEM(item), NULL);
	g_return_val_if_fail(spec != NULL, NULL);

	children = launch_media_manager_list_children(self, item, NULL, cancellable, error);
	if (children == NULL)
		return NULL;
	track = g_ascii_strtoll(spec, &end, 10);

	if (launch_item_get_kind(item) == LAUNCH_ITEM_KIND_SHOW && parse_episode_spec(spec, &season, &episode))
	{
		/* the season, then its episode */
		for (i = 0; i < children->len; i++)
		{
			LaunchMediaEntry *entry = g_ptr_array_index(children, i);
			g_autoptr(GPtrArray) episodes = NULL;
			guint e;

			if (entry->kind != LAUNCH_MEDIA_ENTRY_SEASON || entry->index != season)
				continue;
			episodes = launch_media_manager_list_children(self, item, entry->ref, cancellable, error);
			if (episodes == NULL)
				return NULL;
			for (e = 0; e < episodes->len; e++)
				if (((LaunchMediaEntry *)g_ptr_array_index(episodes, e))->index == episode)
					return launch_media_entry_copy(g_ptr_array_index(episodes, e));
		}
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "%s has no %s", launch_item_get_title(item), spec);
		return NULL;
	}
	for (i = 0; i < children->len; i++)
	{
		LaunchMediaEntry *entry = g_ptr_array_index(children, i);

		if (g_strcmp0(entry->ref, spec) == 0 ||
		    (end != NULL && end != spec && *end == '\0' && entry->kind == LAUNCH_MEDIA_ENTRY_TRACK &&
		     entry->index == track))
			return launch_media_entry_copy(entry);
	}
	/* an id not among the direct children (an episode under a season) */
	if (launch_item_get_kind(item) == LAUNCH_ITEM_KIND_SHOW)
		for (i = 0; i < children->len; i++)
		{
			LaunchMediaEntry *entry = g_ptr_array_index(children, i);
			g_autoptr(GPtrArray) episodes = NULL;
			guint e;

			if (entry->kind != LAUNCH_MEDIA_ENTRY_SEASON)
				continue;
			episodes = launch_media_manager_list_children(self, item, entry->ref, cancellable, error);
			if (episodes == NULL)
				return NULL;
			for (e = 0; e < episodes->len; e++)
				if (g_strcmp0(((LaunchMediaEntry *)g_ptr_array_index(episodes, e))->ref, spec) == 0)
					return launch_media_entry_copy(g_ptr_array_index(episodes, e));
		}
	g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "%s has no entry \"%s\"", launch_item_get_title(item),
	            spec);
	return NULL;
}

/**
 * launch_media_manager_get_entry_item:
 * @self: a #LaunchMediaManager
 * @entry: an entry with its server set (from continue watching)
 *
 * The library item an entry belongs to: the movie itself, or the show of
 * an episode, or the album of a track.
 *
 * Returns: (transfer none) (nullable): the item
 */
LaunchItem *
launch_media_manager_get_entry_item(
	LaunchMediaManager     *self,
	const LaunchMediaEntry *entry
){
	g_autoptr(LaunchMediaServer) server = NULL;
	g_autofree gchar *ref = NULL;
	const gchar *own;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), NULL);
	g_return_val_if_fail(entry != NULL, NULL);
	if (entry->server_id == NULL)
		return NULL;
	server = launch_library_get_media_server(self->library, entry->server_id);
	if (server == NULL)
		return NULL;
	own = entry->series_ref != NULL && (entry->kind == LAUNCH_MEDIA_ENTRY_EPISODE ||
	                                    entry->kind == LAUNCH_MEDIA_ENTRY_SEASON ||
	                                    entry->kind == LAUNCH_MEDIA_ENTRY_TRACK) ? entry->series_ref : entry->ref;
	ref = g_strdup_printf("%s:%s", server->id, own);
	return launch_library_find_item(self->library, server->backend, ref);
}

/* -- watched state -------------------------------------------------------------- */

/* the item's own fields after it was marked (without waiting for a sync) */
static void
store_played(
	LaunchMediaManager *self,
	LaunchItem         *item,
	gboolean            played
){
	g_autoptr(GError) error = NULL;

	launch_library_set_metadata(self->library, launch_item_get_id(item), "media_played", played ? "true" : "false",
	                            launch_item_get_provider(item), NULL);
	launch_library_set_metadata(self->library, launch_item_get_id(item), "media_position", "0",
	                            launch_item_get_provider(item), NULL);
	if (played && launch_item_get_status(item) != LAUNCH_ITEM_STATUS_ABANDONED &&
	    launch_item_get_status(item) != LAUNCH_ITEM_STATUS_WISHLIST &&
	    launch_item_get_status(item) != LAUNCH_ITEM_STATUS_COMPLETED)
	{
		launch_item_set_status(item, LAUNCH_ITEM_STATUS_COMPLETED);
		if (!launch_library_save_item(self->library, item, &error))
			g_debug("media: cannot set the status of %s: %s", launch_item_get_title(item), error->message);
	}
}

/**
 * launch_media_manager_set_played:
 * @self: a #LaunchMediaManager
 * @item: a media item
 * @entry_ref: (nullable): one episode or track; %NULL marks the item
 *   itself (a whole show or album)
 * @played: watched or not
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * Marks watched or unwatched on the server (blocking).
 *
 * Returns: %TRUE when the server took it
 */
gboolean
launch_media_manager_set_played(
	LaunchMediaManager  *self,
	LaunchItem          *item,
	const gchar         *entry_ref,
	gboolean             played,
	GCancellable        *cancellable,
	GError             **error
){
	ServerWork *work;
	gboolean ok;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), FALSE);
	g_return_val_if_fail(LAUNCH_IS_ITEM(item), FALSE);
	work = item_work_new(self, item, entry_ref, error);
	if (work == NULL)
		return FALSE;
	ok = launch_media_backend_set_played(work->backend, work->server, work->token, work->ref, played, cancellable,
	                                     error);
	if (ok)
	{
		if (entry_ref == NULL)
			store_played(self, item, played);
		g_clear_pointer(&self->continue_cache, g_ptr_array_unref);
		g_signal_emit(self, signals[SIGNAL_PLAYED], 0, launch_item_get_id(item), work->ref, played);
		g_signal_emit(self, signals[SIGNAL_CONTINUE_CHANGED], 0);
	}
	server_work_free(work);
	return ok;
}

static void
played_thread(
	GTask        *task,
	gpointer      source,
	gpointer      task_data,
	GCancellable *cancellable
){
	ServerWork *work = task_data;
	GError *error = NULL;

	(void)source;
	if (launch_media_backend_set_played(work->backend, work->server, work->token, work->ref, work->played,
	                                    cancellable, &error))
		g_task_return_boolean(task, TRUE);
	else
		g_task_return_error(task, error);
}

/**
 * launch_media_manager_set_played_async:
 * @self: a #LaunchMediaManager
 * @item: a media item
 * @entry_ref: (nullable): one episode or track, or %NULL for the item
 * @played: watched or not
 * @cancellable: (nullable): a #GCancellable
 * @callback: (scope async): called when the server answered
 * @user_data: data for @callback
 */
void
launch_media_manager_set_played_async(
	LaunchMediaManager  *self,
	LaunchItem          *item,
	const gchar         *entry_ref,
	gboolean             played,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autoptr(GTask) task = NULL;
	g_autoptr(GError) error = NULL;
	ServerWork *work;

	g_return_if_fail(LAUNCH_IS_MEDIA_MANAGER(self));
	g_return_if_fail(LAUNCH_IS_ITEM(item));
	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, launch_media_manager_set_played_async);
	work = item_work_new(self, item, entry_ref, &error);
	if (work == NULL)
	{
		g_task_return_error(task, g_steal_pointer(&error));
		return;
	}
	work->played = played;
	/* the item's own fields are updated in finish(), when the item is
	 * marked as a whole */
	if (entry_ref == NULL)
	{
		g_free(work->item_id);
		work->item_id = g_strdup(launch_item_get_id(item));
	}
	else
	{
		g_free(work->item_id);
		work->item_id = g_strconcat("\x1f", launch_item_get_id(item), NULL);
	}
	g_task_set_task_data(task, work, server_work_free);
	g_task_run_in_thread(task, played_thread);
}

/**
 * launch_media_manager_set_played_finish:
 * @self: a #LaunchMediaManager
 * @result: the #GAsyncResult
 * @error: return location for a #GError
 *
 * Returns: %TRUE when the server took it
 */
gboolean
launch_media_manager_set_played_finish(
	LaunchMediaManager  *self,
	GAsyncResult        *result,
	GError             **error
){
	ServerWork *work;
	const gchar *item_id;
	gboolean whole;
	LaunchItem *item;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), FALSE);
	g_return_val_if_fail(g_task_is_valid(result, self), FALSE);
	if (!g_task_propagate_boolean(G_TASK(result), error))
		return FALSE;
	work = g_task_get_task_data(G_TASK(result));
	whole = work->item_id[0] != '\x1f';
	item_id = whole ? work->item_id : work->item_id + 1;
	item = launch_library_get_item_by_id(self->library, item_id);
	if (item != NULL && whole)
		store_played(self, item, work->played);
	g_clear_pointer(&self->continue_cache, g_ptr_array_unref);
	g_signal_emit(self, signals[SIGNAL_PLAYED], 0, item_id, work->ref, work->played);
	g_signal_emit(self, signals[SIGNAL_CONTINUE_CHANGED], 0);
	return TRUE;
}

/* -- playback ------------------------------------------------------------------- */

/* one value of a media profile's provider data ("entry=ID;start=MS") */
static gchar *
provider_value(
	LaunchProfile *profile,
	const gchar   *key
){
	g_auto(GStrv) parts = NULL;
	gsize len = strlen(key);
	guint i;

	if (profile == NULL)
		return NULL;
	parts = g_strsplit(launch_profile_get_provider_data(profile), ";", -1);
	for (i = 0; parts[i] != NULL; i++)
	{
		gchar *part = g_strstrip(parts[i]);

		if (strncmp(part, key, len) == 0 && part[len] == '=')
			return g_strdup(part + len + 1);
	}
	return NULL;
}

/* drops playbacks built for a preview or a launch that never started */
static void
expire_pending(
	LaunchMediaManager *self
){
	GHashTableIter iter;
	gpointer value;
	gint64 now = g_get_monotonic_time();

	g_hash_table_iter_init(&iter, self->pending);
	while (g_hash_table_iter_next(&iter, NULL, &value))
		if (now - ((LaunchMediaPlayback *)value)->created > PENDING_TTL_US)
			g_hash_table_iter_remove(&iter);
}

/* what to play for an item: one entry, a show's next episodes, an album */
static GPtrArray *
playlist_for(
	ServerWork     *work,
	LaunchItem     *item,
	const gchar    *entry_ref,
	GError        **error
){
	GPtrArray *entries = g_ptr_array_new_with_free_func((GDestroyNotify)launch_media_entry_free);

	if (entry_ref != NULL)
	{
		g_ptr_array_add(entries, launch_media_entry_new(entry_ref, LAUNCH_MEDIA_ENTRY_OTHER, NULL));
		return entries;
	}
	switch (launch_item_get_kind(item))
	{
	case LAUNCH_ITEM_KIND_SHOW:
	{
		g_autoptr(LaunchMediaEntry) next = NULL;
		g_autoptr(GPtrArray) season = NULL;
		gboolean seen = FALSE;
		guint i;

		next = launch_media_backend_next_up(work->backend, work->server, work->token, work->ref, NULL, error);
		if (next == NULL)
			break;
		/* the next episode and the rest of its season after it */
		if (next->parent_ref != NULL)
			season = launch_media_backend_list_children(work->backend, work->server, work->token, next->parent_ref,
			                                            NULL, NULL);
		for (i = 0; season != NULL && i < season->len && entries->len < SHOW_PLAYLIST; i++)
		{
			LaunchMediaEntry *episode = g_ptr_array_index(season, i);

			if (g_strcmp0(episode->ref, next->ref) == 0)
				seen = TRUE;
			if (seen)
				g_ptr_array_add(entries, launch_media_entry_copy(episode));
		}
		if (entries->len == 0)
			g_ptr_array_add(entries, g_steal_pointer(&next));
		return entries;
	}
	case LAUNCH_ITEM_KIND_ALBUM:
	{
		g_autoptr(GPtrArray) tracks = NULL;
		guint i;

		tracks = launch_media_backend_list_children(work->backend, work->server, work->token, work->ref, NULL, error);
		if (tracks == NULL)
			break;
		for (i = 0; i < tracks->len && entries->len < ALBUM_PLAYLIST; i++)
			g_ptr_array_add(entries, launch_media_entry_copy(g_ptr_array_index(tracks, i)));
		if (entries->len == 0)
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "%s has no tracks", launch_item_get_title(item));
		else
			return entries;
		break;
	}
	default:
		g_ptr_array_add(entries, launch_media_entry_new(work->ref, LAUNCH_MEDIA_ENTRY_MOVIE, NULL));
		return entries;
	}
	g_ptr_array_unref(entries);
	return NULL;
}

/* whether the player is mpv (the only one followed over IPC) */
static gboolean
is_mpv(
	gchar **argv
){
	guint i;

	for (i = 0; argv[i] != NULL; i++)
	{
		g_autofree gchar *base = g_path_get_basename(argv[i]);

		if (g_strcmp0(base, "mpv") == 0 || g_strcmp0(argv[i], "io.mpv.Mpv") == 0)
			return TRUE;
		/* the first word that is not an option is the program; flatpak's
		 * "run" names the app after it */
		if (i == 0 && g_strcmp0(base, "flatpak") != 0)
			break;
	}
	return FALSE;
}

/* seconds with milliseconds, in the C locale ("754.250") */
static gchar *
seconds_text(
	gint64 ms
){
	gchar buffer[G_ASCII_DTOSTR_BUF_SIZE];

	g_ascii_formatd(buffer, sizeof(buffer), "%.3f", (gdouble)ms / 1000.0);
	return g_strdup(buffer);
}

/* writes the option file holding the request headers, readable only by us */
static gchar *
write_include(
	const gchar        *dir,
	const gchar        *nonce,
	LaunchMediaStream  *stream,
	GError            **error
){
	g_autoptr(GString) text = g_string_new("# librelaunch: removed when playback ends\n");
	g_autofree gchar *name = g_strdup_printf("media-%s.conf", nonce);
	gchar *path = g_build_filename(dir, name, NULL);
	guint i;

	for (i = 0; stream->headers != NULL && stream->headers[i] != NULL; i++)
		g_string_append_printf(text, "http-header-fields-append=%s\n", stream->headers[i]);
	if (!g_file_set_contents_full(path, text->str, (gssize)text->len, G_FILE_SET_CONTENTS_CONSISTENT, 0600, error))
	{
		g_free(path);
		return NULL;
	}
	return path;
}

/* the player and its own options, from media.player and media.player_args */
static gchar **
player_argv(
	LaunchMediaManager  *self,
	GError             **error
){
	g_autoptr(GPtrArray) argv = g_ptr_array_new_with_free_func(g_free);
	g_auto(GStrv) player = NULL;
	guint i;

	if (self->config->media.player == NULL || !g_shell_parse_argv(self->config->media.player, NULL, &player, NULL))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG, "media.player is not a command: %s",
		            self->config->media.player != NULL ? self->config->media.player : "");
		return NULL;
	}
	for (i = 0; player[i] != NULL; i++)
		g_ptr_array_add(argv, g_strdup(player[i]));
	for (i = 0; self->config->media.player_args != NULL && self->config->media.player_args[i] != NULL; i++)
		g_ptr_array_add(argv, g_strdup(self->config->media.player_args[i]));
	g_ptr_array_add(argv, NULL);
	return (gchar **)g_ptr_array_free(g_steal_pointer(&argv), FALSE);
}

/*
 * The command of a media item, as shown and as built: the player and a
 * placeholder naming what to play ("librelaunch-media:1a2b3c4d:m1",
 * "?entry=e3&start=5000" when a profile chose).  Nothing is asked of the
 * server here, so previews (a detail page, --dry-run) stay instant; the
 * launch hook turns the placeholder into streams when the item really
 * launches.
 */
LaunchCommand *
launch_media_manager_build_command(
	LaunchMediaManager  *self,
	LaunchItem          *item,
	LaunchProfile       *profile,
	GError             **error
){
	g_autoptr(LaunchMediaServer) server = NULL;
	g_autoptr(GString) placeholder = NULL;
	g_autofree gchar *entry_ref = NULL;
	g_autofree gchar *start_text = NULL;
	g_auto(GStrv) argv = NULL;
	LaunchCommand *command;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), NULL);
	server = launch_media_manager_get_item_server(self, item);
	if (server == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "the server of %s was removed",
		            launch_item_get_title(item));
		return NULL;
	}
	argv = player_argv(self, error);
	if (argv == NULL)
		return NULL;
	placeholder = g_string_new(LAUNCH_MEDIA_PLACEHOLDER);
	g_string_append(placeholder, launch_item_get_provider_ref(item));
	entry_ref = provider_value(profile, "entry");
	start_text = provider_value(profile, "start");
	if (entry_ref != NULL || start_text != NULL)
	{
		g_autofree gchar *escaped = entry_ref != NULL ? g_uri_escape_string(entry_ref, NULL, FALSE) : NULL;

		g_string_append_printf(placeholder, "?%s%s%s%s%s", entry_ref != NULL ? "entry=" : "",
		                       entry_ref != NULL ? escaped : "", entry_ref != NULL && start_text != NULL ? "&" : "",
		                       start_text != NULL ? "start=" : "", start_text != NULL ? start_text : "");
	}
	command = launch_command_new((const gchar * const *)argv);
	launch_command_append(command, placeholder->str);
	return command;
}

/* one value of the placeholder's query ("entry", "start"), or NULL */
static gchar *
placeholder_value(
	const gchar *placeholder,
	const gchar *key
){
	const gchar *query = strchr(placeholder, '?');
	g_auto(GStrv) pairs = NULL;
	gsize len = strlen(key);
	guint i;

	if (query == NULL)
		return NULL;
	pairs = g_strsplit(query + 1, "&", -1);
	for (i = 0; pairs[i] != NULL; i++)
		if (strncmp(pairs[i], key, len) == 0 && pairs[i][len] == '=')
			return g_uri_unescape_string(pairs[i] + len + 1, NULL);
	return NULL;
}

/*
 * Resolves what to play (blocking on the server) and returns the player's
 * arguments in place of the placeholder: for mpv its IPC socket, the 0600
 * option file with the token headers, the start or title, then the
 * streams; for another player the streams, with the token in the URL.
 */
static LaunchMediaPlayback *
resolve_playback(
	LaunchMediaManager  *self,
	LaunchItem          *item,
	const gchar         *entry_ref,
	gint64               start,
	GPtrArray          **args,
	GError             **error
){
	g_autoptr(LaunchMediaPlayback) playback = NULL;
	g_autoptr(GPtrArray) entries = NULL;
	g_autoptr(GPtrArray) out = g_ptr_array_new_with_free_func(g_free);
	g_auto(GStrv) player = NULL;
	ServerWork *work;
	LaunchMediaStream *first;
	guint i;

	work = item_work_new(self, item, NULL, error);
	if (work == NULL)
		return NULL;
	playback = g_new0(LaunchMediaPlayback, 1);
	playback->refs = 1;
	playback->nonce = launch_media_random_hex(16);
	playback->item_id = g_strdup(launch_item_get_id(item));
	playback->server = launch_media_server_copy(work->server);
	playback->token = g_strdup(work->token);
	playback->backend = g_object_ref(work->backend);
	playback->streams = g_ptr_array_new_with_free_func((GDestroyNotify)launch_media_stream_free);
	playback->created = g_get_monotonic_time();

	/* the entries, then how to stream each (the first must work) */
	entries = playlist_for(work, item, entry_ref, error);
	for (i = 0; entries != NULL && i < entries->len; i++)
	{
		g_autoptr(GError) local = NULL;
		LaunchMediaStream *stream;

		stream = launch_media_backend_get_stream(work->backend, work->server, work->token,
		                                         g_ptr_array_index(entries, i), NULL, &local);
		if (stream == NULL)
		{
			if (i == 0)
			{
				g_propagate_error(error, g_steal_pointer(&local));
				break;
			}
			g_message("media: playing %u of %u: %s", i, entries->len, local->message);
			break;
		}
		g_ptr_array_add(playback->streams, stream);
	}
	server_work_free(work);
	if (playback->streams->len == 0)
		return NULL;
	first = g_ptr_array_index(playback->streams, 0);
	if (start < 0)
		start = first->start;

	player = player_argv(self, error);
	if (player == NULL)
		return NULL;
	if (is_mpv(player))
	{
		g_autofree gchar *dir = g_build_filename(g_get_user_runtime_dir(), "librelaunch", NULL);
		g_autofree gchar *socket_name = g_strdup_printf("mpv-%s.sock", playback->nonce);

		if (g_mkdir_with_parents(dir, 0700) != 0)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot create %s", dir);
			return NULL;
		}
		/* headers (the token) in a 0600 file, never in argv */
		if (first->headers != NULL && first->headers[0] != NULL)
		{
			playback->include_path = write_include(dir, playback->nonce, first, error);
			if (playback->include_path == NULL)
				return NULL;
			g_ptr_array_add(out, g_strdup_printf("--include=%s", playback->include_path));
		}
		playback->ipc_path = g_build_filename(dir, socket_name, NULL);
		g_ptr_array_add(out, g_strdup_printf("--input-ipc-server=%s", playback->ipc_path));
		/* one file starts where it was left; a playlist's first entry is
		 * sought over IPC (--start would apply to every entry) */
		if (playback->streams->len == 1)
		{
			g_ptr_array_add(out, g_strdup_printf("--force-media-title=%s", first->title));
			if (start > 0)
			{
				g_autofree gchar *seconds = seconds_text(start);

				g_ptr_array_add(out, g_strdup_printf("--start=%s", seconds));
			}
		}
		else
			playback->seek_first = MAX(start, 0);
		for (i = 0; i < playback->streams->len; i++)
			g_ptr_array_add(out, g_strdup(((LaunchMediaStream *)g_ptr_array_index(playback->streams, i))->url));
	}
	else
	{
		/* another player cannot send headers: the token must go in the
		 * URL (see docs/library/media.org) */
		for (i = 0; i < playback->streams->len; i++)
		{
			LaunchMediaStream *stream = g_ptr_array_index(playback->streams, i);

			g_ptr_array_add(out, g_strdup(stream->headers != NULL && stream->token_url != NULL ? stream->token_url
			                                                                                  : stream->url));
		}
	}
	g_ptr_array_add(out, NULL);
	*args = g_steal_pointer(&out);
	return g_steal_pointer(&playback);
}

/* the launch hook: a media item's placeholder becomes its streams */
static gboolean
on_launch_hook(
	LaunchService  *service,
	LaunchItem     *item,
	LaunchCommand  *command,
	gpointer        user_data,
	GError        **error
){
	LaunchMediaManager *self = user_data;
	g_autoptr(LaunchMediaPlayback) playback = NULL;
	g_autoptr(GPtrArray) args = NULL;
	g_autofree gchar *placeholder = NULL;
	g_autofree gchar *entry_ref = NULL;
	g_autofree gchar *start_text = NULL;
	g_auto(GStrv) argv = NULL;
	guint i;

	(void)service;
	if (!launch_media_manager_owns_item(self, item))
		return TRUE;
	argv = launch_command_get_argv(command);
	for (i = 0; argv[i] != NULL && placeholder == NULL; i++)
		if (g_str_has_prefix(argv[i], LAUNCH_MEDIA_PLACEHOLDER))
			placeholder = g_strdup(argv[i]);
	/* a profile with its own command plays what it says */
	if (placeholder == NULL)
		return TRUE;
	expire_pending(self);
	entry_ref = placeholder_value(placeholder, "entry");
	start_text = placeholder_value(placeholder, "start");
	playback = resolve_playback(self, item, entry_ref, start_text != NULL ? g_ascii_strtoll(start_text, NULL, 10) : -1,
	                            &args, error);
	if (playback == NULL)
		return FALSE;
	launch_command_replace_arg(command, placeholder, (const gchar * const *)args->pdata);
	launch_command_set_env(command, PLAYBACK_ENV, playback->nonce);
	g_hash_table_replace(self->pending, g_strdup(playback->nonce), launch_media_playback_ref(playback));
	return TRUE;
}

/**
 * launch_media_manager_play:
 * @self: a #LaunchMediaManager
 * @item: a movie, show or album
 * @entry_ref: (nullable): one episode or track to play; %NULL plays what
 *   launching the item plays (a movie where it was left, a show's next
 *   episode and the rest of its season, an album from its first track)
 * @start: where to start, milliseconds; -1 resumes where it was left
 * @error: return location for a #GError
 *
 * Launches the item with its default profile.
 *
 * Returns: (transfer none) (nullable): the session
 */
LaunchSession *
launch_media_manager_play(
	LaunchMediaManager  *self,
	LaunchItem          *item,
	const gchar         *entry_ref,
	gint64               start,
	GError             **error
){
	g_autoptr(LaunchProfile) chosen = NULL;
	g_autoptr(LaunchProfile) copy = NULL;
	g_autoptr(GString) data = g_string_new(NULL);

	g_return_val_if_fail(LAUNCH_IS_MEDIA_MANAGER(self), NULL);
	g_return_val_if_fail(LAUNCH_IS_ITEM(item), NULL);
	if (!launch_media_manager_owns_item(self, item))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "%s is not on a media server",
		            launch_item_get_title(item));
		return NULL;
	}
	chosen = launch_library_find_profile(self->library, launch_item_get_id(item), NULL, error);
	if (chosen == NULL)
		return NULL;
	/* the choice travels in the profile's provider data (not saved) */
	if (entry_ref != NULL && *entry_ref != '\0')
		g_string_append_printf(data, "entry=%s", entry_ref);
	if (start >= 0)
		g_string_append_printf(data, "%sstart=%" G_GINT64_FORMAT, data->len > 0 ? ";" : "", start);
	copy = launch_profile_copy(chosen);
	launch_profile_set_provider_data(copy, data->str);
	return launch_service_launch_profile(self->service, item, copy, error);
}

/* -- the player bridge ------------------------------------------------------------ */

static void
on_player_progress(
	LaunchMediaPlayer *player,
	gint               index,
	gint64             position,
	gint64             duration,
	gboolean           paused,
	gpointer           user_data
){
	SessionState *state = user_data;
	LaunchMediaStream *stream;

	(void)player;
	if (index < 0 || (guint)index >= state->playback->streams->len)
		return;
	stream = g_ptr_array_index(state->playback->streams, index);
	g_signal_emit(state->manager, signals[SIGNAL_PROGRESS], 0, state->playback->item_id, stream->ref, position,
	              duration, paused);
}

static void
on_player_played(
	LaunchMediaPlayer *player,
	gint               index,
	gpointer           user_data
){
	SessionState *state = user_data;
	LaunchMediaStream *stream;

	(void)player;
	if (index < 0 || (guint)index >= state->playback->streams->len)
		return;
	stream = g_ptr_array_index(state->playback->streams, index);
	g_signal_emit(state->manager, signals[SIGNAL_PLAYED], 0, state->playback->item_id, stream->ref, TRUE);
}

/* the stop was reported: read the item's state again */
static void
refresh_after_playback(
	LaunchMediaManager  *self,
	LaunchMediaPlayback *playback
){
	g_clear_pointer(&self->continue_cache, g_ptr_array_unref);
	g_signal_emit(self, signals[SIGNAL_CONTINUE_CHANGED], 0);
	if (!self->syncing)
		launch_media_manager_sync_async(self, playback->server->id, FALSE, NULL, on_scheduled_synced, NULL);
}

static void
on_player_finished(
	LaunchMediaPlayer *player,
	gpointer           user_data
){
	LaunchMediaManager *self = user_data;
	LaunchMediaPlayback *playback = g_object_get_data(G_OBJECT(player), "launch-media-playback");

	if (playback != NULL)
		refresh_after_playback(self, playback);
}

static void
on_session_started(
	LaunchService *service,
	LaunchSession *session,
	gpointer       user_data
){
	LaunchMediaManager *self = user_data;
	LaunchCommand *command = launch_session_get_command(session);
	const gchar *nonce = command != NULL ? launch_command_get_env(command, PLAYBACK_ENV) : NULL;
	LaunchMediaPlayback *playback;
	SessionState *state;

	(void)service;
	if (nonce == NULL || !g_hash_table_lookup_extended(self->pending, nonce, NULL, (gpointer *)&playback))
		return;
	state = g_new0(SessionState, 1);
	state->manager = self;
	state->playback = launch_media_playback_ref(playback);
	g_hash_table_remove(self->pending, nonce);
	if (state->playback->ipc_path != NULL)
	{
		state->player = launch_media_player_new(state->playback, self->config->media.report_seconds,
		                                        self->config->media.watched_percent);
		g_object_set_data_full(G_OBJECT(state->player), "launch-media-playback",
		                       launch_media_playback_ref(state->playback),
		                       (GDestroyNotify)launch_media_playback_unref);
		g_signal_connect(state->player, "progress", G_CALLBACK(on_player_progress), state);
		g_signal_connect(state->player, "played", G_CALLBACK(on_player_played), state);
		g_signal_connect_object(state->player, "finished", G_CALLBACK(on_player_finished), self, 0);
	}
	g_hash_table_replace(self->sessions, g_object_ref(session), state);
}

static void
on_session_ended(
	LaunchService *service,
	LaunchSession *session,
	gpointer       user_data
){
	LaunchMediaManager *self = user_data;
	SessionState *state = g_hash_table_lookup(self->sessions, session);
	g_autoptr(LaunchMediaPlayer) player = NULL;

	(void)service;
	if (state == NULL)
		return;
	/* the player outlives the session until its last report is sent */
	if (state->player != NULL)
	{
		player = g_object_ref(state->player);
		g_signal_handlers_disconnect_by_data(player, state);
		launch_media_player_finish(player);
	}
	else
		refresh_after_playback(self, state->playback);
	g_hash_table_remove(self->sessions, session);
}
