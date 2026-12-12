/* launch-importer.h - providers that find items on their own
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_IMPORTER_H
#define LAUNCH_IMPORTER_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <gio/gio.h>
#include "core/launch-types.h"
#include "model/launch-item.h"

G_BEGIN_DECLS

/**
 * LaunchScanResult:
 * @provider_ref: the provider's reference, unique within the provider
 * @title: the display name
 * @kind: what the item is
 * @icon: (nullable): an icon name or image path
 * @description: (nullable): a description
 * @cover: (nullable): a local cover image the provider already has
 * @hero: (nullable): a local hero image the provider already has
 * @logo: (nullable): a local logo image the provider already has
 * @fields: (nullable) (element-type utf8 utf8): metadata fields the
 *   provider knows ("year", "genres", "media_position"), stored with the
 *   provider as their source (a value you set yourself is never replaced);
 *   create it with launch_scan_result_set_field()
 *
 * One item found by a scan.  Plain data: an importer fills it on a worker
 * thread and the library merges it on the main context.  Append-only.
 */
typedef struct
{
	gchar          *provider_ref;
	gchar          *title;
	LaunchItemKind  kind;
	gchar          *icon;
	gchar          *description;
	gchar          *cover;
	gchar          *hero;
	gchar          *logo;
	GHashTable     *fields;
} LaunchScanResult;

#define LAUNCH_TYPE_SCAN_RESULT (launch_scan_result_get_type ())
GType
launch_scan_result_get_type(
	void
) G_GNUC_CONST;

LaunchScanResult *
launch_scan_result_new(
	const gchar    *provider_ref,
	const gchar    *title,
	LaunchItemKind  kind
);

LaunchScanResult *
launch_scan_result_copy(
	const LaunchScanResult *result
);

void
launch_scan_result_set_field(
	LaunchScanResult *result,
	const gchar      *key,
	const gchar      *value
);

void
launch_scan_result_free(
	LaunchScanResult *result
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchScanResult, launch_scan_result_free)

#define LAUNCH_TYPE_IMPORTER (launch_importer_get_type ())
G_DECLARE_INTERFACE(LaunchImporter, launch_importer, LAUNCH, IMPORTER, GObject)

/**
 * LaunchImporterInterface:
 * @parent_iface: the parent interface
 * @scan: finds the provider's items; runs on a worker thread, so it must
 *   only read its own state and the filesystem (never the library or
 *   any GTK object); returns a #GPtrArray of #LaunchScanResult; required
 * @get_watch_paths: the files and directories whose changes mean new or
 *   gone items (`library.watch`); optional, defaults to none
 *
 * Implemented by providers that discover items themselves: desktop
 * entries, flatpaks, AppImage folders, Steam and Lutris libraries, ROM
 * folders.  launch_service_scan_async() runs @scan off the main context
 * and merges the results into the library.
 */
struct _LaunchImporterInterface
{
	GTypeInterface parent_iface;

	GPtrArray *(*scan)(LaunchImporter *self, GCancellable *cancellable, GError **error);
	gchar    **(*get_watch_paths)(LaunchImporter *self);

	/*< private >*/
	gpointer padding[7];
};

GPtrArray *
launch_importer_scan(
	LaunchImporter  *self,
	GCancellable    *cancellable,
	GError         **error
);

gchar **
launch_importer_get_watch_paths(
	LaunchImporter *self
);

G_END_DECLS

#endif /* LAUNCH_IMPORTER_H */
