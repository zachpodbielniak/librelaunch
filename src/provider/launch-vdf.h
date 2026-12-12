/* launch-vdf.h - Valve's text KeyValues (.vdf, .acf)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_VDF_H
#define LAUNCH_VDF_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <glib.h>

G_BEGIN_DECLS

GVariant *
launch_vdf_parse(
	const gchar  *text,
	GError      **error
);

GVariant *
launch_vdf_parse_file(
	const gchar  *path,
	GError      **error
);

const gchar *
launch_vdf_lookup_string(
	GVariant    *dict,
	const gchar *path
);

GVariant *
launch_vdf_lookup_dict(
	GVariant    *dict,
	const gchar *path
);

G_END_DECLS

#endif /* LAUNCH_VDF_H */
