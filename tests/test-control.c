/* test-control.c - the control server, its methods, events and client
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The server runs on this thread's main loop; blocking clients run on a
 * worker thread (a blocking client on the server's own thread would wait
 * forever).  Each test gets a private database and socket.
 */

#include <sys/stat.h>
#include <gio/gunixsocketaddress.h>

#include "launch-test-util.h"

typedef struct
{
	gchar     *dir;
	gchar     *socket;
	LaunchApp *app;
	GMainLoop *loop;
} Fixture;

static void
fixture_setup(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *db = NULL;
	g_autofree gchar *logs = NULL;
	LaunchConfig *config;

	(void)data;
	f->dir = launch_test_tmpdir();
	db = g_build_filename(f->dir, "library.db", NULL);
	logs = g_build_filename(f->dir, "logs", NULL);
	/* one socket path for the whole run, set in main() before any thread */
	f->socket = g_strdup(g_getenv("LAUNCH_CONTROL_SOCKET"));
	config = launch_config_new();
	g_assert_true(launch_config_set_string(config, "library.database", db, &error));
	g_assert_true(launch_config_set_string(config, "launch.log_dir", logs, &error));
	g_assert_true(launch_config_set_boolean(config, "launch.systemd_scope", FALSE, &error));
	f->app = launch_app_new(config);
	g_object_unref(config);
	g_assert_true(launch_app_startup(f->app, &error));
	g_assert_no_error(error);
	launch_service_set_uses_scopes(launch_app_get_service(f->app), FALSE);
	f->loop = g_main_loop_new(NULL, FALSE);
}

static void
fixture_teardown(
	Fixture       *f,
	gconstpointer  data
){
	(void)data;
	g_clear_object(&f->app);
	g_main_loop_unref(f->loop);
	launch_test_rmdir(f->dir);
	g_free(f->socket);
	g_free(f->dir);
}

/* runs @func on a thread while the main loop serves, then returns */
typedef void (*ClientFunc)(Fixture *f);

typedef struct
{
	Fixture    *f;
	ClientFunc  func;
} ThreadData;

static gboolean
quit_loop(
	gpointer user_data
){
	g_main_loop_quit(user_data);
	return G_SOURCE_REMOVE;
}

static gpointer
client_thread(
	gpointer user_data
){
	ThreadData *data = user_data;

	data->func(data->f);
	g_idle_add(quit_loop, data->f->loop);
	return NULL;
}

static void
run_client(
	Fixture    *f,
	ClientFunc  func
){
	ThreadData data;
	GThread *thread;

	data.f = f;
	data.func = func;
	thread = g_thread_new("client", client_thread, &data);
	g_main_loop_run(f->loop);
	g_thread_join(thread);
}

static void
start_server(
	Fixture *f
){
	g_autoptr(GError) error = NULL;

	g_assert_true(launch_app_start_control(f->app, &error));
	g_assert_no_error(error);
	g_assert_nonnull(launch_app_get_control(f->app));
	g_assert_cmpstr(launch_control_server_get_path(launch_app_get_control(f->app)), ==, f->socket);
}

/* -- methods ------------------------------------------------------------- */

static JsonNode *
call(
	LaunchControlClient  *client,
	const gchar          *method,
	const gchar          *params_json,
	GError              **error
){
	g_autoptr(JsonParser) parser = json_parser_new();

	if (params_json == NULL)
		return launch_control_client_call(client, method, NULL, error);
	g_assert_true(json_parser_load_from_data(parser, params_json, -1, NULL));
	return launch_control_client_call(client, method, json_node_get_object(json_parser_get_root(parser)), error);
}

