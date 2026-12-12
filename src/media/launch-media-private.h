/* launch-media-private.h - shared state of the media-server sources
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Library-private: the built-in backends, the generic provider, the HTTP
 * helper the backends share, and the playback bridge to the player.
 */

#ifndef LAUNCH_MEDIA_PRIVATE_H
#define LAUNCH_MEDIA_PRIVATE_H

#include "info/launch-http-private.h"
#include "librelaunch.h"

G_BEGIN_DECLS

/* what a media item's command plays until it launches ("librelaunch-media:SERVER:REF") */
#define LAUNCH_MEDIA_PLACEHOLDER "librelaunch-media:"

/* the client name servers show for this program */
#define LAUNCH_MEDIA_CLIENT "librelaunch"

/* the secret-store name of a server's token: "media-<id>" */
gchar *
launch_media_secret_name(
	const gchar *server_id
);

/* -- HTTP ------------------------------------------------------------------- */

/* a synchronous session for one server (its TLS choice applied) */
SoupSession *
launch_media_http_session(
	const LaunchMediaServer *server
);

/*
 * Sends one request and parses a JSON answer.  A 503 with Retry-After (a
 * server starting or migrating) is retried up to three times; 401 and 403
 * are LAUNCH_ERROR_AUTH, 404 LAUNCH_ERROR_NOT_FOUND, other failures
 * LAUNCH_ERROR_NETWORK.  @json receives the parsed body, or NULL for an
 * empty one (204).  @response_headers receives the answer's headers.
 */
gboolean
launch_media_http_call(
	SoupSession           *session,
	const gchar           *method,
	const gchar           *url,
	const gchar * const   *headers,
	const gchar           *body,
	JsonNode             **json,
	SoupMessageHeaders   **response_headers,
	GCancellable          *cancellable,
	GError               **error
);

/* a GET answering JSON */
JsonNode *
launch_media_http_get(
	SoupSession          *session,
	const gchar          *url,
	const gchar * const  *headers,
	GCancellable         *cancellable,
	GError              **error
);

/* string, integer and boolean members of a JSON object, with defaults */
const gchar *
launch_media_json_string(
	JsonObject  *object,
	const gchar *member
);

gint64
launch_media_json_int(
	JsonObject  *object,
	const gchar *member
);

gboolean
launch_media_json_bool(
	JsonObject  *object,
	const gchar *member
);

/* an ISO 8601 date as Unix seconds (0 when absent or unparsable) */
gint64
launch_media_parse_date(
	const gchar *iso
);

/* random lowercase hex digits (ids, device ids, play sessions) */
gchar *
launch_media_random_hex(
	guint digits
);

/* -- built-in backends ---------------------------------------------------------- */

LaunchMediaBackend *
launch_media_jellyfin_new(
	void
);

LaunchMediaBackend *
launch_media_plex_new(
	void
);

/* -- the generic provider ------------------------------------------------------- */

#define LAUNCH_TYPE_MEDIA_PROVIDER (launch_media_provider_get_type ())
G_DECLARE_FINAL_TYPE(LaunchMediaProvider, launch_media_provider, LAUNCH, MEDIA_PROVIDER, LaunchProvider)

/* the provider of @backend's items; @manager is not referenced */
LaunchProvider *
launch_media_provider_new(
	LaunchMediaManager *manager,
	LaunchMediaBackend *backend,
	LaunchConfig       *config
);

/* -- playback ----------------------------------------------------------------- */

/*
 * One launch of a media item: what the player was given, kept from
 * build_command() until the session starts, and by the player bridge
 * until it ends.
 */
typedef struct
{
	gchar              *nonce;        /* LAUNCH_MEDIA_PLAYBACK in the command's environment */
	gchar              *item_id;
	LaunchMediaServer  *server;
	gchar              *token;
	LaunchMediaBackend *backend;
	GPtrArray          *streams;      /* LaunchMediaStream, the playlist in order */
	gchar              *ipc_path;     /* mpv's JSON IPC socket, or NULL (no reporting) */
	gchar              *include_path; /* the 0600 option file holding the headers */
	gint64              seek_first;   /* resume point of the first entry, ms, done over IPC */
	gint64              created;      /* monotonic, to drop previews never launched */
	gint                refs;
} LaunchMediaPlayback;

LaunchMediaPlayback *
launch_media_playback_ref(
	LaunchMediaPlayback *playback
);

void
launch_media_playback_unref(
	LaunchMediaPlayback *playback
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchMediaPlayback, launch_media_playback_unref)

/* the player command for @item with a placeholder for what it plays
 * (the provider's build_command; no network) */
LaunchCommand *
launch_media_manager_build_command(
	LaunchMediaManager  *self,
	LaunchItem          *item,
	LaunchProfile       *profile,
	GError             **error
);

/* the bridge: follows one mpv over its IPC socket and reports progress */
#define LAUNCH_TYPE_MEDIA_PLAYER (launch_media_player_get_type ())
G_DECLARE_FINAL_TYPE(LaunchMediaPlayer, launch_media_player, LAUNCH, MEDIA_PLAYER, GObject)

LaunchMediaPlayer *
launch_media_player_new(
	LaunchMediaPlayback *playback,
	gint                 report_seconds,
	gint                 watched_percent
);

/* the session ended: report the stop, mark watched, clean up */
void
launch_media_player_finish(
	LaunchMediaPlayer *self
);

G_END_DECLS

#endif /* LAUNCH_MEDIA_PRIVATE_H */
