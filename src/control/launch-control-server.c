/* launch-control-server.c - the local JSON-RPC control socket
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * One GSocketService accepts same-user connections.  Each connection reads
 * newline-delimited JSON-RPC 2.0 requests and owns a write queue, so a
 * slow reader (an event watcher) never blocks the main loop.  Connections
 * are reference counted: every in-flight async operation holds a
 * reference, and a closed connection's callbacks do nothing.  A method
 * answers through a LaunchControlInvocation, which finds its connection
 * again by id: an answer for a connection that went away is dropped.
 */

#include <errno.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <gio/gunixsocketaddress.h>

#include "control/launch-control-private.h"

/* -- types ---------------------------------------------------------------- */

typedef struct
{
	gchar                   *name;
	gchar                   *description;
	LaunchControlMethodFunc  func;
	gpointer                 user_data;
	GDestroyNotify           destroy;
} Method;

typedef struct
{
	LaunchControlServer *server;    /* not owned; NULL once closed */
	guint64              id;
	GSocketConnection   *connection;
	GDataInputStream    *in;
	GOutputStream       *out;
	GCancellable        *cancellable;
	GQueue               queue;     /* GBytes waiting to be written */
	gboolean             writing;
	gboolean             closed;
	GHashTable          *topics;    /* subscribed topics, or NULL */
} Connection;

/* polling for other processes' writes (see on_reload_tick()) */
#define RELOAD_TICK_MS   (1000)
#define RELOAD_MAX_WAIT  (8 * G_USEC_PER_SEC)

struct _LaunchControlServer
{
	GObject          parent_instance;

	LaunchApp       *app;           /* not owned: the app owns us */
	GSocketService  *service;
	GPtrArray       *paths;         /* bound socket paths */
	GHashTable      *methods;       /* name -> Method */
	GHashTable      *connections;   /* id -> Connection (one reference) */
	guint64          next_id;
	gint64           started;
	gpointer         events;
	guint            reload_id;     /* polls for other processes' writes */
	gint64           write_version; /* the database's change counter at the last tick */
	gint64           writes_since;  /* monotonic time outside writes began, 0: none pending */
};

struct _LaunchControlInvocation
{
	GObject              parent_instance;

	LaunchControlServer *server;
	guint64              connection_id;
	JsonNode            *id;        /* the request id; NULL for a notification */
	gchar               *method;
	JsonObject          *params;
	gboolean             answered;
};

G_DEFINE_FINAL_TYPE(LaunchControlServer, launch_control_server, G_TYPE_OBJECT)
G_DEFINE_FINAL_TYPE(LaunchControlInvocation, launch_control_invocation, G_TYPE_OBJECT)

/* JSON-RPC's own error codes */
#define RPC_PARSE_ERROR      (-32700)
#define RPC_INVALID_REQUEST  (-32600)
#define RPC_METHOD_NOT_FOUND (-32601)
#define RPC_INVALID_PARAMS   (-32602)
#define RPC_INTERNAL_ERROR   (-32603)

static void connection_close(Connection *conn);
static void connection_read_next(Connection *conn);

/* -- methods -------------------------------------------------------------- */

static void
method_free(
	Method *method
){
	if (method->destroy != NULL)
		method->destroy(method->user_data);
	g_free(method->name);
	g_free(method->description);
	g_free(method);
}

/* -- connections ---------------------------------------------------------- */

static void
connection_clear(
	gpointer data
){
	Connection *conn = data;
	GBytes *bytes;

	while ((bytes = g_queue_pop_head(&conn->queue)) != NULL)
		g_bytes_unref(bytes);
	g_clear_object(&conn->in);
	g_clear_object(&conn->connection);
	g_clear_object(&conn->cancellable);
	g_clear_pointer(&conn->topics, g_hash_table_unref);
}

static Connection *
connection_ref(
	Connection *conn
){
	return g_rc_box_acquire(conn);
}

static void
connection_unref(
	gpointer conn
){
	g_rc_box_release_full(conn, connection_clear);
}

static void connection_write_next(Connection *conn);

