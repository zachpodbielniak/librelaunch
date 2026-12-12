/* launch-media-backend.h - what a kind of media server can do
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_MEDIA_BACKEND_H
#define LAUNCH_MEDIA_BACKEND_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <gio/gio.h>
#include "core/launch-types.h"
#include "media/launch-media-types.h"

G_BEGIN_DECLS

#define LAUNCH_TYPE_MEDIA_BACKEND (launch_media_backend_get_type ())
G_DECLARE_INTERFACE(LaunchMediaBackend, launch_media_backend, LAUNCH, MEDIA_BACKEND, GObject)

/**
 * LaunchMediaBackendInterface:
 * @parent_iface: the parent interface
 * @get_id: the stable id, also the provider id of its items ("jellyfin");
 *   required
 * @get_name: a display name ("Jellyfin"); optional, defaults to the id
 * @get_capabilities: what it can do; optional, defaults to video and
 *   token sign-in
 * @login_begin: starts a sign-in: for an interactive method fills the
 *   login's code, link and handle; optional (password and token sign-ins
 *   need no first step)
 * @login_finish: completes a sign-in (or polls an interactive one) and
 *   returns the token; may fill the server's user, machine id and an empty
 *   name; required
 * @discover: the servers an account can reach (Plex); optional
 * @get_info: a one-line description of the server ("Jellyfin 12.4.0 on
 *   nas"), proving the token works; required
 * @scan: every movie, show and album on the server as #LaunchScanResult,
 *   with the entry's id as the reference, artwork as http(s) URLs and
 *   media fields; with a nonzero @since only what changed after it;
 *   a backend with libraries sets the fields `media_library` (the
 *   library's id) and `media_library_name` on each; required
 * @list_children: the seasons of a show, the episodes of a season, or
 *   the tracks of an album; required
 * @list_continue: what to resume and what is next; optional, defaults to
 *   none
 * @next_up: the episode of a show to play next; optional, defaults to the
 *   first unwatched episode found with @list_children
 * @get_stream: how to play an entry; required
 * @report: tells the server where playback is; optional, defaults to
 *   nothing reported
 * @set_played: marks an entry watched or unwatched; optional
 * @get_image_headers: request headers images need (a token); optional,
 *   defaults to none
 * @list_libraries: the server's libraries (#LaunchMediaLibrary: Jellyfin
 *   views, Plex sections) in the server's order; optional, defaults to
 *   none (the server then shows no library tree)
 *
 * A kind of media server.  One backend object serves every server of its
 * kind: every call names the #LaunchMediaServer and passes its token.  All
 * calls but @get_id, @get_name and @get_capabilities block on the network,
 * so #LaunchMediaManager runs them on worker threads: an implementation
 * keeps no mutable state of its own (or guards it).
 *
 * A new backend is one object implementing this interface, added with
 * launch_media_manager_add_backend(): the manager gives it a provider, its
 * items, playback with progress reports, the CLI, the control socket and
 * the clients without further code.
 */
struct _LaunchMediaBackendInterface
{
	GTypeInterface parent_iface;

	const gchar *           (*get_id)(LaunchMediaBackend *self);
	const gchar *           (*get_name)(LaunchMediaBackend *self);
	LaunchMediaCapabilities (*get_capabilities)(LaunchMediaBackend *self);
	gboolean                (*login_begin)(LaunchMediaBackend *self, LaunchMediaServer *server,
	                                       LaunchMediaLogin *login, GCancellable *cancellable, GError **error);
	LaunchMediaLoginStatus  (*login_finish)(LaunchMediaBackend *self, LaunchMediaServer *server,
	                                        LaunchMediaLogin *login, gchar **token, GCancellable *cancellable,
	                                        GError **error);
	GPtrArray *             (*discover)(LaunchMediaBackend *self, LaunchMediaServer *server,
	                                    const gchar *account_token, GCancellable *cancellable, GError **error);
	gchar *                 (*get_info)(LaunchMediaBackend *self, LaunchMediaServer *server, const gchar *token,
	                                    GCancellable *cancellable, GError **error);
	GPtrArray *             (*scan)(LaunchMediaBackend *self, LaunchMediaServer *server, const gchar *token,
	                                gint64 since, GCancellable *cancellable, GError **error);
	GPtrArray *             (*list_children)(LaunchMediaBackend *self, LaunchMediaServer *server,
	                                         const gchar *token, const gchar *ref, GCancellable *cancellable,
	                                         GError **error);
	GPtrArray *             (*list_continue)(LaunchMediaBackend *self, LaunchMediaServer *server,
	                                         const gchar *token, GCancellable *cancellable, GError **error);
	LaunchMediaEntry *      (*next_up)(LaunchMediaBackend *self, LaunchMediaServer *server, const gchar *token,
	                                   const gchar *show_ref, GCancellable *cancellable, GError **error);
	LaunchMediaStream *     (*get_stream)(LaunchMediaBackend *self, LaunchMediaServer *server, const gchar *token,
	                                      LaunchMediaEntry *entry, GCancellable *cancellable, GError **error);
	gboolean                (*report)(LaunchMediaBackend *self, LaunchMediaServer *server, const gchar *token,
	                                  LaunchMediaStream *stream, LaunchMediaReport report, gint64 position,
	                                  gboolean paused, GCancellable *cancellable, GError **error);
	gboolean                (*set_played)(LaunchMediaBackend *self, LaunchMediaServer *server, const gchar *token,
	                                      const gchar *ref, gboolean played, GCancellable *cancellable,
	                                      GError **error);
	gchar **                (*get_image_headers)(LaunchMediaBackend *self, LaunchMediaServer *server,
	                                             const gchar *token);
	GPtrArray *             (*list_libraries)(LaunchMediaBackend *self, LaunchMediaServer *server,
	                                          const gchar *token, GCancellable *cancellable, GError **error);

