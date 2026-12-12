/* launch-control-client.h - a blocking client for the control socket
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Used by a second librelaunch process to hand work to the primary
 * instance (raise its window, forward a launch).  librelaunchctl has its
 * own copy of the protocol so it links no librelaunch code.
 */

#ifndef LAUNCH_CONTROL_CLIENT_H
#define LAUNCH_CONTROL_CLIENT_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <gio/gio.h>
#include <json-glib/json-glib.h>

G_BEGIN_DECLS

#define LAUNCH_TYPE_CONTROL_CLIENT (launch_control_client_get_type ())
G_DECLARE_FINAL_TYPE(LaunchControlClient, launch_control_client, LAUNCH, CONTROL_CLIENT, GObject)

LaunchControlClient *
launch_control_client_connect(
	const gchar  *path,
	GError      **error
);

JsonNode *
launch_control_client_call(
	LaunchControlClient  *self,
	const gchar          *method,
	JsonObject           *params,
	GError              **error
);

gboolean
launch_control_client_subscribe(
	LaunchControlClient  *self,
	const gchar * const  *topics,
	GError              **error
);

JsonObject *
launch_control_client_next_event(
	LaunchControlClient  *self,
	GError              **error
);

gboolean
launch_control_forward_launch(
	const gchar  *item_id,
	const gchar  *profile,
	gboolean      wait,
	JsonObject  **session,
	gint         *exit_status,
	GError      **error
);

gboolean
launch_control_forward_session(
	const gchar  *path,
	const gchar  *method,
	JsonObject   *params,
	gboolean      wait,
	JsonObject  **session,
	gint         *exit_status,
	GError      **error
);

G_END_DECLS

#endif /* LAUNCH_CONTROL_CLIENT_H */