static void
on_written(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	Connection *conn = user_data;
	g_autoptr(GError) error = NULL;
	GBytes *done;

	if (!g_output_stream_write_all_finish(G_OUTPUT_STREAM(source), result, NULL, &error))
	{
		conn->writing = FALSE;
		if (!conn->closed && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
			g_debug("control: write failed: %s", error->message);
		connection_close(conn);
		connection_unref(conn);
		return;
	}
	done = g_queue_pop_head(&conn->queue);
	g_bytes_unref(done);
	conn->writing = FALSE;
	if (!conn->closed)
		connection_write_next(conn);
	connection_unref(conn);
}

/* starts writing the head of the queue unless a write is in flight */
static void
connection_write_next(
	Connection *conn
){
	GBytes *head;
	gsize size;
	gconstpointer data;

	if (conn->writing || conn->closed)
		return;
	head = g_queue_peek_head(&conn->queue);
	if (head == NULL)
		return;
	data = g_bytes_get_data(head, &size);
	conn->writing = TRUE;
	g_output_stream_write_all_async(conn->out, data, size, G_PRIORITY_DEFAULT, conn->cancellable,
	                                on_written, connection_ref(conn));
}

/* queues one line (a newline is appended); takes @text */
static void
connection_send(
	Connection *conn,
	gchar      *text
){
	GString *line;

	if (conn->closed)
	{
		g_free(text);
		return;
	}
	line = g_string_new_take(text);
	g_string_append_c(line, '\n');
	g_queue_push_tail(&conn->queue, g_string_free_to_bytes(line));
	connection_write_next(conn);
}

/* the JSON text of a JSON-RPC message */
static gchar *
node_to_string(
	JsonNode *node
){
	g_autoptr(JsonGenerator) generator = json_generator_new();

	json_generator_set_root(generator, node);
	return json_generator_to_data(generator, NULL);
}

static void
send_error(
	Connection  *conn,
	JsonNode    *id,
	gint         code,
	const gchar *message,
	const gchar *name
){
	g_autoptr(JsonBuilder) b = json_builder_new();
	g_autoptr(JsonNode) root = NULL;

	json_builder_begin_object(b);
	json_builder_set_member_name(b, "jsonrpc");
	json_builder_add_string_value(b, "2.0");
	json_builder_set_member_name(b, "id");
	if (id != NULL)
		json_builder_add_value(b, json_node_copy(id));
	else
		json_builder_add_null_value(b);
	json_builder_set_member_name(b, "error");
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "code");
	json_builder_add_int_value(b, code);
	json_builder_set_member_name(b, "message");
	json_builder_add_string_value(b, message);
	if (name != NULL)
	{
		json_builder_set_member_name(b, "data");
		json_builder_begin_object(b);
		json_builder_set_member_name(b, "name");
		json_builder_add_string_value(b, name);
		json_builder_end_object(b);
	}
	json_builder_end_object(b);
	json_builder_end_object(b);
	root = json_builder_get_root(b);
	connection_send(conn, node_to_string(root));
}

/* closes the socket and forgets the connection; safe to call twice */
static void
connection_close(
	Connection *conn
){
	LaunchControlServer *server;

	if (conn->closed)
		return;
	conn->closed = TRUE;
	g_cancellable_cancel(conn->cancellable);
	if (conn->connection != NULL)
		g_io_stream_close(G_IO_STREAM(conn->connection), NULL, NULL);
	server = conn->server;
	conn->server = NULL;
	if (server != NULL)
		g_hash_table_remove(server->connections, &conn->id);
}

/* -- requests ------------------------------------------------------------- */

static LaunchControlInvocation *
invocation_new(
	LaunchControlServer *server,
	Connection          *conn,
	JsonNode            *id,
	const gchar         *method,
	JsonObject          *params
){
	LaunchControlInvocation *inv;

	inv = g_object_new(LAUNCH_TYPE_CONTROL_INVOCATION, NULL);
	inv->server = g_object_ref(server);
	inv->connection_id = conn->id;
	inv->id = id != NULL ? json_node_copy(id) : NULL;
	inv->method = g_strdup(method);
	inv->params = params != NULL ? json_object_ref(params) : json_object_new();
	return inv;
}

/* handles one request line */
static void
handle_line(
	Connection  *conn,
	const gchar *line,
	gsize        length
){
	g_autoptr(JsonParser) parser = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchControlInvocation) inv = NULL;
	JsonNode *root;
	JsonObject *request;
	JsonNode *id;
	JsonNode *params_node;
	const gchar *name;
	Method *method;
	LaunchControlServer *server;

	server = conn->server;
	if (length == 0)
		return;
	parser = json_parser_new();
	if (!json_parser_load_from_data(parser, line, (gssize)length, &error))
	{
		send_error(conn, NULL, RPC_PARSE_ERROR, error->message, NULL);
		return;
	}
	root = json_parser_get_root(parser);
	if (root == NULL || !JSON_NODE_HOLDS_OBJECT(root))
	{
		send_error(conn, NULL, RPC_INVALID_REQUEST, "a request is one JSON object (batches are not supported)", NULL);
		return;
	}
	request = json_node_get_object(root);
	id = json_object_get_member(request, "id");
	if (id != NULL && !JSON_NODE_HOLDS_VALUE(id) && !JSON_NODE_HOLDS_NULL(id))
	{
		send_error(conn, NULL, RPC_INVALID_REQUEST, "\"id\" must be a string or number", NULL);
		return;
	}
	if (!json_object_has_member(request, "method") ||
	    json_node_get_value_type(json_object_get_member(request, "method")) != G_TYPE_STRING)
	{
		send_error(conn, id, RPC_INVALID_REQUEST, "missing \"method\"", NULL);
		return;
	}
	name = json_object_get_string_member(request, "method");
	params_node = json_object_get_member(request, "params");
	if (params_node != NULL && !JSON_NODE_HOLDS_OBJECT(params_node) && !JSON_NODE_HOLDS_NULL(params_node))
	{
		send_error(conn, id, RPC_INVALID_PARAMS, "\"params\" must be an object", NULL);
		return;
	}
	method = g_hash_table_lookup(server->methods, name);
	if (method == NULL)
	{
		g_autofree gchar *message = g_strdup_printf("no method \"%s\" (see methods.list)", name);

		if (id != NULL)
			send_error(conn, id, RPC_METHOD_NOT_FOUND, message, NULL);
		return;
	}
	/* the CLI may have written the database since: answer from fresh data */
	{
		g_autoptr(GError) reload_error = NULL;

		if (!launch_library_reload_if_changed(launch_app_get_library(server->app), &reload_error))
			g_warning("control: %s", reload_error->message);
	}
	inv = invocation_new(server, conn, id, name,
	                     params_node != NULL && JSON_NODE_HOLDS_OBJECT(params_node) ? json_node_get_object(params_node) : NULL);
	method->func(server, inv, method->user_data);
}

