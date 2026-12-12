/* launch-media-types.h - the records of the media-server layer
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_MEDIA_TYPES_H
#define LAUNCH_MEDIA_TYPES_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <gio/gio.h>
#include "core/launch-types.h"

G_BEGIN_DECLS

/**
 * LaunchMediaCapabilities:
 * @LAUNCH_MEDIA_CAN_VIDEO: has movies and shows
 * @LAUNCH_MEDIA_CAN_MUSIC: has albums and tracks
 * @LAUNCH_MEDIA_CAN_CONTINUE: knows what to resume and what is next
 * @LAUNCH_MEDIA_CAN_PASSWORD: signs in with a user name and password
 * @LAUNCH_MEDIA_CAN_TOKEN: signs in with a token or API key you paste
 * @LAUNCH_MEDIA_CAN_QUICK_CONNECT: signs in with a code you approve in
 *   another client (Jellyfin Quick Connect)
 * @LAUNCH_MEDIA_CAN_PIN: signs in with a code entered on a web page
 *   (plex.tv/link)
 * @LAUNCH_MEDIA_CAN_DISCOVER: finds the servers of an account after
 *   signing in (Plex)
 *
 * What a media-server backend can do.  Append-only.
 */
typedef enum /*< flags >*/
{
	LAUNCH_MEDIA_CAN_VIDEO         = 1 << 0,
	LAUNCH_MEDIA_CAN_MUSIC         = 1 << 1,
	LAUNCH_MEDIA_CAN_CONTINUE      = 1 << 2,
	LAUNCH_MEDIA_CAN_PASSWORD      = 1 << 3,
	LAUNCH_MEDIA_CAN_TOKEN         = 1 << 4,
	LAUNCH_MEDIA_CAN_QUICK_CONNECT = 1 << 5,
	LAUNCH_MEDIA_CAN_PIN           = 1 << 6,
	LAUNCH_MEDIA_CAN_DISCOVER      = 1 << 7
} LaunchMediaCapabilities;

#define LAUNCH_TYPE_MEDIA_CAPABILITIES (launch_media_capabilities_get_type ())
GType
launch_media_capabilities_get_type(
	void
) G_GNUC_CONST;

/**
 * LaunchMediaLoginMethod:
 * @LAUNCH_MEDIA_LOGIN_PASSWORD: a user name and password
 * @LAUNCH_MEDIA_LOGIN_TOKEN: a token or API key
 * @LAUNCH_MEDIA_LOGIN_QUICK_CONNECT: a code approved in another client
 * @LAUNCH_MEDIA_LOGIN_PIN: a code entered on the backend's web page
 *
 * How to sign in to a server.  Append-only; the nicks ("password",
 * "token", "quick-connect", "pin") cross the control socket.
 */
typedef enum
{
	LAUNCH_MEDIA_LOGIN_PASSWORD,
	LAUNCH_MEDIA_LOGIN_TOKEN,
	LAUNCH_MEDIA_LOGIN_QUICK_CONNECT,
	LAUNCH_MEDIA_LOGIN_PIN
} LaunchMediaLoginMethod;

#define LAUNCH_TYPE_MEDIA_LOGIN_METHOD (launch_media_login_method_get_type ())
GType
launch_media_login_method_get_type(
	void
) G_GNUC_CONST;

/**
 * LaunchMediaLoginStatus:
 * @LAUNCH_MEDIA_LOGIN_FAILED: the sign-in failed (see the error)
 * @LAUNCH_MEDIA_LOGIN_PENDING: the code has not been approved yet; poll
 *   again after #LaunchMediaLogin.interval seconds
 * @LAUNCH_MEDIA_LOGIN_DONE: signed in; the token is returned
 *
 * Where an interactive sign-in is.  Append-only.
 */
typedef enum
{
	LAUNCH_MEDIA_LOGIN_FAILED,
	LAUNCH_MEDIA_LOGIN_PENDING,
	LAUNCH_MEDIA_LOGIN_DONE
} LaunchMediaLoginStatus;

#define LAUNCH_TYPE_MEDIA_LOGIN_STATUS (launch_media_login_status_get_type ())
GType
launch_media_login_status_get_type(
	void
) G_GNUC_CONST;

