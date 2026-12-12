/* launch-enums.h - GTypes for librelaunch's public enums
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Every public enum and flags type is registered here so it can be used
 * in properties, signals and GI.  The enums themselves are declared beside
 * the type that owns them.
 */

#ifndef LAUNCH_ENUMS_H
#define LAUNCH_ENUMS_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <glib-object.h>

G_BEGIN_DECLS

#define LAUNCH_TYPE_ERROR (launch_error_get_type ())
GType
launch_error_get_type(
	void
) G_GNUC_CONST;

#define LAUNCH_TYPE_ITEM_KIND (launch_item_kind_get_type ())
GType
launch_item_kind_get_type(
	void
) G_GNUC_CONST;

#define LAUNCH_TYPE_ITEM_STATUS (launch_item_status_get_type ())
GType
launch_item_status_get_type(
	void
) G_GNUC_CONST;

#define LAUNCH_TYPE_ARTWORK_KIND (launch_artwork_kind_get_type ())
GType
launch_artwork_kind_get_type(
	void
) G_GNUC_CONST;

const gchar *
launch_enum_to_nick(
	GType  enum_type,
	gint   value
);

gboolean
launch_enum_from_nick(
	GType         enum_type,
	const gchar  *nick,
	gint         *value
);

G_END_DECLS

#endif /* LAUNCH_ENUMS_H */