static void
on_line(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	Connection *conn = user_data;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *line = NULL;
	gsize length;

	line = g_data_input_stream_read_line_finish(G_DATA_INPUT_STREAM(source), result, &length, &error);
	if (conn->closed)
	{
		connection_unref(conn);
		return;
	}
	if (line == NULL)
	{
		/* end of stream or an error: the peer is gone */
		if (error != NULL && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
			g_debug("control: read failed: %s", error->message);
		connection_close(conn);
		connection_unref(conn);
		return;
	}
	if (length > LAUNCH_CONTROL_MAX_FRAME)
	{
		send_error(conn, NULL, RPC_INVALID_REQUEST, "request larger than 16 MiB", NULL);
		connection_close(conn);
		connection_unref(conn);
		return;
	}
	if (!g_utf8_validate(line, (gssize)length, NULL))
		send_error(conn, NULL, RPC_PARSE_ERROR, "request is not UTF-8", NULL);
	else
		handle_line(conn, line, length);
	if (!conn->closed)
		connection_read_next(conn);
	connection_unref(conn);
}

static void
connection_read_next(
	Connection *conn
){
	g_data_input_stream_read_line_async(conn->in, G_PRIORITY_DEFAULT, conn->cancellable, on_line,
	                                    connection_ref(conn));
}

/* accepts a connection from the same user only */
static gboolean
on_incoming(
	GSocketService    *service,
	GSocketConnection *connection,
	GObject           *source,
	gpointer           user_data
){
	LaunchControlServer *self = user_data;
	g_autoptr(GCredentials) credentials = NULL;
	g_autoptr(GError) error = NULL;
	Connection *conn;
	uid_t uid;

	(void)service;
	(void)source;
	credentials = g_socket_get_credentials(g_socket_connection_get_socket(connection), &error);
	uid = credentials != NULL ? g_credentials_get_unix_user(credentials, NULL) : (uid_t)-1;
	if (uid != getuid())
	{
		g_warning("control: refused a connection from uid %d", (gint)uid);
		g_io_stream_close(G_IO_STREAM(connection), NULL, NULL);
		return TRUE;
	}

	conn = g_rc_box_new0(Connection);
	conn->server = self;
	conn->id = ++self->next_id;
	conn->connection = g_object_ref(connection);
	conn->in = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection)));
	g_data_input_stream_set_newline_type(conn->in, G_DATA_STREAM_NEWLINE_TYPE_LF);
	conn->out = g_io_stream_get_output_stream(G_IO_STREAM(connection));
	conn->cancellable = g_cancellable_new();
	g_queue_init(&conn->queue);
	g_hash_table_insert(self->connections, &conn->id, conn);
	connection_read_next(conn);
	return TRUE;
}

/* -- built-in protocol methods -------------------------------------------- */

static void
method_methods_list(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(JsonBuilder) b = json_builder_new();
	g_auto(GStrv) names = launch_control_server_list_methods(server);
	guint i;

	(void)user_data;
	json_builder_begin_array(b);
	for (i = 0; names[i] != NULL; i++)
	{
		Method *method = g_hash_table_lookup(server->methods, names[i]);

		json_builder_begin_object(b);
		json_builder_set_member_name(b, "name");
		json_builder_add_string_value(b, method->name);
		json_builder_set_member_name(b, "description");
		json_builder_add_string_value(b, method->description != NULL ? method->description : "");
		json_builder_end_object(b);
	}
	json_builder_end_array(b);
	launch_control_invocation_return_value(inv, json_builder_get_root(b));
}

static void
method_instance_info(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(JsonBuilder) b = json_builder_new();
	LaunchFrontend *frontend;
	guint i;

	(void)user_data;
	frontend = g_object_get_data(G_OBJECT(server), "launch-frontend");
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "pid");
	json_builder_add_int_value(b, getpid());
	json_builder_set_member_name(b, "version");
	json_builder_add_string_value(b, launch_get_version_string());
	json_builder_set_member_name(b, "frontend");
	json_builder_add_string_value(b, frontend != NULL ? launch_frontend_get_name(frontend) : "library");
	json_builder_set_member_name(b, "started");
	json_builder_add_int_value(b, server->started);
	json_builder_set_member_name(b, "clients");
	json_builder_add_int_value(b, g_hash_table_size(server->connections));
	json_builder_set_member_name(b, "database");
	json_builder_add_string_value(b, launch_library_get_path(launch_app_get_library(server->app)));
	json_builder_set_member_name(b, "sockets");
	json_builder_begin_array(b);
	for (i = 0; i < server->paths->len; i++)
		json_builder_add_string_value(b, g_ptr_array_index(server->paths, i));
	json_builder_end_array(b);
	json_builder_end_object(b);
	launch_control_invocation_return_value(inv, json_builder_get_root(b));
}