/**
 * LaunchMediaEntryKind:
 * @LAUNCH_MEDIA_ENTRY_MOVIE: a film
 * @LAUNCH_MEDIA_ENTRY_SHOW: a series
 * @LAUNCH_MEDIA_ENTRY_SEASON: a season of a series
 * @LAUNCH_MEDIA_ENTRY_EPISODE: an episode
 * @LAUNCH_MEDIA_ENTRY_ALBUM: a music album
 * @LAUNCH_MEDIA_ENTRY_TRACK: a track of an album
 * @LAUNCH_MEDIA_ENTRY_OTHER: anything else (a music video, a clip)
 *
 * What a #LaunchMediaEntry is.  Append-only; nicks are stored.
 */
typedef enum
{
	LAUNCH_MEDIA_ENTRY_MOVIE,
	LAUNCH_MEDIA_ENTRY_SHOW,
	LAUNCH_MEDIA_ENTRY_SEASON,
	LAUNCH_MEDIA_ENTRY_EPISODE,
	LAUNCH_MEDIA_ENTRY_ALBUM,
	LAUNCH_MEDIA_ENTRY_TRACK,
	LAUNCH_MEDIA_ENTRY_OTHER
} LaunchMediaEntryKind;

#define LAUNCH_TYPE_MEDIA_ENTRY_KIND (launch_media_entry_kind_get_type ())
GType
launch_media_entry_kind_get_type(
	void
) G_GNUC_CONST;

/**
 * LaunchMediaReport:
 * @LAUNCH_MEDIA_REPORT_STARTED: playback began
 * @LAUNCH_MEDIA_REPORT_PROGRESS: the position, while playing or paused
 * @LAUNCH_MEDIA_REPORT_STOPPED: playback of the entry ended
 *
 * What a playback report tells the server.  Append-only.
 */
typedef enum
{
	LAUNCH_MEDIA_REPORT_STARTED,
	LAUNCH_MEDIA_REPORT_PROGRESS,
	LAUNCH_MEDIA_REPORT_STOPPED
} LaunchMediaReport;

#define LAUNCH_TYPE_MEDIA_REPORT (launch_media_report_get_type ())
GType
launch_media_report_get_type(
	void
) G_GNUC_CONST;

/**
 * LaunchMediaServer:
 * @id: eight lowercase hex digits, chosen when the server is added; item
 *   references of this server start with it ("1a2b3c4d:ITEM")
 * @backend: the backend id ("jellyfin", "plex")
 * @name: the display name
 * @url: the base URL ("https://media.example.org:8920")
 * @user_id: (nullable): the signed-in user's id on the server
 * @user_name: (nullable): the signed-in user's name
 * @device_id: this client's id towards the server (generated)
 * @machine_id: (nullable): the server's own id (Plex machine identifier,
 *   Jellyfin server id)
 * @verify_tls: check the server's certificate (off only for self-signed
 *   servers you trust)
 * @enabled: sync this server
 * @last_sync: when the last sync finished, Unix seconds (0: never)
 * @added: when the server was added, Unix seconds
 *
 * One media server you added.  Its token is not here: it is kept in the
 * secret store as `media-<id>` (see launch_secret_lookup()).
 */
typedef struct
{
	gchar    *id;
	gchar    *backend;
	gchar    *name;
	gchar    *url;
	gchar    *user_id;
	gchar    *user_name;
	gchar    *device_id;
	gchar    *machine_id;
	gboolean  verify_tls;
	gboolean  enabled;
	gint64    last_sync;
	gint64    added;
} LaunchMediaServer;

#define LAUNCH_TYPE_MEDIA_SERVER (launch_media_server_get_type ())
GType
launch_media_server_get_type(
	void
) G_GNUC_CONST;

LaunchMediaServer *
launch_media_server_new(
	const gchar *backend,
	const gchar *name,
	const gchar *url
);

LaunchMediaServer *
launch_media_server_copy(
	const LaunchMediaServer *server
);

void
launch_media_server_free(
	LaunchMediaServer *server
);

gchar *
launch_media_server_build_url(
	const LaunchMediaServer *server,
	const gchar             *path
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchMediaServer, launch_media_server_free)

