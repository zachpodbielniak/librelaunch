/* launch-compat.h - ProtonDB tiers and Steam device verdicts
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_COMPAT_H
#define LAUNCH_COMPAT_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <glib.h>

G_BEGIN_DECLS

const gchar *
launch_compat_category_label(
	gint category
);

gchar *
launch_compat_device_name(
	const gchar *device
);

G_END_DECLS

#endif /* LAUNCH_COMPAT_H */
