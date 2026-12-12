/* launch-art-cache.h - downloaded artwork, stored by URL hash
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_ART_CACHE_H
#define LAUNCH_ART_CACHE_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <gio/gio.h>

G_BEGIN_DECLS

gchar *
launch_art_cache_get_dir(
	void
);

gchar *
launch_art_cache_get_path(
	const gchar *url
);

gchar *
launch_art_cache_fetch(
	GObject       *session,
	const gchar   *url,
	GCancellable  *cancellable,
	GError       **error
);

gchar *
launch_art_cache_fetch_full(
	GObject              *session,
	const gchar          *url,
	const gchar * const  *headers,
	const gchar          *cache_key,
	GCancellable         *cancellable,
	GError              **error
);

G_END_DECLS

#endif /* LAUNCH_ART_CACHE_H */
