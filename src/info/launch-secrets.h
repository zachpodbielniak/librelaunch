/* launch-secrets.h - API keys for metadata sources, never in the config
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_SECRETS_H
#define LAUNCH_SECRETS_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <glib.h>

G_BEGIN_DECLS

gchar *
launch_secret_lookup(
	const gchar  *name,
	gchar       **where
);

gboolean
launch_secret_store(
	const gchar  *name,
	const gchar  *value,
	gchar       **where,
	GError      **error
);

gboolean
launch_secret_delete(
	const gchar  *name,
	GError      **error
);

gchar *
launch_secret_get_file(
	void
);

G_END_DECLS

#endif /* LAUNCH_SECRETS_H */
