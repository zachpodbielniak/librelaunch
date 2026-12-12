/* launch-service.h - launching, stopping and scanning
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_SERVICE_H
#define LAUNCH_SERVICE_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <gio/gio.h>
#include "core/launch-types.h"
#include "model/launch-item.h"
#include "model/launch-profile.h"
#include "launch/launch-command.h"
#include "launch/launch-session.h"
#include "provider/launch-provider-registry.h"
#include "info/launch-metadata.h"

G_BEGIN_DECLS

#define LAUNCH_TYPE_SERVICE (launch_service_get_type ())
G_DECLARE_FINAL_TYPE(LaunchService, launch_service, LAUNCH, SERVICE, GObject)

LaunchService *
launch_service_new(
	LaunchConfig  *config,
	LaunchLibrary *library
);

LaunchProviderRegistry *
launch_service_get_providers(
	LaunchService *self
);

GListModel *
launch_service_get_sessions(
	LaunchService *self
);

LaunchSession *
launch_service_find_session(
	LaunchService *self,
	const gchar   *item_id
);

LaunchCommand *
launch_service_build_command(
	LaunchService  *self,
	LaunchItem     *item,
	LaunchProfile  *profile,
	GError        **error
);

LaunchSession *
launch_service_launch(
	LaunchService  *self,
	LaunchItem     *item,
	const gchar    *profile,
	GError        **error
);

gboolean
launch_service_stop(
	LaunchService  *self,
	LaunchSession  *session,
	gboolean        force,
	GError        **error
);

gboolean
launch_service_get_uses_scopes(
	LaunchService *self
);

void
launch_service_set_uses_scopes(
	LaunchService *self,
	gboolean       uses_scopes
);

void
launch_service_scan_async(
	LaunchService       *self,
	const gchar         *provider_id,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

gboolean
launch_service_scan_finish(
	LaunchService  *self,
	GAsyncResult   *result,
	guint          *added,
	guint          *updated,
	GError        **error
);

gboolean
launch_service_is_provider_enabled(
	LaunchService *self,
	const gchar   *provider_id
);

gchar **
launch_wrapper_to_argv(
	const gchar  *wrapper,
	GError      **error
);

LaunchMetadataFetcher *
launch_service_get_metadata(
	LaunchService *self
);

void
launch_service_fetch_metadata_async(
	LaunchService        *self,
	LaunchItem           *item,
	const gchar * const  *sources,
	gboolean              force,
	GCancellable         *cancellable,
	GAsyncReadyCallback   callback,
	gpointer              user_data
);

gboolean
launch_service_fetch_metadata_finish(
	LaunchService   *self,
	GAsyncResult    *result,
	guint           *changes,
	gchar         ***warnings,
	GError         **error
);

G_END_DECLS

#endif /* LAUNCH_SERVICE_H */
