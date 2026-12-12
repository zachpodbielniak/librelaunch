/* launch-importer.c - providers that find items on their own
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "librelaunch.h"

G_DEFINE_BOXED_TYPE(LaunchScanResult, launch_scan_result, launch_scan_result_copy, launch_scan_result_free)

/**
 * launch_scan_result_new:
 * @provider_ref: the provider's reference
 * @title: the display name
 * @kind: what the item is
 *
 * Returns: (transfer full): a new result; fill the optional fields
 *   directly (they are freed with g_free())
 */
LaunchScanResult *
launch_scan_result_new(
	const gchar    *provider_ref,
	const gchar    *title,
	LaunchItemKind  kind
){
	LaunchScanResult *result;

	g_return_val_if_fail(provider_ref != NULL, NULL);
	g_return_val_if_fail(title != NULL, NULL);

	result = g_new0(LaunchScanResult, 1);
	result->provider_ref = g_strdup(provider_ref);
	result->title = g_strdup(title);
	result->kind = kind;
	return result;
}

/**
 * launch_scan_result_copy:
 * @result: a #LaunchScanResult
 *
 * Returns: (transfer full): an independent copy
 */
LaunchScanResult *
launch_scan_result_copy(
	const LaunchScanResult *result
){
	LaunchScanResult *copy;

	g_return_val_if_fail(result != NULL, NULL);
	copy = launch_scan_result_new(result->provider_ref, result->title, result->kind);
	copy->icon = g_strdup(result->icon);
	copy->description = g_strdup(result->description);
	copy->cover = g_strdup(result->cover);
	copy->hero = g_strdup(result->hero);
	return copy;
}

/**
 * launch_scan_result_free:
 * @result: (nullable): a #LaunchScanResult
 */
void
launch_scan_result_free(
	LaunchScanResult *result
){
	if (result == NULL)
		return;
	g_free(result->provider_ref);
	g_free(result->title);
	g_free(result->icon);
	g_free(result->description);
	g_free(result->cover);
	g_free(result->hero);
	g_free(result);
}

/**
 * LaunchImporter:
 *
 * The interface of providers that discover items themselves.
 */
G_DEFINE_INTERFACE(LaunchImporter, launch_importer, G_TYPE_OBJECT)

static void
launch_importer_default_init(
	LaunchImporterInterface *iface
){
	(void)iface;
}

/**
 * launch_importer_scan:
 * @self: a #LaunchImporter
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * Runs the importer's scan (blocking; call it from a worker thread).  An
 * implementation without @scan reports %LAUNCH_ERROR_NOT_SUPPORTED.
 *
 * Returns: (transfer container) (element-type LaunchScanResult)
 *   (nullable): the items found; unreffing the array frees them
 */
GPtrArray *
launch_importer_scan(
	LaunchImporter  *self,
	GCancellable    *cancellable,
	GError         **error
){
	LaunchImporterInterface *iface;

	g_return_val_if_fail(LAUNCH_IS_IMPORTER(self), NULL);

	iface = LAUNCH_IMPORTER_GET_IFACE(self);
	if (iface->scan == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_SUPPORTED, "%s cannot scan", G_OBJECT_TYPE_NAME(self));
		return NULL;
	}
	return iface->scan(self, cancellable, error);
}

/**
 * launch_importer_get_watch_paths:
 * @self: a #LaunchImporter
 *
 * Returns: (transfer full) (array zero-terminated=1): files and
 *   directories to watch for changes (`library.watch`); empty when the
 *   importer has none
 */
gchar **
launch_importer_get_watch_paths(
	LaunchImporter *self
){
	LaunchImporterInterface *iface;

	g_return_val_if_fail(LAUNCH_IS_IMPORTER(self), NULL);
	iface = LAUNCH_IMPORTER_GET_IFACE(self);
	if (iface->get_watch_paths == NULL)
		return g_new0(gchar *, 1);
	return iface->get_watch_paths(self);
}