static void
methods_client(
	Fixture *f
){
	g_autoptr(LaunchControlClient) client = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(JsonNode) info = NULL;
	g_autoptr(JsonNode) added = NULL;
	g_autoptr(JsonNode) list = NULL;
	g_autoptr(JsonNode) item = NULL;
	g_autoptr(JsonNode) ok = NULL;
	g_autoptr(JsonNode) query = NULL;
	g_autoptr(JsonNode) value = NULL;
	g_autoptr(JsonNode) command = NULL;
	g_autoptr(JsonNode) missing = NULL;
	JsonObject *object;

	(void)f;
	client = launch_control_client_connect(NULL, &error);
	g_assert_no_error(error);

	info = call(client, "instance.info", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(json_object_get_string_member(json_node_get_object(info), "version"), ==, launch_get_version_string());

	added = call(client, "items.add", "{\"program\":\"/bin/true\",\"title\":\"Truthy\",\"kind\":\"tool\"}", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(json_object_get_string_member(json_node_get_object(added), "kind"), ==, "tool");

	list = call(client, "items.list", "{\"kind\":\"tool\"}", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(json_array_get_length(json_node_get_array(list)), ==, 1);

	ok = call(client, "tags.add", "{\"item\":\"Truthy\",\"tag\":\"demo\"}", &error);
	g_assert_no_error(error);
	g_clear_pointer(&ok, json_node_unref);
	ok = call(client, "notes.add", "{\"item\":\"truthy\",\"text\":\"a note\"}", &error);
	g_assert_no_error(error);

	item = call(client, "items.get", "{\"item\":\"Truthy\"}", &error);
	g_assert_no_error(error);
	object = json_node_get_object(item);
	g_assert_cmpstr(json_array_get_string_element(json_object_get_array_member(object, "tags"), 0), ==, "demo");
	g_assert_cmpuint(json_array_get_length(json_object_get_array_member(object, "notes")), ==, 1);
	g_assert_cmpuint(json_array_get_length(json_object_get_array_member(object, "profiles")), ==, 1);

	command = call(client, "profiles.command", "{\"item\":\"Truthy\"}", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(json_object_get_string_member(json_node_get_object(command), "command"), ==, "/bin/true");

	query = call(client, "query", "{\"query\":\"items | fields title\"}", &error);
	g_assert_no_error(error);
	g_assert_nonnull(query);

	/* library.health: Truthy launches and is a tool (no cover needed) */
	{
		g_autoptr(JsonNode) health = call(client, "library.health", NULL, &error);
		g_autoptr(JsonNode) picked = NULL;

		g_assert_no_error(error);
		g_assert_cmpuint(json_array_get_length(json_node_get_array(health)), ==, 0);
		/* library.stats: every week of the period; org as text */
		{
			g_autoptr(JsonNode) stats = call(client, "library.stats", "{\"weeks\":6}", &error);
			g_autoptr(JsonNode) org = NULL;

			g_assert_no_error(error);
			g_assert_cmpuint(json_array_get_length(json_object_get_array_member(json_node_get_object(stats), "weeks")),
			                 ==, 6);
			org = call(client, "library.stats", "{\"format\":\"org\"}", &error);
			g_assert_no_error(error);
			g_assert_true(g_str_has_prefix(json_node_get_string(org), "* Playtime ["));
		}
		/* artwork.set: a local file; a bad kind; neither url nor file */
		{
			g_autofree gchar *image = NULL;
			g_autofree gchar *params = NULL;
			g_autoptr(JsonNode) set = NULL;
			gint fd = g_file_open_tmp("launch-art-XXXXXX.png", &image, NULL);

			g_assert_cmpint(fd, >=, 0);
			close(fd);
			params = g_strdup_printf("{\"item\":\"Truthy\",\"kind\":\"hero\",\"file\":\"%s\"}", image);
			set = call(client, "artwork.set", params, &error);
			g_assert_no_error(error);
			g_assert_cmpstr(json_node_get_string(set), ==, image);
			g_clear_pointer(&set, json_node_unref);
			set = call(client, "artwork.set", "{\"item\":\"Truthy\",\"kind\":\"poster\",\"file\":\"/x\"}", &error);
			g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
			g_clear_error(&error);
			set = call(client, "artwork.set", "{\"item\":\"Truthy\"}", &error);
			g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
			g_clear_error(&error);
			g_unlink(image);
		}
		/* items.random: the one tool; a kind with nothing is not found */
		picked = call(client, "items.random", "{\"kind\":\"tool\"}", &error);
		g_assert_no_error(error);
		g_assert_cmpstr(json_object_get_string_member(json_node_get_object(picked), "title"), ==, "Truthy");
		g_clear_pointer(&picked, json_node_unref);
		picked = call(client, "items.random", "{\"kind\":\"rom\"}", &error);
		g_assert_null(picked);
		g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND);
		g_clear_error(&error);
	}

	value = call(client, "config.get", "{\"key\":\"ui.theme\"}", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(json_node_get_string(value), ==, "catppuccin-mocha");

	/* errors come back as the LaunchError they were */
	missing = call(client, "items.get", "{\"item\":\"no such thing\"}", &error);
	g_assert_null(missing);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND);
	g_clear_error(&error);
	missing = call(client, "items.get", "{}", &error);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
	g_clear_error(&error);
	missing = call(client, "config.set", "{\"key\":\"plugins.enabled\",\"value\":\"true\"}", &error);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_DENIED);
	g_clear_error(&error);
	missing = call(client, "no.such.method", NULL, &error);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONTROL);
}

static void
test_methods(
	Fixture       *f,
	gconstpointer  data
){
	(void)data;
	start_server(f);
	run_client(f, methods_client);
}

/* -- framing -------------------------------------------------------------- */

static gchar *
raw_exchange(
	GDataInputStream *in,
	GOutputStream    *out,
	const gchar      *line
){
	g_autoptr(GError) error = NULL;
	gchar *answer;

	g_assert_true(g_output_stream_write_all(out, line, strlen(line), NULL, NULL, &error));
	g_assert_true(g_output_stream_write_all(out, "\n", 1, NULL, NULL, &error));
	answer = g_data_input_stream_read_line(in, NULL, NULL, &error);
	g_assert_no_error(error);
	return answer;
}

static void
framing_client(
	Fixture *f
){
	g_autoptr(GSocketClient) socket_client = g_socket_client_new();
	g_autoptr(GSocketAddress) address = g_unix_socket_address_new(f->socket);
	g_autoptr(GSocketConnection) connection = NULL;
	g_autoptr(GDataInputStream) in = NULL;
	g_autoptr(GError) error = NULL;
	GOutputStream *out;
	g_autofree gchar *a = NULL;
	g_autofree gchar *b = NULL;
	g_autofree gchar *c = NULL;
	g_autofree gchar *d = NULL;
	g_autofree gchar *e = NULL;

	connection = g_socket_client_connect(socket_client, G_SOCKET_CONNECTABLE(address), NULL, &error);
	g_assert_no_error(error);
	in = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection)));
	out = g_io_stream_get_output_stream(G_IO_STREAM(connection));

	a = raw_exchange(in, out, "this is not json");
	g_assert_nonnull(strstr(a, "-32700"));
	b = raw_exchange(in, out, "[1,2,3]");
	g_assert_nonnull(strstr(b, "-32600"));
	c = raw_exchange(in, out, "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"nope\"}");
	g_assert_nonnull(strstr(c, "-32601"));
	g_assert_nonnull(strstr(c, "\"id\":7"));
	d = raw_exchange(in, out, "{\"jsonrpc\":\"2.0\",\"id\":\"x\",\"method\":\"ping\",\"params\":[1]}");
	g_assert_nonnull(strstr(d, "-32602"));
	/* the connection survives bad requests */
	e = raw_exchange(in, out, "{\"jsonrpc\":\"2.0\",\"id\":\"s\",\"method\":\"ping\"}");
	g_assert_nonnull(strstr(e, "\"result\":\"pong\""));
	g_assert_nonnull(strstr(e, "\"id\":\"s\""));
}