/**
 * LaunchMediaLogin:
 * @method: how to sign in
 * @user: (nullable): the user name, for %LAUNCH_MEDIA_LOGIN_PASSWORD
 * @secret: (nullable): the password, token or API key
 * @code: (nullable): for interactive methods, the code to show
 * @link: (nullable): for interactive methods, where to enter or approve
 *   the code
 * @handle: (nullable): the backend's own state between polls (a PIN id,
 *   a Quick Connect secret); never shown
 * @interval: seconds to wait between polls
 * @expires: when the code stops working, Unix seconds (0: unknown)
 *
 * One sign-in, from launch_media_backend_login_begin() to
 * launch_media_backend_login_finish().
 */
typedef struct
{
	LaunchMediaLoginMethod  method;
	gchar                  *user;
	gchar                  *secret;
	gchar                  *code;
	gchar                  *link;
	gchar                  *handle;
	gint                    interval;
	gint64                  expires;
} LaunchMediaLogin;

#define LAUNCH_TYPE_MEDIA_LOGIN (launch_media_login_get_type ())
GType
launch_media_login_get_type(
	void
) G_GNUC_CONST;

LaunchMediaLogin *
launch_media_login_new(
	LaunchMediaLoginMethod  method,
	const gchar            *user,
	const gchar            *secret
);

LaunchMediaLogin *
launch_media_login_copy(
	const LaunchMediaLogin *login
);

void
launch_media_login_free(
	LaunchMediaLogin *login
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchMediaLogin, launch_media_login_free)

/**
 * LaunchMediaDiscovered:
 * @name: the server's name
 * @machine_id: (nullable): its own id
 * @token: the token for this server (an account can reach several
 *   servers, each with its own token)
 * @uris: (array zero-terminated=1): addresses to try, best first (local
 *   before remote before relayed)
 * @owned: whether the account owns it (or it was shared with it)
 *
 * A server found by launch_media_backend_discover().
 */
typedef struct
{
	gchar     *name;
	gchar     *machine_id;
	gchar     *token;
	gchar    **uris;
	gboolean   owned;
} LaunchMediaDiscovered;

#define LAUNCH_TYPE_MEDIA_DISCOVERED (launch_media_discovered_get_type ())
GType
launch_media_discovered_get_type(
	void
) G_GNUC_CONST;

LaunchMediaDiscovered *
launch_media_discovered_copy(
	const LaunchMediaDiscovered *discovered
);

void
launch_media_discovered_free(
	LaunchMediaDiscovered *discovered
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchMediaDiscovered, launch_media_discovered_free)

/**
 * LaunchMediaLibraryKind:
 * @LAUNCH_MEDIA_LIBRARY_MOVIES: films
 * @LAUNCH_MEDIA_LIBRARY_SHOWS: television shows
 * @LAUNCH_MEDIA_LIBRARY_MUSIC: music (albums)
 * @LAUNCH_MEDIA_LIBRARY_MIXED: films and shows together (Jellyfin's
 *   mixed and home-video libraries)
 * @LAUNCH_MEDIA_LIBRARY_OTHER: anything else a backend lists
 *
 * What a server's library holds.  Append-only; the nicks ("movies",
 * "shows", "music", "mixed", "other") are stored.
 */
typedef enum
{
	LAUNCH_MEDIA_LIBRARY_MOVIES,
	LAUNCH_MEDIA_LIBRARY_SHOWS,
	LAUNCH_MEDIA_LIBRARY_MUSIC,
	LAUNCH_MEDIA_LIBRARY_MIXED,
	LAUNCH_MEDIA_LIBRARY_OTHER
} LaunchMediaLibraryKind;

#define LAUNCH_TYPE_MEDIA_LIBRARY_KIND (launch_media_library_kind_get_type ())
GType
launch_media_library_kind_get_type(
	void
) G_GNUC_CONST;

/**
 * LaunchMediaLibrary:
 * @server_id: the server it belongs to
 * @id: the backend's id for it (a Jellyfin view id, a Plex section key)
 * @name: its name on the server ("Movies", "Music")
 * @kind: what it holds
 * @in_all_items: whether its items show in "All items" (a library's own
 *   view always shows them)
 * @position: its place in the server's order
 * @items: library items synced from it (filled by
 *   launch_media_manager_list_libraries(); 0 otherwise)
 *
 * One library of a media server: a Jellyfin view or a Plex section.
 */
typedef struct
{
	gchar                  *server_id;
	gchar                  *id;
	gchar                  *name;
	LaunchMediaLibraryKind  kind;
	gboolean                in_all_items;
	gint                    position;
	guint                   items;
} LaunchMediaLibrary;

