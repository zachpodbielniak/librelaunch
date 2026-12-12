/* launch-session-private.h - the service's view of a session
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_SESSION_PRIVATE_H
#define LAUNCH_SESSION_PRIVATE_H

#include "librelaunch.h"

G_BEGIN_DECLS

struct _LaunchSession
{
	GObject             parent_instance;

	gint64              id;
	LaunchItem         *item;
	gchar              *profile_id;
	LaunchCommand      *command;
	GSubprocess        *subprocess;
	gchar              *scope;
	gchar              *log_path;
	gchar              *post_exit;          /* shell command run after exit */
	gint                pid;
	gint64              started;
	gint64              started_monotonic;
	gint64              ended;
	gint                exit_status;
	LaunchSessionState  state;
	guint               kill_timeout;       /* SIGKILL after a stop, if needed */
	GArray             *external_pids;      /* gint: the program's processes when a
	                                         * launcher (Steam) started it, or NULL */
};

LaunchSession *
launch_session_new_running(
	LaunchItem    *item,
	const gchar   *profile_id,
	LaunchCommand *command,
	GSubprocess   *subprocess,
	const gchar   *scope,
	const gchar   *log_path
);

void
launch_session_mark_exited(
	LaunchSession *self,
	gint           exit_status
);

G_END_DECLS

#endif /* LAUNCH_SESSION_PRIVATE_H */
