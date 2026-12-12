/* launch-control-private.h - wiring between the server and its methods
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_CONTROL_PRIVATE_H
#define LAUNCH_CONTROL_PRIVATE_H

#include "librelaunch.h"

G_BEGIN_DECLS

/* registers every library method (items.*, launch, sessions.*, ...) */
void
launch_control_methods_register(
	LaunchControlServer *server
);

/* forwards library, session and config signals as events; returns a
 * handle freed with launch_control_events_free() */
gpointer
launch_control_events_connect(
	LaunchControlServer *server
);

void
launch_control_events_free(
	gpointer events
);

/* a GError as a JSON-RPC error code */
gint
launch_control_error_code(
	const GError *error
);

G_END_DECLS

#endif /* LAUNCH_CONTROL_PRIVATE_H */
