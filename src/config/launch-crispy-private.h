/* launch-crispy-private.h - compiling C files with crispy (library-private)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Shared by config.c and the crispy plugin runtime.  Not installed and not
 * part of the GIR: crispy is a private dependency.
 */

#ifndef LAUNCH_CRISPY_PRIVATE_H
#define LAUNCH_CRISPY_PRIVATE_H

#include <gmodule.h>

G_BEGIN_DECLS

gchar *
launch_crispy_include_flags(
	void
);

gchar *
launch_crispy_compile(
	const gchar  *source_path,
	gboolean      force,
	GError      **error
);

GModule *
launch_crispy_open(
	const gchar  *so_path,
	GError      **error
);

G_END_DECLS

#endif /* LAUNCH_CRISPY_PRIVATE_H */