static void
method_ping(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	(void)server;
	(void)user_data;
	launch_control_invocation_return_value(inv, json_node_init_string(json_node_alloc(), "pong"));
}

/* events.subscribe {topics: ["item", "session"]}; no topics means all */
static void
method_events_subscribe(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	Connection *conn;
	JsonObject *params;
	JsonArray *topics;
	guint i;

	(void)user_data;
	conn = g_hash_table_lookup(server->connections, &inv->connection_id);
	if (conn == NULL)
		return;
	if (conn->topics == NULL)
		conn->topics = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	params = launch_control_invocation_get_params(inv);
	topics = json_object_has_member(params, "topics") &&
	         JSON_NODE_HOLDS_ARRAY(json_object_get_member(params, "topics"))
	         ? json_object_get_array_member(params, "topics") : NULL;
	if (topics == NULL || json_array_get_length(topics) == 0)
		g_hash_table_add(conn->topics, g_strdup("*"));
	for (i = 0; topics != NULL && i < json_array_get_length(topics); i++)
	{
		const gchar *topic = json_array_get_string_element(topics, i);

		if (topic != NULL)
			g_hash_table_add(conn->topics, g_strdup(topic));
	}
	launch_control_invocation_return_value(inv, json_node_init_boolean(json_node_alloc(), TRUE));
}

static void
method_events_unsubscribe(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	Connection *conn;

	(void)user_data;
	conn = g_hash_table_lookup(server->connections, &inv->connection_id);
	if (conn != NULL)
		g_clear_pointer(&conn->topics, g_hash_table_unref);
	launch_control_invocation_return_value(inv, json_node_init_boolean(json_node_alloc(), TRUE));
}

/* -- the server object ---------------------------------------------------- */

/*
 * another process wrote the library: reload, which emits item events.
 * While it is still writing (the change counter moved since the last
 * tick) the reload waits, but never more than RELOAD_MAX_WAIT: a CLI sync
 * of thousands of rows is one reload when it ends, plus one every few
 * seconds while it runs so its progress shows, not one per tick.
 */
static gboolean
on_reload_tick(
	gpointer user_data
){
	LaunchControlServer *self = user_data;
	LaunchLibrary *library = launch_app_get_library(self->app);
	g_autoptr(GError) error = NULL;
	gint64 version = 0;
	gint64 now = g_get_monotonic_time();

	if (!launch_library_is_stale(library, &version))
	{
		self->writes_since = 0;
		self->write_version = version;
		return G_SOURCE_CONTINUE;
	}
	if (self->writes_since == 0)
		self->writes_since = now;
	if (version != self->write_version && now - self->writes_since < RELOAD_MAX_WAIT)
	{
		/* still being written: look again at the next tick */
		self->write_version = version;
		return G_SOURCE_CONTINUE;
	}
	self->write_version = version;
	self->writes_since = 0;
	if (!launch_library_reload_if_changed(library, &error))
		g_warning("control: %s", error->message);
	return G_SOURCE_CONTINUE;
}

static void
launch_control_server_dispose(
	GObject *object
){
	LaunchControlServer *self = LAUNCH_CONTROL_SERVER(object);

	launch_control_server_stop(self);
	g_clear_pointer(&self->events, launch_control_events_free);
	g_clear_pointer(&self->methods, g_hash_table_unref);
	G_OBJECT_CLASS(launch_control_server_parent_class)->dispose(object);
}

static void
launch_control_server_finalize(
	GObject *object
){
	LaunchControlServer *self = LAUNCH_CONTROL_SERVER(object);

	g_clear_pointer(&self->connections, g_hash_table_unref);
	g_clear_pointer(&self->paths, g_ptr_array_unref);
	G_OBJECT_CLASS(launch_control_server_parent_class)->finalize(object);
}

static void
launch_control_server_class_init(
	LaunchControlServerClass *klass
){
	GObjectClass *object_class = G_OBJECT_CLASS(klass);

	object_class->dispose = launch_control_server_dispose;
	object_class->finalize = launch_control_server_finalize;
}

static void
launch_control_server_init(
	LaunchControlServer *self
){
	self->methods = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, (GDestroyNotify)method_free);
	self->connections = g_hash_table_new_full(g_int64_hash, g_int64_equal, NULL, connection_unref);
	self->paths = g_ptr_array_new_with_free_func(g_free);
}

/**
 * launch_control_default_socket_path:
 * @name: (nullable): an instance name (`control.name`), or %NULL
 *
 * The socket path: `$XDG_RUNTIME_DIR/librelaunch/control.sock`, or
 * `NAME.sock` for a named instance.  `$LAUNCH_CONTROL_SOCKET` overrides
 * the unnamed path.
 *
 * Returns: (transfer full): the path
 */
gchar *
launch_control_default_socket_path(
	const gchar *name
){
	g_autofree gchar *file = NULL;
	const gchar *env;

	env = g_getenv("LAUNCH_CONTROL_SOCKET");
	if ((name == NULL || *name == '\0') && env != NULL && *env != '\0')
		return g_strdup(env);
	file = g_strdup_printf("%s.sock", name != NULL && *name != '\0' ? name : "control");
	return g_build_filename(g_get_user_runtime_dir(), "librelaunch", file, NULL);
}

