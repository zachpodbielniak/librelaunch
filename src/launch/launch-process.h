/* launch-process.h - finding processes a launcher started indirectly
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Steam and Lutris start games through their own clients, so the game is
 * not our child.  These helpers find such processes by their command line
 * in /proc, for external session tracking.
 */

#ifndef LAUNCH_PROCESS_H
#define LAUNCH_PROCESS_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <glib.h>

G_BEGIN_DECLS

GArray *
launch_process_find(
	const gchar *pattern
);

gchar *
launch_process_get_cmdline(
	gint pid
);

guint
launch_process_signal_all(
	GArray *pids,
	gint    signum
);

G_END_DECLS

#endif /* LAUNCH_PROCESS_H */