	/*< private >*/
	gpointer padding[11];
};

const gchar *
launch_media_backend_get_id(
	LaunchMediaBackend *self
);

const gchar *
launch_media_backend_get_name(
	LaunchMediaBackend *self
);

LaunchMediaCapabilities
launch_media_backend_get_capabilities(
	LaunchMediaBackend *self
);

gboolean
launch_media_backend_login_begin(
	LaunchMediaBackend  *self,
	LaunchMediaServer   *server,
	LaunchMediaLogin    *login,
	GCancellable        *cancellable,
	GError             **error
);

LaunchMediaLoginStatus
launch_media_backend_login_finish(
	LaunchMediaBackend  *self,
	LaunchMediaServer   *server,
	LaunchMediaLogin    *login,
	gchar              **token,
	GCancellable        *cancellable,
	GError             **error
);

GPtrArray *
launch_media_backend_discover(
	LaunchMediaBackend  *self,
	LaunchMediaServer   *server,
	const gchar         *account_token,
	GCancellable        *cancellable,
	GError             **error
);

gchar *
launch_media_backend_get_info(
	LaunchMediaBackend  *self,
	LaunchMediaServer   *server,
	const gchar         *token,
	GCancellable        *cancellable,
	GError             **error
);

GPtrArray *
launch_media_backend_scan(
	LaunchMediaBackend  *self,
	LaunchMediaServer   *server,
	const gchar         *token,
	gint64               since,
	GCancellable        *cancellable,
	GError             **error
);

GPtrArray *
launch_media_backend_list_children(
	LaunchMediaBackend  *self,
	LaunchMediaServer   *server,
	const gchar         *token,
	const gchar         *ref,
	GCancellable        *cancellable,
	GError             **error
);

GPtrArray *
launch_media_backend_list_continue(
	LaunchMediaBackend  *self,
	LaunchMediaServer   *server,
	const gchar         *token,
	GCancellable        *cancellable,
	GError             **error
);

GPtrArray *
launch_media_backend_list_libraries(
	LaunchMediaBackend  *self,
	LaunchMediaServer   *server,
	const gchar         *token,
	GCancellable        *cancellable,
	GError             **error
);

LaunchMediaEntry *
launch_media_backend_next_up(
	LaunchMediaBackend  *self,
	LaunchMediaServer   *server,
	const gchar         *token,
	const gchar         *show_ref,
	GCancellable        *cancellable,
	GError             **error
);

LaunchMediaStream *
launch_media_backend_get_stream(
	LaunchMediaBackend  *self,
	LaunchMediaServer   *server,
	const gchar         *token,
	LaunchMediaEntry    *entry,
	GCancellable        *cancellable,
	GError             **error
);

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
);

gboolean
launch_media_backend_set_played(
	LaunchMediaBackend  *self,
	LaunchMediaServer   *server,
	const gchar         *token,
	const gchar         *ref,
	gboolean             played,
	GCancellable        *cancellable,
	GError             **error
);

gchar **
launch_media_backend_get_image_headers(
	LaunchMediaBackend *self,
	LaunchMediaServer  *server,
	const gchar        *token
);

G_END_DECLS

#endif /* LAUNCH_MEDIA_BACKEND_H */