/**
 * launch_control_server_new:
 * @app: the #LaunchApp whose library and service the methods use; it
 *   must have been started
 *
 * A stopped server with every built-in method registered.
 *
 * Returns: (transfer full): a new server
 */
LaunchControlServer *
launch_control_server_new(
	LaunchApp *app
){
	LaunchControlServer *self;

	g_return_val_if_fail(LAUNCH_IS_APP(app), NULL);
	self = g_object_new(LAUNCH_TYPE_CONTROL_SERVER, NULL);
	self->app = app;
	launch_control_server_register_method(self, "methods.list", "List methods with descriptions",
	                                      method_methods_list, NULL, NULL);
	launch_control_server_register_method(self, "instance.info", "This instance: pid, version, frontend, sockets",
	                                      method_instance_info, NULL, NULL);
	launch_control_server_register_method(self, "ping", "Answer \"pong\"", method_ping, NULL, NULL);
	launch_control_server_register_method(self, "events.subscribe",
	                                      "Receive events: {topics: [item, session, scan, config, ui]}; none means all",
	                                      method_events_subscribe, NULL, NULL);
	launch_control_server_register_method(self, "events.unsubscribe", "Stop receiving events",
	                                      method_events_unsubscribe, NULL, NULL);
	launch_control_methods_register(self);
	return self;
}

/**
 * launch_control_server_get_app:
 * @self: a #LaunchControlServer
 *
 * Returns: (transfer none): the app
 */
LaunchApp *
launch_control_server_get_app(
	LaunchControlServer *self
){
	g_return_val_if_fail(LAUNCH_IS_CONTROL_SERVER(self), NULL);
	return self->app;
}

/* makes the socket directory, refusing one another user could enter */
static gboolean
prepare_directory(
	const gchar  *path,
	GError      **error
){
	g_autofree gchar *dir = g_path_get_dirname(path);
	struct stat st;

	if (g_mkdir_with_parents(dir, 0700) != 0)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot create %s: %s", dir, g_strerror(errno));
		return FALSE;
	}
	if (stat(dir, &st) != 0 || st.st_uid != getuid() || (st.st_mode & 0077) != 0)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_DENIED,
		            "%s must be owned by you with mode 0700 (it holds the control socket)", dir);
		return FALSE;
	}
	return TRUE;
}

/* TRUE when something answers on @path: another live instance */
static gboolean
socket_is_live(
	const gchar *path
){
	g_autoptr(GSocketClient) client = g_socket_client_new();
	g_autoptr(GSocketAddress) address = g_unix_socket_address_new(path);
	g_autoptr(GSocketConnection) connection = NULL;

	connection = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, NULL);
	if (connection != NULL)
		g_io_stream_close(G_IO_STREAM(connection), NULL, NULL);
	return connection != NULL;
}

/* binds one path, cleaning a stale socket file first */
static gboolean
bind_path(
	LaunchControlServer  *self,
	const gchar          *path,
	GError              **error
){
	g_autoptr(GSocketAddress) address = NULL;
	g_autoptr(GError) local = NULL;

	if (!prepare_directory(path, error))
		return FALSE;
	if (g_file_test(path, G_FILE_TEST_EXISTS))
	{
		if (socket_is_live(path))
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFLICT,
			            "another librelaunch instance owns %s", path);
			return FALSE;
		}
		/* a crashed instance left its socket behind */
		if (unlink(path) != 0)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot remove stale %s: %s", path, g_strerror(errno));
			return FALSE;
		}
	}
	address = g_unix_socket_address_new(path);
	if (!g_socket_listener_add_address(G_SOCKET_LISTENER(self->service), address, G_SOCKET_TYPE_STREAM,
	                                   G_SOCKET_PROTOCOL_DEFAULT, NULL, NULL, &local))
	{
		/* lost a race with another instance starting at the same time */
		if (g_error_matches(local, G_IO_ERROR, G_IO_ERROR_ADDRESS_IN_USE))
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFLICT, "another librelaunch instance owns %s", path);
		else
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot listen on %s: %s", path, local->message);
		return FALSE;
	}
	if (chmod(path, 0600) != 0)
		g_warning("control: chmod %s: %s", path, g_strerror(errno));
	g_ptr_array_add(self->paths, g_strdup(path));
	return TRUE;
}

/**
 * launch_control_server_start:
 * @self: a #LaunchControlServer
 * @path: (nullable): the socket path; %NULL uses
 *   launch_control_default_socket_path() and, when `control.name` is set,
 *   also binds the named path
 * @error: return location for a #GError
 *
 * Starts serving.  When another instance already answers on the path this
 * fails with %LAUNCH_ERROR_CONFLICT: that instance is the primary one.  A
 * socket file nobody answers on is removed first.
 *
 * Returns: %TRUE when this process is now the primary instance
 */
