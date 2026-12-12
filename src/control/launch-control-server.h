/* launch-control-server.h - the local JSON-RPC control socket
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Newline-delimited JSON-RPC 2.0 over a unix socket in
 * $XDG_RUNTIME_DIR/librelaunch (directory 0700, socket 0600, peers must be
 * the same user).  The process that binds it is the primary instance.
 * See docs/control/protocol.org.
 */

#ifndef LAUNCH_CONTROL_SERVER_H
#define LAUNCH_CONTROL_SERVER_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <gio/gio.h>
#include <json-glib/json-glib.h>
#include "core/launch-types.h"

G_BEGIN_DECLS

/**
 * LAUNCH_CONTROL_MAX_FRAME:
 *
 * The largest request or response line accepted, in bytes (16 MiB).
 */
#define LAUNCH_CONTROL_MAX_FRAME (16 * 1024 * 1024)

/**
 * LAUNCH_CONTROL_ERROR_BASE:
 *
 * JSON-RPC error codes for #LaunchError values are this plus the
 * #LaunchError code; the error's `data.name` is its nick.
 */
#define LAUNCH_CONTROL_ERROR_BASE 1000

#define LAUNCH_TYPE_CONTROL_INVOCATION (launch_control_invocation_get_type ())
G_DECLARE_FINAL_TYPE(LaunchControlInvocation, launch_control_invocation, LAUNCH, CONTROL_INVOCATION, GObject)

#define LAUNCH_TYPE_CONTROL_SERVER (launch_control_server_get_type ())
G_DECLARE_FINAL_TYPE(LaunchControlServer, launch_control_server, LAUNCH, CONTROL_SERVER, GObject)

/**
 * LaunchControlMethodFunc:
 * @server: the server
 * @invocation: the call; answer it now or later with
 *   launch_control_invocation_return_value() or _return_error()
 * @user_data: data given at registration
 *
 * Handles one method call.
 */
typedef void (*LaunchControlMethodFunc)(LaunchControlServer     *server,
                                        LaunchControlInvocation *invocation,
                                        gpointer                 user_data);

gchar *
launch_control_default_socket_path(
	const gchar *name
);

LaunchControlServer *
launch_control_server_new(
	LaunchApp *app
);

LaunchApp *
launch_control_server_get_app(
	LaunchControlServer *self
);

gboolean
launch_control_server_start(
	LaunchControlServer  *self,
	const gchar          *path,
	GError              **error
);

void
launch_control_server_stop(
	LaunchControlServer *self
);

const gchar *
launch_control_server_get_path(
	LaunchControlServer *self
);

gboolean
launch_control_server_is_running(
	LaunchControlServer *self
);

void
launch_control_server_register_method(
	LaunchControlServer     *self,
	const gchar             *name,
	const gchar             *description,
	LaunchControlMethodFunc  func,
	gpointer                 user_data,
	GDestroyNotify           destroy
);

gboolean
launch_control_server_unregister_method(
	LaunchControlServer *self,
	const gchar         *name
);

gchar **
launch_control_server_list_methods(
	LaunchControlServer *self
);

void
launch_control_server_emit_event(
	LaunchControlServer *self,
	const gchar         *topic,
	const gchar         *type,
	JsonNode            *data
);

guint
launch_control_server_get_n_clients(
	LaunchControlServer *self
);

const gchar *
launch_control_invocation_get_method(
	LaunchControlInvocation *self
);

JsonObject *
launch_control_invocation_get_params(
	LaunchControlInvocation *self
);

const gchar *
launch_control_invocation_get_string(
	LaunchControlInvocation  *self,
	const gchar              *member,
	gboolean                  required,
	GError                  **error
);

gint64
launch_control_invocation_get_int(
	LaunchControlInvocation *self,
	const gchar             *member,
	gint64                   fallback
);

gboolean
launch_control_invocation_get_bool(
	LaunchControlInvocation *self,
	const gchar             *member,
	gboolean                 fallback
);

void
launch_control_invocation_return_value(
	LaunchControlInvocation *self,
	JsonNode                *result
);

void
launch_control_invocation_return_error(
	LaunchControlInvocation *self,
	const GError            *error
);

void
launch_control_invocation_return_error_literal(
	LaunchControlInvocation *self,
	gint                     code,
	const gchar             *message
);

G_END_DECLS

#endif /* LAUNCH_CONTROL_SERVER_H */
