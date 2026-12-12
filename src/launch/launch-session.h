/* launch-session.h - one running (or finished) launch
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_SESSION_H
#define LAUNCH_SESSION_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <glib-object.h>
#include "core/launch-types.h"
#include "model/launch-item.h"
#include "launch/launch-command.h"

G_BEGIN_DECLS

/**
 * LaunchSessionState:
 * @LAUNCH_SESSION_RUNNING: the process runs
 * @LAUNCH_SESSION_EXITED: it exited (see the exit status)
 *
 * Append-only.
 */
typedef enum
{
	LAUNCH_SESSION_RUNNING,
	LAUNCH_SESSION_EXITED
} LaunchSessionState;

#define LAUNCH_TYPE_SESSION_STATE (launch_session_state_get_type ())
GType
launch_session_state_get_type(
	void
) G_GNUC_CONST;

#define LAUNCH_TYPE_SESSION (launch_session_get_type ())
G_DECLARE_FINAL_TYPE(LaunchSession, launch_session, LAUNCH, SESSION, GObject)

gint64
launch_session_get_id(
	LaunchSession *self
);

LaunchItem *
launch_session_get_item(
	LaunchSession *self
);

const gchar *
launch_session_get_profile_id(
	LaunchSession *self
);

LaunchCommand *
launch_session_get_command(
	LaunchSession *self
);

gint
launch_session_get_pid(
	LaunchSession *self
);

const gchar *
launch_session_get_scope(
	LaunchSession *self
);

const gchar *
launch_session_get_log_path(
	LaunchSession *self
);

gint64
launch_session_get_started(
	LaunchSession *self
);

gint64
launch_session_get_ended(
	LaunchSession *self
);

LaunchSessionState
launch_session_get_state(
	LaunchSession *self
);

gint
launch_session_get_exit_status(
	LaunchSession *self
);

gint64
launch_session_get_elapsed(
	LaunchSession *self
);

G_END_DECLS

#endif /* LAUNCH_SESSION_H */
