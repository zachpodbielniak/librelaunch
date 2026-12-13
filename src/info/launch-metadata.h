/* launch-metadata.h - fetching and applying metadata
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_METADATA_H
#define LAUNCH_METADATA_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <gio/gio.h>
#include "core/launch-types.h"
#include "info/launch-info-provider.h"

G_BEGIN_DECLS

#define LAUNCH_TYPE_METADATA_FETCHER (launch_metadata_fetcher_get_type ())
G_DECLARE_FINAL_TYPE(LaunchMetadataFetcher, launch_metadata_fetcher, LAUNCH, METADATA_FETCHER, GObject)

LaunchMetadataFetcher *
launch_metadata_fetcher_new(
	LaunchConfig *config
);

gboolean
launch_metadata_fetcher_register(
	LaunchMetadataFetcher  *self,
	LaunchInfoProvider     *provider,
	GError                **error
);

LaunchInfoProvider *
launch_metadata_fetcher_lookup(
	LaunchMetadataFetcher *self,
	const gchar           *id
);

GPtrArray *
launch_metadata_fetcher_list(
	LaunchMetadataFetcher *self
);

void
launch_metadata_fetcher_fetch_async(
	LaunchMetadataFetcher *self,
	LaunchItem            *item,
	const gchar * const   *sources,
	GCancellable          *cancellable,
	GAsyncReadyCallback    callback,
	gpointer               user_data
);

LaunchMetadataRecord *
launch_metadata_fetcher_fetch_finish(
	LaunchMetadataFetcher   *self,
	GAsyncResult            *result,
	gchar                 ***warnings,
	GError                 **error
);

void
launch_metadata_fetcher_list_artwork_async(
	LaunchMetadataFetcher *self,
	LaunchItem            *item,
	LaunchArtworkKind      kind,
	const gchar           *search,
	GCancellable          *cancellable,
	GAsyncReadyCallback    callback,
	gpointer               user_data
);

GPtrArray *
launch_metadata_fetcher_list_artwork_finish(
	LaunchMetadataFetcher   *self,
	GAsyncResult            *result,
	gchar                 ***warnings,
	GError                 **error
);

void
launch_metadata_fetcher_download_async(
	LaunchMetadataFetcher *self,
	const gchar           *url,
	GCancellable          *cancellable,
	GAsyncReadyCallback    callback,
	gpointer               user_data
);

gchar *
launch_metadata_fetcher_download_finish(
	LaunchMetadataFetcher  *self,
	GAsyncResult           *result,
	GError                **error
);

guint
launch_metadata_apply(
	LaunchLibrary               *library,
	LaunchItem                  *item,
	const LaunchMetadataRecord  *record,
	gboolean                     force,
	GError                     **error
);

G_END_DECLS

#endif /* LAUNCH_METADATA_H */