#define LAUNCH_TYPE_MEDIA_LIBRARY (launch_media_library_get_type ())
GType
launch_media_library_get_type(
	void
) G_GNUC_CONST;

LaunchMediaLibrary *
launch_media_library_new(
	const gchar            *server_id,
	const gchar            *id,
	const gchar            *name,
	LaunchMediaLibraryKind  kind
);

LaunchMediaLibrary *
launch_media_library_copy(
	const LaunchMediaLibrary *library
);

void
launch_media_library_free(
	LaunchMediaLibrary *library
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchMediaLibrary, launch_media_library_free)

/**
 * LaunchMediaEntry:
 * @server_id: (nullable): the #LaunchMediaServer it is on (set by the
 *   manager)
 * @ref: the backend's id of the entry
 * @kind: what it is
 * @title: its title ("Pilot")
 * @series_title: (nullable): the show or album it belongs to
 * @series_ref: (nullable): that show's or album's id
 * @parent_ref: (nullable): the season of an episode
 * @index: its number within its parent (episode or track number; 0:
 *   none)
 * @parent_index: its parent's number (the season number; 0: none)
 * @year: the release year (0: unknown)
 * @duration: its length, milliseconds (0: unknown)
 * @position: the resume point, milliseconds (0: from the start)
 * @played: whether it is marked watched or listened
 * @play_count: how often it was played
 * @last_played: when it was last played, Unix seconds (0: never)
 * @unplayed: for a show or season, how many episodes are not watched
 * @image: (nullable): a picture of it (an http(s) URL on the server)
 *
 * One movie, show, season, episode, album or track on a server.  Shows
 * and albums are library items; their seasons, episodes and tracks are
 * entries read live (launch_media_manager_list_children()).
 */
typedef struct
{
	gchar                 *server_id;
	gchar                 *ref;
	LaunchMediaEntryKind   kind;
	gchar                 *title;
	gchar                 *series_title;
	gchar                 *series_ref;
	gchar                 *parent_ref;
	gint                   index;
	gint                   parent_index;
	gint                   year;
	gint64                 duration;
	gint64                 position;
	gboolean               played;
	gint                   play_count;
	gint64                 last_played;
	gint                   unplayed;
	gchar                 *image;
} LaunchMediaEntry;

#define LAUNCH_TYPE_MEDIA_ENTRY (launch_media_entry_get_type ())
GType
launch_media_entry_get_type(
	void
) G_GNUC_CONST;

LaunchMediaEntry *
launch_media_entry_new(
	const gchar          *ref,
	LaunchMediaEntryKind  kind,
	const gchar          *title
);

LaunchMediaEntry *
launch_media_entry_copy(
	const LaunchMediaEntry *entry
);

void
launch_media_entry_free(
	LaunchMediaEntry *entry
);

gchar *
launch_media_entry_get_label(
	const LaunchMediaEntry *entry
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchMediaEntry, launch_media_entry_free)

/**
 * LaunchMediaStream:
 * @ref: the entry played
 * @title: what the player shows
 * @url: where the player reads it (never holding a token)
 * @headers: (array zero-terminated=1) (nullable): request headers the
 *   player must send, each "Name: value" (the token)
 * @token_url: (nullable): @url with the token in it, for players that
 *   cannot send headers
 * @duration: its length, milliseconds (0: unknown)
 * @start: where to start, milliseconds
 * @session_id: (nullable): the play session the reports belong to
 * @media_source: (nullable): the backend's id of the file played
 * @audio: whether it is music
 *
 * How to play one entry, from launch_media_backend_get_stream().
 */
typedef struct
{
	gchar     *ref;
	gchar     *title;
	gchar     *url;
	gchar    **headers;
	gchar     *token_url;
	gint64     duration;
	gint64     start;
	gchar     *session_id;
	gchar     *media_source;
	gboolean   audio;
} LaunchMediaStream;

#define LAUNCH_TYPE_MEDIA_STREAM (launch_media_stream_get_type ())
GType
launch_media_stream_get_type(
	void
) G_GNUC_CONST;

LaunchMediaStream *
launch_media_stream_copy(
	const LaunchMediaStream *stream
);

void
launch_media_stream_free(
	LaunchMediaStream *stream
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchMediaStream, launch_media_stream_free)

G_END_DECLS

#endif /* LAUNCH_MEDIA_TYPES_H */
