/* launch-control-client.c - a blocking client for the control socket
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * One request at a time over a blocking connection.  Events that arrive
 * while waiting for an answer are queued for launch_control_client_
 * next_event(), so a caller can subscribe, launch, then wait for its
 * session's "exited" event without losing anything in between.
 */

#include <string.h>
#include <gio/gunixsocketaddress.h>

#include "librelaunch.h"
#include "control/launch-control-private.h"

struct _LaunchControlClient
{
	GObject             parent_instance;

	GSocketConnection  *connection;
	GDataInputStream   *in;
	GOutputStream      *out;
	gint64              next_id;
	GQueue              events;     /* JsonObject params of queued events */
};

G_DEFINE_FINAL_TYPE(LaunchControlClient, launch_control_client, G_TYPE_OBJECT)

static void
launch_control_client_finalize(
	GObject *object
){
	LaunchControlClient *self = LAUNCH_CONTROL_CLIENT(object);

	g_queue_clear_full(&self->events, (GDestroyNotify)json_object_unref);
	if (self->connection != NULL)
		g_io_stream_close(G_IO_STREAM(self->connection), NULL, NULL);
	g_clear_object(&self->in);
	g_clear_object(&self->connection);
	G_OBJECT_CLASS(launch_control_client_parent_class)->finalize(object);
}

static void
launch_control_client_class_init(
	LaunchControlClientClass *klass
){
	G_OBJECT_CLASS(klass)->finalize = launch_control_client_finalize;
}

static void
launch_control_client_init(
	LaunchControlClient *self
){
	g_queue_init(&self->events);
}

/**
 * launch_control_client_connect:
 * @path: (nullable): the socket; %NULL uses launch_control_default_socket_path()
 * @error: return location for a #GError
 *
 * Connects to the primary instance.  No instance answering is
 * %LAUNCH_ERROR_NO_INSTANCE.
 *
 * Returns: (transfer full) (nullable): a client, or %NULL
 */
LaunchControlClient *
launch_control_client_connect(
	const gchar  *path,
	GError      **error
){
	g_autoptr(GSocketClient) socket_client = NULL;
	g_autoptr(GSocketAddress) address = NULL;
	g_autoptr(GError) local = NULL;
	g_autofree gchar *default_path = NULL;
	LaunchControlClient *self;
	GSocketConnection *connection;

	if (path == NULL)
		path = default_path = launch_control_default_socket_path(NULL);
	socket_client = g_socket_client_new();
	address = g_unix_socket_address_new(path);
	connection = g_socket_client_connect(socket_client, G_SOCKET_CONNECTABLE(address), NULL, &local);
	if (connection == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NO_INSTANCE, "no librelaunch instance on %s (%s)", path,
		            local->message);
		return NULL;
	}
	self = g_object_new(LAUNCH_TYPE_CONTROL_CLIENT, NULL);
	self->connection = connection;
	self->in = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection)));
	g_data_input_stream_set_newline_type(self->in, G_DATA_STREAM_NEWLINE_TYPE_LF);
	self->out = g_io_stream_get_output_stream(G_IO_STREAM(connection));
	return self;
}

/* reads one message; NULL at end of stream (with @error set) */
static JsonObject *
read_message(
	LaunchControlClient  *self,
	GError              **error
){
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autofree gchar *line = NULL;
	gsize length;
	JsonNode *root;

	line = g_data_input_stream_read_line(self->in, &length, NULL, error);
	if (line == NULL)
	{
		if (error != NULL && *error == NULL)
			g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_CONTROL, "the instance closed the connection");
		return NULL;
	}
	if (!json_parser_load_from_data(parser, line, (gssize)length, error))
		return NULL;
	root = json_parser_get_root(parser);
	if (root == NULL || !JSON_NODE_HOLDS_OBJECT(root))
	{
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_CONTROL, "the instance sent something that is not an object");
		return NULL;
	}
	return json_object_ref(json_node_get_object(root));
}

/* the GError for a JSON-RPC error object */
static void
set_rpc_error(
	JsonObject  *rpc_error,
	GError     **error
){
	gint64 code;
	const gchar *message;

	code = json_object_get_int_member_with_default(rpc_error, "code", 0);
	message = json_object_get_string_member_with_default(rpc_error, "message", "unknown error");
	if (code >= LAUNCH_CONTROL_ERROR_BASE && code < LAUNCH_CONTROL_ERROR_BASE + 1000)
		g_set_error_literal(error, LAUNCH_ERROR, (gint)(code - LAUNCH_CONTROL_ERROR_BASE), message);
	else
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONTROL, "%s (JSON-RPC %" G_GINT64_FORMAT ")", message, code);
}

