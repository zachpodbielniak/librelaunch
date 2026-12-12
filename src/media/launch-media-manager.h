/* launch-media-manager.h - media servers: backends, servers, sync, playback
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_MEDIA_MANAGER_H
#define LAUNCH_MEDIA_MANAGER_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <gio/gio.h>
#include "core/launch-types.h"
#include "model/launch-item.h"
#include "media/launch-media-types.h"
#include "media/launch-media-backend.h"

G_BEGIN_DECLS

#define LAUNCH_TYPE_MEDIA_MANAGER (launch_media_manager_get_type ())
G_DECLARE_FINAL_TYPE(LaunchMediaManager, launch_media_manager, LAUNCH, MEDIA_MANAGER, GObject)

LaunchMediaManager *
launch_media_manager_new(
	LaunchConfig  *config,
	LaunchLibrary *library,
	LaunchService *service
);

/* -- backends -- */

gboolean
launch_media_manager_add_backend(
	LaunchMediaManager  *self,
	LaunchMediaBackend  *backend,
	GError             **error
);

LaunchMediaBackend *
launch_media_manager_get_backend(
	LaunchMediaManager *self,
	const gchar        *id
);

GPtrArray *
launch_media_manager_list_backends(
	LaunchMediaManager *self
);

gboolean
launch_media_manager_owns_item(
	LaunchMediaManager *self,
	LaunchItem         *item
);

gboolean
launch_media_parse_ref(
	const gchar  *provider_ref,
	gchar       **server_id,
	gchar       **ref
);

/* -- servers -- */

GPtrArray *
launch_media_manager_list_servers(
	LaunchMediaManager *self,
	const gchar        *backend
);

LaunchMediaServer *
launch_media_manager_get_server(
	LaunchMediaManager *self,
	const gchar        *id
);

LaunchMediaServer *
launch_media_manager_find_server(
	LaunchMediaManager *self,
	const gchar        *id_or_name
);

LaunchMediaServer *
launch_media_manager_get_item_server(
	LaunchMediaManager *self,
	LaunchItem         *item
);

/* -- libraries -- */

GPtrArray *
launch_media_manager_list_libraries(
	LaunchMediaManager *self,
	const gchar        *server
);

LaunchMediaLibrary *
launch_media_manager_find_library(
	LaunchMediaManager *self,
	const gchar        *server,
	const gchar        *library
);

gchar *
launch_media_manager_get_item_library(
	LaunchMediaManager *self,
	LaunchItem         *item
);

gboolean
launch_media_manager_set_library_in_all_items(
	LaunchMediaManager  *self,
	const gchar         *server,
	const gchar         *library,
	gboolean             in_all_items,
	GError             **error
);

gboolean
launch_media_manager_item_in_all_items(
	LaunchMediaManager *self,
	LaunchItem         *item
);

LaunchMediaServer *
launch_media_manager_new_server(
	LaunchMediaManager  *self,
	const gchar         *backend,
	const gchar         *name,
	const gchar         *url,
	GError             **error
);

gboolean
launch_media_manager_add_server(
	LaunchMediaManager  *self,
	LaunchMediaServer   *server,
	const gchar         *token,
	GError             **error
);

gboolean
launch_media_manager_update_server(
	LaunchMediaManager       *self,
	const LaunchMediaServer  *server,
	GError                  **error
);

gboolean
launch_media_manager_set_token(
	LaunchMediaManager  *self,
	const gchar         *server_id,
	const gchar         *token,
	GError             **error
);

gboolean
launch_media_manager_remove_server(
	LaunchMediaManager  *self,
	const gchar         *id,
	guint               *removed,
	GError             **error
);

gchar *
launch_media_manager_test_server(
	LaunchMediaManager  *self,
	const gchar         *id,
	GCancellable        *cancellable,
	GError             **error
);

/* -- signing in (blocking; thread-safe: never touches the library) -- */

gboolean
launch_media_manager_login_begin(
	LaunchMediaManager  *self,
	LaunchMediaServer   *server,
	LaunchMediaLogin    *login,
	GCancellable        *cancellable,
	GError             **error
);

LaunchMediaLoginStatus
launch_media_manager_login_finish(
	LaunchMediaManager  *self,
	LaunchMediaServer   *server,
	LaunchMediaLogin    *login,
	gchar              **token,
	GCancellable        *cancellable,
	GError             **error
);

GPtrArray *
launch_media_manager_discover(
	LaunchMediaManager  *self,
	LaunchMediaServer   *server,
	const gchar         *account_token,
	GCancellable        *cancellable,
	GError             **error
);

gboolean
launch_media_manager_choose_address(
	LaunchMediaManager           *self,
	LaunchMediaServer            *server,
	const LaunchMediaDiscovered  *discovered,
	GCancellable                 *cancellable,
	GError                      **error
);

/* -- sync -- */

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
);

void
launch_media_manager_sync_async(
	LaunchMediaManager  *self,
	const gchar         *server_id,
	gboolean             full,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

gboolean
launch_media_manager_sync_finish(
	LaunchMediaManager  *self,
	GAsyncResult        *result,
	guint               *added,
	guint               *updated,
	guint               *removed,
	GError             **error
);

gboolean
launch_media_manager_is_fetching_artwork(
	LaunchMediaManager *self
);

void
launch_media_manager_set_scheduled(
	LaunchMediaManager *self,
	gboolean            scheduled
);

/* -- browsing -- */

GPtrArray *
launch_media_manager_list_continue(
	LaunchMediaManager  *self,
	gboolean             refresh,
	GCancellable        *cancellable,
	GError             **error
);

void
launch_media_manager_list_continue_async(
	LaunchMediaManager  *self,
	gboolean             refresh,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

GPtrArray *
launch_media_manager_list_continue_finish(
	LaunchMediaManager  *self,
	GAsyncResult        *result,
	GError             **error
);

GPtrArray *
launch_media_manager_get_cached_continue(
	LaunchMediaManager *self
);

GPtrArray *
launch_media_manager_list_children(
	LaunchMediaManager  *self,
	LaunchItem          *item,
	const gchar         *ref,
	GCancellable        *cancellable,
	GError             **error
);

void
launch_media_manager_list_children_async(
	LaunchMediaManager  *self,
	LaunchItem          *item,
	const gchar         *ref,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

GPtrArray *
launch_media_manager_list_children_finish(
	LaunchMediaManager  *self,
	GAsyncResult        *result,
	GError             **error
);

LaunchMediaEntry *
launch_media_manager_find_entry(
	LaunchMediaManager  *self,
	LaunchItem          *item,
	const gchar         *spec,
	GCancellable        *cancellable,
	GError             **error
);

LaunchItem *
launch_media_manager_get_entry_item(
	LaunchMediaManager     *self,
	const LaunchMediaEntry *entry
);

/* -- playing and watched state -- */

LaunchSession *
launch_media_manager_play(
	LaunchMediaManager  *self,
	LaunchItem          *item,
	const gchar         *entry_ref,
	gint64               start,
	GError             **error
);

gboolean
launch_media_manager_set_played(
	LaunchMediaManager  *self,
	LaunchItem          *item,
	const gchar         *entry_ref,
	gboolean             played,
	GCancellable        *cancellable,
	GError             **error
);

void
launch_media_manager_set_played_async(
	LaunchMediaManager  *self,
	LaunchItem          *item,
	const gchar         *entry_ref,
	gboolean             played,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

gboolean
launch_media_manager_set_played_finish(
	LaunchMediaManager  *self,
	GAsyncResult        *result,
	GError             **error
);

G_END_DECLS

#endif /* LAUNCH_MEDIA_MANAGER_H */