gboolean
launch_control_server_start(
	LaunchControlServer  *self,
	const gchar          *path,
	GError              **error
){
	g_autofree gchar *main_path = NULL;
	LaunchConfig *config;

	g_return_val_if_fail(LAUNCH_IS_CONTROL_SERVER(self), FALSE);
	g_return_val_if_fail(error == NULL || *error == NULL, FALSE);
	if (self->service != NULL)
		return TRUE;

	self->service = g_socket_service_new();
	main_path = path != NULL ? g_strdup(path) : launch_control_default_socket_path(NULL);
	if (!bind_path(self, main_path, error))
	{
		launch_control_server_stop(self);
		return FALSE;
	}
	config = launch_app_get_config(self->app);
	if (path == NULL && config->control.name != NULL && *config->control.name != '\0')
	{
		g_autofree gchar *named = launch_control_default_socket_path(config->control.name);
		g_autoptr(GError) local = NULL;

		/* the main socket is ours; a busy name is only worth a warning */
		if (!bind_path(self, named, &local))
			g_warning("control: %s", local->message);
	}
	g_signal_connect(self->service, "incoming", G_CALLBACK(on_incoming), self);
	g_socket_service_start(self->service);
	self->started = g_get_real_time() / G_USEC_PER_SEC;
	if (self->events == NULL)
		self->events = launch_control_events_connect(self);
	self->reload_id = g_timeout_add(RELOAD_TICK_MS, on_reload_tick, self);
	return TRUE;
}

/**
 * launch_control_server_stop:
 * @self: a #LaunchControlServer
 *
 * Stops serving, closes every connection and removes the socket files.
 */
void
launch_control_server_stop(
	LaunchControlServer *self
){
	GList *connections;
	GList *l;
	guint i;

	g_return_if_fail(LAUNCH_IS_CONTROL_SERVER(self));
	if (self->reload_id != 0)
	{
		g_source_remove(self->reload_id);
		self->reload_id = 0;
	}
	if (self->service != NULL)
	{
		g_signal_handlers_disconnect_by_data(self->service, self);
		g_socket_service_stop(self->service);
		g_socket_listener_close(G_SOCKET_LISTENER(self->service));
		g_clear_object(&self->service);
	}
	for (i = 0; i < self->paths->len; i++)
		unlink(g_ptr_array_index(self->paths, i));
	g_ptr_array_set_size(self->paths, 0);
	if (self->connections != NULL)
	{
		connections = g_hash_table_get_values(self->connections);
		for (l = connections; l != NULL; l = l->next)
			connection_close(l->data);
		g_list_free(connections);
	}
}

/**
 * launch_control_server_get_path:
 * @self: a #LaunchControlServer
 *
 * Returns: (nullable): the main socket path while running
 */
const gchar *
launch_control_server_get_path(
	LaunchControlServer *self
){
	g_return_val_if_fail(LAUNCH_IS_CONTROL_SERVER(self), NULL);
	return self->paths->len > 0 ? g_ptr_array_index(self->paths, 0) : NULL;
}

/**
 * launch_control_server_is_running:
 * @self: a #LaunchControlServer
 *
 * Returns: %TRUE while serving
 */
gboolean
launch_control_server_is_running(
	LaunchControlServer *self
){
	g_return_val_if_fail(LAUNCH_IS_CONTROL_SERVER(self), FALSE);
	return self->service != NULL;
}

/**
 * launch_control_server_register_method:
 * @self: a #LaunchControlServer
 * @name: the method name, dotted ("items.list")
 * @description: (nullable): one line for `methods.list`
 * @func: (scope notified) (closure user_data) (destroy destroy): the handler
 * @user_data: data for @func
 * @destroy: (nullable): frees @user_data
 *
 * Adds a method or replaces one of the same name.  Frontends add `ui.*`
 * methods; plugins add their own (see #LaunchControlProvider).
 */
void
launch_control_server_register_method(
	LaunchControlServer     *self,
	const gchar             *name,
	const gchar             *description,
	LaunchControlMethodFunc  func,
	gpointer                 user_data,
	GDestroyNotify           destroy
){
	Method *method;

	g_return_if_fail(LAUNCH_IS_CONTROL_SERVER(self));
	g_return_if_fail(name != NULL && func != NULL);
	method = g_new0(Method, 1);
	method->name = g_strdup(name);
	method->description = g_strdup(description);
	method->func = func;
	method->user_data = user_data;
	method->destroy = destroy;
	g_hash_table_replace(self->methods, method->name, method);
}

/**
 * launch_control_server_unregister_method:
 * @self: a #LaunchControlServer
 * @name: a method name
 *
 * Returns: %TRUE when a method was removed
 */
gboolean
launch_control_server_unregister_method(
	LaunchControlServer *self,
	const gchar         *name
){
	g_return_val_if_fail(LAUNCH_IS_CONTROL_SERVER(self), FALSE);
	return self->methods != NULL && g_hash_table_remove(self->methods, name);
}

/**
 * launch_control_server_list_methods:
 * @self: a #LaunchControlServer
 *
 * Returns: (transfer full) (array zero-terminated=1): method names, sorted
 */
gchar **
launch_control_server_list_methods(
	LaunchControlServer *self
){
	g_autoptr(GPtrArray) names = g_ptr_array_new();
	GHashTableIter iter;
	gpointer key;

	g_return_val_if_fail(LAUNCH_IS_CONTROL_SERVER(self), NULL);
	g_hash_table_iter_init(&iter, self->methods);
	while (g_hash_table_iter_next(&iter, &key, NULL))
		g_ptr_array_add(names, g_strdup(key));
	g_ptr_array_sort_values(names, (GCompareFunc)g_strcmp0);
	g_ptr_array_add(names, NULL);
	return (gchar **)g_ptr_array_free(g_steal_pointer(&names), FALSE);
}