/**
 * launch_control_client_call:
 * @self: a #LaunchControlClient
 * @method: the method
 * @params: (nullable): its parameters
 * @error: return location for a #GError
 *
 * Calls @method and waits for its answer.  An error answer for a
 * #LaunchError becomes that #GError again.
 *
 * Returns: (transfer full) (nullable): the result, or %NULL with @error set
 */
JsonNode *
launch_control_client_call(
	LaunchControlClient  *self,
	const gchar          *method,
	JsonObject           *params,
	GError              **error
){
	g_autoptr(JsonBuilder) b = NULL;
	g_autoptr(JsonNode) request = NULL;
	g_autoptr(JsonGenerator) generator = NULL;
	g_autofree gchar *text = NULL;
	gint64 id;

	g_return_val_if_fail(LAUNCH_IS_CONTROL_CLIENT(self), NULL);
	g_return_val_if_fail(method != NULL, NULL);
	id = ++self->next_id;
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "jsonrpc");
	json_builder_add_string_value(b, "2.0");
	json_builder_set_member_name(b, "id");
	json_builder_add_int_value(b, id);
	json_builder_set_member_name(b, "method");
	json_builder_add_string_value(b, method);
	if (params != NULL)
	{
		json_builder_set_member_name(b, "params");
		json_builder_add_value(b, json_node_init_object(json_node_alloc(), params));
	}
	json_builder_end_object(b);
	request = json_builder_get_root(b);
	generator = json_generator_new();
	json_generator_set_root(generator, request);
	text = json_generator_to_data(generator, NULL);
	if (!g_output_stream_write_all(self->out, text, strlen(text), NULL, NULL, error) ||
	    !g_output_stream_write_all(self->out, "\n", 1, NULL, NULL, error))
		return NULL;

	/* read until our answer, queueing events that arrive first */
	for (;;)
	{
		g_autoptr(JsonObject) message = read_message(self, error);

		if (message == NULL)
			return NULL;
		if (json_object_has_member(message, "method"))
		{
			if (json_object_has_member(message, "params") &&
			    JSON_NODE_HOLDS_OBJECT(json_object_get_member(message, "params")))
				g_queue_push_tail(&self->events, json_object_ref(json_object_get_object_member(message, "params")));
			continue;
		}
		if (json_object_get_int_member_with_default(message, "id", -1) != id)
			continue;
		if (json_object_has_member(message, "error") &&
		    JSON_NODE_HOLDS_OBJECT(json_object_get_member(message, "error")))
		{
			set_rpc_error(json_object_get_object_member(message, "error"), error);
			return NULL;
		}
		if (!json_object_has_member(message, "result"))
			return json_node_init_null(json_node_alloc());
		return json_node_copy(json_object_get_member(message, "result"));
	}
}

/**
 * launch_control_client_subscribe:
 * @self: a #LaunchControlClient
 * @topics: (nullable) (array zero-terminated=1): topics; %NULL for all
 * @error: return location for a #GError
 *
 * Returns: %TRUE when subscribed
 */
gboolean
launch_control_client_subscribe(
	LaunchControlClient  *self,
	const gchar * const  *topics,
	GError              **error
){
	g_autoptr(JsonObject) params = json_object_new();
	g_autoptr(JsonNode) result = NULL;
	JsonArray *array = json_array_new();
	guint i;

	for (i = 0; topics != NULL && topics[i] != NULL; i++)
		json_array_add_string_element(array, topics[i]);
	json_object_set_array_member(params, "topics", array);
	result = launch_control_client_call(self, "events.subscribe", params, error);
	return result != NULL;
}

/**
 * launch_control_client_next_event:
 * @self: a #LaunchControlClient
 * @error: return location for a #GError
 *
 * Waits for the next event (queued ones first).
 *
 * Returns: (transfer full) (nullable): the event's params (topic, type,
 *   time, data), or %NULL when the connection ended
 */
