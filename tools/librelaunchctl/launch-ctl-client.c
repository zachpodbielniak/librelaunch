/* launch-ctl-client.c - librelaunchctl's protocol client
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Blocking newline-delimited JSON-RPC 2.0 over the unix socket.  Events
 * that arrive while a call waits for its answer are queued for
 * ctl_client_next_event().  Error answers become CTL_ERROR errors whose
 * code is the exit status librelaunchctl should use.
 */

#include <string.h>
#include <gio/gunixsocketaddress.h>

#include "launch-ctl.h"

struct _CtlClient
{
	GSocketConnection *connection;
	GDataInputStream  *in;
	GOutputStream     *out;
	gint64             next_id;
	GQueue             events;
};

G_DEFINE_QUARK(librelaunchctl-error-quark, ctl_error)

/*
 * ctl_socket_path:
 *
 * -S wins, then -i NAME ($XDG_RUNTIME_DIR/librelaunch/NAME.sock), then
 * $LAUNCH_CONTROL_SOCKET, then the primary instance's control.sock.
 */
gchar *
ctl_socket_path(
	const gchar *socket,
	const gchar *instance
){
	g_autofree gchar *file = NULL;
	const gchar *env;

	if (socket != NULL)
		return g_strdup(socket);
	env = g_getenv("LAUNCH_CONTROL_SOCKET");
	if (instance == NULL && env != NULL && *env != '\0')
		return g_strdup(env);
	file = g_strdup_printf("%s.sock", instance != NULL ? instance : "control");
	return g_build_filename(g_get_user_runtime_dir(), "librelaunch", file, NULL);
}

CtlClient *
ctl_client_connect(
	const gchar  *path,
	GError      **error
){
	g_autoptr(GSocketClient) socket_client = g_socket_client_new();
	g_autoptr(GSocketAddress) address = g_unix_socket_address_new(path);
	g_autoptr(GError) local = NULL;
	GSocketConnection *connection;
	CtlClient *client;

	connection = g_socket_client_connect(socket_client, G_SOCKET_CONNECTABLE(address), NULL, &local);
	if (connection == NULL)
	{
		g_set_error(error, CTL_ERROR, CTL_EXIT_NO_INSTANCE,
		            "no librelaunch instance on %s (start one with `librelaunch` or `librelaunch --daemon`)", path);
		return NULL;
	}
	client = g_new0(CtlClient, 1);
	client->connection = connection;
	client->in = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection)));
	g_data_input_stream_set_newline_type(client->in, G_DATA_STREAM_NEWLINE_TYPE_LF);
	client->out = g_io_stream_get_output_stream(G_IO_STREAM(connection));
	g_queue_init(&client->events);
	return client;
}

void
ctl_client_free(
	CtlClient *client
){
	if (client == NULL)
		return;
	g_queue_clear_full(&client->events, (GDestroyNotify)json_object_unref);
	g_io_stream_close(G_IO_STREAM(client->connection), NULL, NULL);
	g_object_unref(client->in);
	g_object_unref(client->connection);
	g_free(client);
}

static JsonObject *
read_message(
	CtlClient  *client,
	GError    **error
){
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autofree gchar *line = NULL;
	g_autoptr(GError) local = NULL;
	gsize length;
	JsonNode *root;

	line = g_data_input_stream_read_line(client->in, &length, NULL, &local);
	if (line == NULL)
	{
		g_set_error(error, CTL_ERROR, CTL_EXIT_ERROR, "the instance closed the connection%s%s",
		            local != NULL ? ": " : "", local != NULL ? local->message : "");
		return NULL;
	}
	if (!json_parser_load_from_data(parser, line, (gssize)length, &local))
	{
		g_set_error(error, CTL_ERROR, CTL_EXIT_ERROR, "bad answer from the instance: %s", local->message);
		return NULL;
	}
	root = json_parser_get_root(parser);
	if (root == NULL || !JSON_NODE_HOLDS_OBJECT(root))
	{
		g_set_error_literal(error, CTL_ERROR, CTL_EXIT_ERROR, "bad answer from the instance");
		return NULL;
	}
	return json_object_ref(json_node_get_object(root));
}

/* the exit status for a JSON-RPC error code */
static gint
exit_for_code(
	gint64 code
){
	if (code == -32601 || code == CTL_ERROR_BASE + CTL_LAUNCH_NOT_FOUND)
		return CTL_EXIT_NOT_FOUND;
	if (code == CTL_ERROR_BASE + CTL_LAUNCH_CONFLICT)
		return CTL_EXIT_CONFLICT;
	if (code == -32602 || code == -32600 || code == CTL_ERROR_BASE + CTL_LAUNCH_INVALID)
		return CTL_EXIT_USAGE;
	if (code == CTL_ERROR_BASE + CTL_LAUNCH_DENIED)
		return CTL_EXIT_DENIED;
	return CTL_EXIT_ERROR;
}

JsonNode *
ctl_client_call(
	CtlClient    *client,
	const gchar  *method,
	JsonObject   *params,
	GError      **error
){
	g_autoptr(JsonObject) request = json_object_new();
	g_autoptr(JsonNode) root = NULL;
	g_autofree gchar *text = NULL;
	g_autoptr(GError) local = NULL;
	gint64 id;

	id = ++client->next_id;
	json_object_set_string_member(request, "jsonrpc", "2.0");
	json_object_set_int_member(request, "id", id);
	json_object_set_string_member(request, "method", method);
	if (params != NULL)
		json_object_set_object_member(request, "params", json_object_ref(params));
	root = json_node_init_object(json_node_alloc(), request);
	text = json_to_string(root, FALSE);
	if (!g_output_stream_write_all(client->out, text, strlen(text), NULL, NULL, &local) ||
	    !g_output_stream_write_all(client->out, "\n", 1, NULL, NULL, &local))
	{
		g_set_error(error, CTL_ERROR, CTL_EXIT_ERROR, "cannot send: %s", local->message);
		return NULL;
	}
	for (;;)
	{
		g_autoptr(JsonObject) message = read_message(client, error);

		if (message == NULL)
			return NULL;
		if (json_object_has_member(message, "method"))
		{
			if (json_object_has_member(message, "params") &&
			    JSON_NODE_HOLDS_OBJECT(json_object_get_member(message, "params")))
				g_queue_push_tail(&client->events, json_object_ref(json_object_get_object_member(message, "params")));
			continue;
		}
		if (json_object_get_int_member_with_default(message, "id", -1) != id)
			continue;
		if (json_object_has_member(message, "error") &&
		    JSON_NODE_HOLDS_OBJECT(json_object_get_member(message, "error")))
		{
			JsonObject *rpc = json_object_get_object_member(message, "error");

			g_set_error_literal(error, CTL_ERROR, exit_for_code(json_object_get_int_member_with_default(rpc, "code", 0)),
			                    json_object_get_string_member_with_default(rpc, "message", "unknown error"));
			return NULL;
		}
		if (!json_object_has_member(message, "result"))
			return json_node_init_null(json_node_alloc());
		return json_node_copy(json_object_get_member(message, "result"));
	}
}

JsonObject *
ctl_client_next_event(
	CtlClient  *client,
	GError    **error
){
	if (!g_queue_is_empty(&client->events))
		return g_queue_pop_head(&client->events);
	for (;;)
	{
		g_autoptr(JsonObject) message = read_message(client, error);

		if (message == NULL)
			return NULL;
		if (json_object_has_member(message, "method") && json_object_has_member(message, "params") &&
		    JSON_NODE_HOLDS_OBJECT(json_object_get_member(message, "params")))
			return json_object_ref(json_object_get_object_member(message, "params"));
	}
}
