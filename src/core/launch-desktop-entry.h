/* launch-desktop-entry.h - an item as a .desktop file for other launchers
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_DESKTOP_ENTRY_H
#define LAUNCH_DESKTOP_ENTRY_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <glib.h>
#include "core/launch-types.h"

G_BEGIN_DECLS

gchar *
launch_desktop_entry_get_path(
	const gchar *item_id
);

gchar *
launch_desktop_entry_export(
	LaunchLibrary  *library,
	LaunchItem     *item,
	GError        **error
);

gboolean
launch_desktop_entry_remove(
	const gchar  *item_id,
	GError      **error
);

G_END_DECLS

#endif /* LAUNCH_DESKTOP_ENTRY_H */