/**
 * launch_control_server_emit_event:
 * @self: a #LaunchControlServer
 * @topic: the topic ("item", "session", "scan", "config", "ui")
 * @type: what happened ("added", "started", ...)
 * @data: (nullable) (transfer full): the payload
 *
 * Sends `{"method": "event", "params": {topic, type, data}}` to every
 * connection subscribed to @topic, in emission order.
 */
void
launch_control_server_emit_event(
	LaunchControlServer *self,
	const gchar         *topic,
	const gchar         *type,
	JsonNode            *data
){
	g_autoptr(JsonBuilder) b = NULL;
	g_autoptr(JsonNode) root = NULL;
	g_autoptr(JsonNode) owned = data;
	g_autofree gchar *text = NULL;
	GHashTableIter iter;
	gpointer value;

	g_return_if_fail(LAUNCH_IS_CONTROL_SERVER(self));
	g_return_if_fail(topic != NULL && type != NULL);
	if (self->connections == NULL || g_hash_table_size(self->connections) == 0)
		return;
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "jsonrpc");
	json_builder_add_string_value(b, "2.0");
	json_builder_set_member_name(b, "method");
	json_builder_add_string_value(b, "event");
	json_builder_set_member_name(b, "params");
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "topic");
	json_builder_add_string_value(b, topic);
	json_builder_set_member_name(b, "type");
	json_builder_add_string_value(b, type);
	json_builder_set_member_name(b, "time");
	json_builder_add_int_value(b, g_get_real_time() / G_USEC_PER_SEC);
	json_builder_set_member_name(b, "data");
	if (owned != NULL)
		json_builder_add_value(b, g_steal_pointer(&owned));
	else
		json_builder_add_null_value(b);
	json_builder_end_object(b);
	json_builder_end_object(b);
	root = json_builder_get_root(b);
	text = node_to_string(root);

	g_hash_table_iter_init(&iter, self->connections);
	while (g_hash_table_iter_next(&iter, NULL, &value))
	{
		Connection *conn = value;

		if (conn->topics != NULL &&
		    (g_hash_table_contains(conn->topics, "*") || g_hash_table_contains(conn->topics, topic)))
			connection_send(conn, g_strdup(text));
	}
}

/**
 * launch_control_server_get_n_clients:
 * @self: a #LaunchControlServer
 *
 * Returns: the number of open connections
 */
guint
launch_control_server_get_n_clients(
	LaunchControlServer *self
){
	g_return_val_if_fail(LAUNCH_IS_CONTROL_SERVER(self), 0);
	return g_hash_table_size(self->connections);
}

/* -- invocations ---------------------------------------------------------- */

/* sends a result or error object for @inv, once */
static void
invocation_send(
	LaunchControlInvocation *inv,
	JsonNode                *result,
	gint                     code,
	const gchar             *message,
	const gchar             *name
){
	Connection *conn;
	g_autoptr(JsonNode) owned = result;

	if (inv->answered)
	{
		g_warning("control: %s answered twice", inv->method);
		return;
	}
	inv->answered = TRUE;
	if (inv->id == NULL)
		return;     /* a notification: no answer wanted */
	conn = g_hash_table_lookup(inv->server->connections, &inv->connection_id);
	if (conn == NULL)
		return;     /* the caller went away */
	if (message != NULL)
	{
		send_error(conn, inv->id, code, message, name);
		return;
	}
	{
		g_autoptr(JsonBuilder) b = json_builder_new();
		g_autoptr(JsonNode) root = NULL;

		json_builder_begin_object(b);
		json_builder_set_member_name(b, "jsonrpc");
		json_builder_add_string_value(b, "2.0");
		json_builder_set_member_name(b, "id");
		json_builder_add_value(b, json_node_copy(inv->id));
		json_builder_set_member_name(b, "result");
		if (owned != NULL)
			json_builder_add_value(b, g_steal_pointer(&owned));
		else
			json_builder_add_null_value(b);
		json_builder_end_object(b);
		root = json_builder_get_root(b);
		connection_send(conn, node_to_string(root));
	}
}

static void
launch_control_invocation_finalize(
	GObject *object
){
	LaunchControlInvocation *self = LAUNCH_CONTROL_INVOCATION(object);

	/* a handler that forgot to answer must not leave the caller hanging */
	if (!self->answered)
		invocation_send(self, NULL, RPC_INTERNAL_ERROR, "the method did not answer", NULL);
	g_clear_object(&self->server);
	g_clear_pointer(&self->id, json_node_unref);
	g_clear_pointer(&self->params, json_object_unref);
	g_free(self->method);
	G_OBJECT_CLASS(launch_control_invocation_parent_class)->finalize(object);
}

static void
launch_control_invocation_class_init(
	LaunchControlInvocationClass *klass
){
	G_OBJECT_CLASS(klass)->finalize = launch_control_invocation_finalize;
}

static void
launch_control_invocation_init(
	LaunchControlInvocation *self
){
	(void)self;
}

/**
 * launch_control_invocation_get_method:
 * @self: a #LaunchControlInvocation
 *
 * Returns: the method name
 */
const gchar *
launch_control_invocation_get_method(
	LaunchControlInvocation *self
){
	g_return_val_if_fail(LAUNCH_IS_CONTROL_INVOCATION(self), NULL);
	return self->method;
}