JsonObject *
launch_control_client_next_event(
	LaunchControlClient  *self,
	GError              **error
){
	g_return_val_if_fail(LAUNCH_IS_CONTROL_CLIENT(self), NULL);
	if (!g_queue_is_empty(&self->events))
		return g_queue_pop_head(&self->events);
	for (;;)
	{
		g_autoptr(JsonObject) message = read_message(self, error);

		if (message == NULL)
			return NULL;
		if (json_object_has_member(message, "method") && json_object_has_member(message, "params") &&
		    JSON_NODE_HOLDS_OBJECT(json_object_get_member(message, "params")))
			return json_object_ref(json_object_get_object_member(message, "params"));
	}
}

/**
 * launch_control_forward_launch:
 * @item_id: the item's id
 * @profile: (nullable): a profile name or id
 * @wait: stay until the session ends
 * @session: (out) (optional) (transfer full) (nullable): the started
 *   session as the primary reported it
 * @exit_status: (out) (optional): with @wait, the exit status
 * @error: return location for a #GError
 *
 * Hands a launch to the primary instance, so the one process that tracks
 * sessions records it.  With no primary instance this fails with
 * %LAUNCH_ERROR_NO_INSTANCE and the caller launches by itself.
 *
 * Returns: %TRUE when the primary instance launched it
 */
gboolean
launch_control_forward_launch(
	const gchar  *item_id,
	const gchar  *profile,
	gboolean      wait,
	JsonObject  **session,
	gint         *exit_status,
	GError      **error
){
	g_autoptr(JsonObject) params = NULL;

	g_return_val_if_fail(item_id != NULL, FALSE);
	params = json_object_new();
	json_object_set_string_member(params, "item", item_id);
	if (profile != NULL)
		json_object_set_string_member(params, "profile", profile);
	return launch_control_forward_session(NULL, "launch", params, wait, session, exit_status, error);
}

/**
 * launch_control_forward_session:
 * @path: (nullable): the socket, or %NULL for the default
 * @method: a method that starts a session and returns it ("launch",
 *   "media.play")
 * @params: its parameters
 * @wait: stay until the session exits
 * @session: (out) (optional) (transfer full): the session the instance
 *   started
 * @exit_status: (out) (optional): its exit status, when waiting
 * @error: return location for a #GError
 *
 * Like launch_control_forward_launch() for any method answering with a
 * session.  Fails with %LAUNCH_ERROR_NO_INSTANCE when nothing runs.
 *
 * Returns: %TRUE when the instance started it (and, waiting, it ended)
 */
gboolean
launch_control_forward_session(
	const gchar  *path,
	const gchar  *method,
	JsonObject   *params,
	gboolean      wait,
	JsonObject  **session,
	gint         *exit_status,
	GError      **error
){
	g_autoptr(LaunchControlClient) client = NULL;
	g_autoptr(JsonNode) result = NULL;
	static const gchar * const topics[] = { "session", NULL };
	gint64 session_id;

	g_return_val_if_fail(method != NULL, FALSE);
	client = launch_control_client_connect(path, error);
	if (client == NULL)
		return FALSE;
	/* subscribe before launching so a quick exit cannot be missed */
	if (wait && !launch_control_client_subscribe(client, topics, error))
		return FALSE;
	result = launch_control_client_call(client, method, params, error);
	if (result == NULL)
		return FALSE;
	if (!JSON_NODE_HOLDS_OBJECT(result))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONTROL, "%s answered something other than a session", method);
		return FALSE;
	}
	session_id = json_object_get_int_member_with_default(json_node_get_object(result), "id", -1);
	if (session != NULL)
		*session = json_object_ref(json_node_get_object(result));
	if (!wait)
		return TRUE;
	for (;;)
	{
		g_autoptr(JsonObject) event = launch_control_client_next_event(client, error);
		JsonObject *data;

		if (event == NULL)
			return FALSE;
		if (g_strcmp0(json_object_get_string_member_with_default(event, "type", ""), "exited") != 0 ||
		    !JSON_NODE_HOLDS_OBJECT(json_object_get_member(event, "data")))
			continue;
		data = json_object_get_object_member(event, "data");
		if (json_object_get_int_member_with_default(data, "id", -2) != session_id)
			continue;
		if (exit_status != NULL)
			*exit_status = (gint)json_object_get_int_member_with_default(data, "exit_status", -1);
		return TRUE;
	}
}