static void
test_framing(
	Fixture       *f,
	gconstpointer  data
){
	(void)data;
	start_server(f);
	run_client(f, framing_client);
}

/* -- events --------------------------------------------------------------- */

static void
events_client(
	Fixture *f
){
	g_autoptr(LaunchControlClient) client = NULL;
	g_autoptr(LaunchControlClient) writer = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(JsonNode) added = NULL;
	g_autoptr(JsonObject) first = NULL;
	g_autoptr(JsonObject) event = NULL;
	static const gchar * const topics[] = { "item", NULL };

	(void)f;
	client = launch_control_client_connect(NULL, &error);
	g_assert_no_error(error);
	g_assert_true(launch_control_client_subscribe(client, topics, &error));

	/* a change made by another connection reaches the subscriber */
	writer = launch_control_client_connect(NULL, &error);
	g_assert_no_error(error);
	added = call(writer, "items.add", "{\"program\":\"/bin/true\",\"title\":\"Evented\"}", &error);
	g_assert_no_error(error);

	first = launch_control_client_next_event(client, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(json_object_get_string_member(first, "topic"), ==, "item");
	g_assert_cmpstr(json_object_get_string_member(first, "type"), ==, "added");
	g_assert_cmpstr(json_object_get_string_member(json_object_get_object_member(first, "data"), "title"), ==,
	                "Evented");
	(void)event;
}

static void
test_events(
	Fixture       *f,
	gconstpointer  data
){
	(void)data;
	start_server(f);
	run_client(f, events_client);
}

/* -- forwarding a launch -------------------------------------------------- */

static gchar *forward_item_id = NULL;

static void
forward_client(
	Fixture *f
){
	g_autoptr(GError) error = NULL;
	g_autoptr(JsonObject) session = NULL;
	gint status;

	(void)f;
	status = -1;
	g_assert_true(launch_control_forward_launch(forward_item_id, NULL, TRUE, &session, &status, &error));
	g_assert_no_error(error);
	g_assert_cmpint(status, ==, 0);
	g_assert_cmpstr(json_object_get_string_member(session, "item_id"), ==, forward_item_id);
}

static void
test_forward_launch(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchItem) item = NULL;

	(void)data;
	item = launch_item_new("Truthy", LAUNCH_ITEM_KIND_TOOL, LAUNCH_PROVIDER_PATH, "/bin/true");
	g_assert_true(launch_library_add_item(launch_app_get_library(f->app), item, NULL, &error));
	forward_item_id = g_strdup(launch_item_get_id(item));

	/* with no primary instance the caller is told to launch by itself */
	g_assert_false(launch_control_forward_launch(forward_item_id, NULL, FALSE, NULL, NULL, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NO_INSTANCE);
	g_clear_error(&error);

	start_server(f);
	run_client(f, forward_client);
	g_clear_pointer(&forward_item_id, g_free);
}

/* -- the primary instance ------------------------------------------------- */

static void
test_conflict_and_stale(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchControlServer) second = NULL;

	(void)data;
	start_server(f);
	g_assert_true(g_file_test(f->socket, G_FILE_TEST_EXISTS));

	/* a second server on the same path is told another instance is primary */
	second = launch_control_server_new(f->app);
	g_assert_false(launch_control_server_start(second, f->socket, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFLICT);
	g_clear_error(&error);

	/* stopping removes the socket */
	launch_control_server_stop(launch_app_get_control(f->app));
	g_assert_false(g_file_test(f->socket, G_FILE_TEST_EXISTS));

	/* a file nobody answers on (a crashed instance) is cleaned up */
	g_assert_true(g_file_set_contents(f->socket, "stale", -1, NULL));
	g_assert_true(launch_control_server_start(second, f->socket, &error));
	g_assert_no_error(error);
	g_assert_true(launch_control_server_is_running(second));
	launch_control_server_stop(second);
}

static void
test_directory_permissions(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchControlServer) server = NULL;
	g_autofree gchar *open_dir = g_build_filename(f->dir, "open", NULL);
	g_autofree gchar *path = g_build_filename(open_dir, "control.sock", NULL);

	(void)data;
	/* a directory others can enter could leak the socket: refuse it */
	g_assert_cmpint(g_mkdir(open_dir, 0755), ==, 0);
	g_assert_cmpint(chmod(open_dir, 0755), ==, 0);
	server = launch_control_server_new(f->app);
	g_assert_false(launch_control_server_start(server, path, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_DENIED);
}

static void
test_method_registry(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(LaunchControlServer) server = NULL;
	g_auto(GStrv) names = NULL;

	(void)data;
	server = launch_control_server_new(f->app);
	names = launch_control_server_list_methods(server);
	g_assert_true(g_strv_contains((const gchar * const *)names, "items.list"));
	g_assert_true(g_strv_contains((const gchar * const *)names, "launch"));
	g_assert_true(g_strv_contains((const gchar * const *)names, "events.subscribe"));
	g_assert_true(launch_control_server_unregister_method(server, "launch"));
	g_assert_false(launch_control_server_unregister_method(server, "launch"));
}

int
main(
	int    argc,
	char **argv
){
	g_autofree gchar *run_dir = NULL;
	g_autofree gchar *socket = NULL;
	gint status;

	g_test_init(&argc, &argv, NULL);
	run_dir = launch_test_tmpdir();
	socket = g_build_filename(run_dir, "run", "control.sock", NULL);
	g_setenv("LAUNCH_CONTROL_SOCKET", socket, TRUE);
#define ADD(path, func) g_test_add(path, Fixture, NULL, fixture_setup, func, fixture_teardown)
	ADD("/control/registry", test_method_registry);
	ADD("/control/methods", test_methods);
	ADD("/control/framing", test_framing);
	ADD("/control/events", test_events);
	ADD("/control/forward-launch", test_forward_launch);
	ADD("/control/conflict-and-stale", test_conflict_and_stale);
	ADD("/control/directory-permissions", test_directory_permissions);
#undef ADD
	status = g_test_run();
	launch_test_rmdir(run_dir);
	return status;
}