/**
 * launch_control_invocation_get_params:
 * @self: a #LaunchControlInvocation
 *
 * Returns: (transfer none): the parameters; an empty object when the
 *   request had none
 */
JsonObject *
launch_control_invocation_get_params(
	LaunchControlInvocation *self
){
	g_return_val_if_fail(LAUNCH_IS_CONTROL_INVOCATION(self), NULL);
	return self->params;
}

/**
 * launch_control_invocation_get_string:
 * @self: a #LaunchControlInvocation
 * @member: the parameter name
 * @required: whether a missing parameter is an error
 * @error: return location for a #GError
 *
 * A string parameter.  A missing required one, or one of another type,
 * sets %LAUNCH_ERROR_INVALID.
 *
 * Returns: (nullable): the string, owned by the invocation
 */
const gchar *
launch_control_invocation_get_string(
	LaunchControlInvocation  *self,
	const gchar              *member,
	gboolean                  required,
	GError                  **error
){
	JsonNode *node;

	g_return_val_if_fail(LAUNCH_IS_CONTROL_INVOCATION(self), NULL);
	node = json_object_get_member(self->params, member);
	if (node == NULL || JSON_NODE_HOLDS_NULL(node))
	{
		if (required)
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "%s: missing parameter \"%s\"", self->method, member);
		return NULL;
	}
	if (json_node_get_value_type(node) != G_TYPE_STRING)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "%s: \"%s\" must be a string", self->method, member);
		return NULL;
	}
	return json_node_get_string(node);
}

/**
 * launch_control_invocation_get_int:
 * @self: a #LaunchControlInvocation
 * @member: the parameter name
 * @fallback: the value when it is missing or not a number
 *
 * Returns: the integer parameter
 */
gint64
launch_control_invocation_get_int(
	LaunchControlInvocation *self,
	const gchar             *member,
	gint64                   fallback
){
	JsonNode *node;

	g_return_val_if_fail(LAUNCH_IS_CONTROL_INVOCATION(self), fallback);
	node = json_object_get_member(self->params, member);
	if (node == NULL || !JSON_NODE_HOLDS_VALUE(node))
		return fallback;
	if (json_node_get_value_type(node) == G_TYPE_INT64)
		return json_node_get_int(node);
	if (json_node_get_value_type(node) == G_TYPE_DOUBLE)
		return (gint64)json_node_get_double(node);
	return fallback;
}

/**
 * launch_control_invocation_get_bool:
 * @self: a #LaunchControlInvocation
 * @member: the parameter name
 * @fallback: the value when it is missing or not a boolean
 *
 * Returns: the boolean parameter
 */
gboolean
launch_control_invocation_get_bool(
	LaunchControlInvocation *self,
	const gchar             *member,
	gboolean                 fallback
){
	JsonNode *node;

	g_return_val_if_fail(LAUNCH_IS_CONTROL_INVOCATION(self), fallback);
	node = json_object_get_member(self->params, member);
	if (node == NULL || !JSON_NODE_HOLDS_VALUE(node) || json_node_get_value_type(node) != G_TYPE_BOOLEAN)
		return fallback;
	return json_node_get_boolean(node);
}

/**
 * launch_control_invocation_return_value:
 * @self: a #LaunchControlInvocation
 * @result: (nullable) (transfer full): the result; %NULL sends null
 *
 * Answers the call.
 */
void
launch_control_invocation_return_value(
	LaunchControlInvocation *self,
	JsonNode                *result
){
	g_return_if_fail(LAUNCH_IS_CONTROL_INVOCATION(self));
	invocation_send(self, result, 0, NULL, NULL);
}

/* the JSON-RPC code for a GError */
gint
launch_control_error_code(
	const GError *error
){
	if (error->domain == LAUNCH_ERROR)
		return LAUNCH_CONTROL_ERROR_BASE + error->code;
	return RPC_INTERNAL_ERROR;
}

/**
 * launch_control_invocation_return_error:
 * @self: a #LaunchControlInvocation
 * @error: the error
 *
 * Answers the call with an error.  A #LaunchError becomes code
 * %LAUNCH_CONTROL_ERROR_BASE + its code, with `data.name` its nick.
 */
void
launch_control_invocation_return_error(
	LaunchControlInvocation *self,
	const GError            *error
){
	const gchar *name;

	g_return_if_fail(LAUNCH_IS_CONTROL_INVOCATION(self));
	g_return_if_fail(error != NULL);
	name = error->domain == LAUNCH_ERROR ? launch_enum_to_nick(LAUNCH_TYPE_ERROR, error->code) : NULL;
	invocation_send(self, NULL, launch_control_error_code(error), error->message, name);
}

/**
 * launch_control_invocation_return_error_literal:
 * @self: a #LaunchControlInvocation
 * @code: a #LaunchError code
 * @message: the message
 *
 * Answers the call with a #LaunchError.
 */
void
launch_control_invocation_return_error_literal(
	LaunchControlInvocation *self,
	gint                     code,
	const gchar             *message
){
	g_autoptr(GError) error = NULL;

	g_return_if_fail(LAUNCH_IS_CONTROL_INVOCATION(self));
	error = g_error_new_literal(LAUNCH_ERROR, code, message);
	launch_control_invocation_return_error(self, error);
}
