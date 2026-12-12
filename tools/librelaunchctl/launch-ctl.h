/* launch-ctl.h - librelaunchctl internals
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * librelaunchctl speaks the control protocol (docs/control/protocol.org)
 * itself and links no librelaunch code, so it builds without GTK, SQLite
 * or LQL headers.
 */

#ifndef LAUNCH_CTL_H
#define LAUNCH_CTL_H

#include <gio/gio.h>
#include <json-glib/json-glib.h>

G_BEGIN_DECLS

/* exit status, shared with the docs and the completion */
#define CTL_EXIT_OK           0
#define CTL_EXIT_ERROR        1
#define CTL_EXIT_USAGE        2
#define CTL_EXIT_NOT_FOUND    3
#define CTL_EXIT_CONFLICT     4
#define CTL_EXIT_DENIED       6
#define CTL_EXIT_NO_INSTANCE  7

/* the control protocol's error codes for LaunchError values */
#define CTL_ERROR_BASE        1000
#define CTL_LAUNCH_NOT_FOUND  3
#define CTL_LAUNCH_CONFLICT   4
#define CTL_LAUNCH_INVALID    5
#define CTL_LAUNCH_DENIED     13

#define CTL_ERROR (ctl_error_quark ())

/* CTL_ERROR codes: CTL_EXIT_* values */
GQuark
ctl_error_quark(
	void
);

typedef struct _CtlClient CtlClient;

gchar *
ctl_socket_path(
	const gchar *socket,
	const gchar *instance
);

CtlClient *
ctl_client_connect(
	const gchar  *path,
	GError      **error
);

void
ctl_client_free(
	CtlClient *client
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(CtlClient, ctl_client_free)

JsonNode *
ctl_client_call(
	CtlClient    *client,
	const gchar  *method,
	JsonObject   *params,
	GError      **error
);

JsonObject *
ctl_client_next_event(
	CtlClient  *client,
	GError    **error
);

gint
ctl_mcp_run(
	const gchar *socket_path
);

G_END_DECLS

#endif /* LAUNCH_CTL_H */
