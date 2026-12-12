/* test-gowl.c - placing launched windows under gowl, against a fake gowl
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A fake compositor listens on a Unix socket in a scratch directory, on
 * its own thread: it records every JSON-RPC request, answers them (tags.get
 * says tags 4 on FAKE-1; windows.list says one window), and pushes
 * window.added events when a test asks.  The real gowl is never touched.
 */

#include <string.h>
#include <gio/gio.h>
#include <gio/gunixsocketaddress.h>
#include <json-glib/json-glib.h>

#include <glib/gstdio.h>

#include "launch-test-util.h"

typedef struct
{
	GMainContext      *context;
	GMainLoop         *loop;
	GThread           *thread;
	GSocketService    *service;
	GSocketConnection *client;      /* the latest connection, for events */
	GMutex             lock;
	GCond              ready;
	gboolean           listening;
	GPtrArray         *requests;    /* "method params-json" */
} FakeGowl;

static FakeGowl fake;

/* -- the fake compositor (its own thread) ---------------------------------------- */

static void
fake_reply(
	GSocketConnection *connection,
	JsonNode          *id,
	const gchar       *result
){
	g_autoptr(JsonGenerator) generator = json_generator_new();
	g_autofree gchar *id_text = NULL;
	g_autofree gchar *line = NULL;

	json_generator_set_root(generator, id);
	id_text = json_generator_to_data(generator, NULL);
	line = g_strdup_printf("{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":%s}\n", id_text, result);
	g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(connection)), line, strlen(line), NULL, NULL,
	                          NULL);
}

typedef struct
{
	GSocketConnection *connection;
	GDataInputStream  *input;
} FakeClient;

static void fake_read(FakeClient *client);

static void
on_fake_line(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	FakeClient *client = user_data;
	g_autofree gchar *line = g_data_input_stream_read_line_finish_utf8(G_DATA_INPUT_STREAM(source), result, NULL, NULL);
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autoptr(JsonGenerator) generator = json_generator_new();
	g_autofree gchar *params_text = NULL;
	JsonObject *request;
	const gchar *method;
	JsonNode *id;

	if (line == NULL)
	{
		g_object_unref(client->input);
		g_object_unref(client->connection);
		g_free(client);
		return;
	}
	if (json_parser_load_from_data(parser, line, -1, NULL) && JSON_NODE_HOLDS_OBJECT(json_parser_get_root(parser)))
	{
		request = json_node_get_object(json_parser_get_root(parser));
		method = json_object_get_string_member_with_default(request, "method", "");
		if (json_object_has_member(request, "params"))
		{
			json_generator_set_root(generator, json_object_get_member(request, "params"));
			params_text = json_generator_to_data(generator, NULL);
		}
		g_mutex_lock(&fake.lock);
		g_ptr_array_add(fake.requests, g_strdup_printf("%s %s", method, params_text != NULL ? params_text : "{}"));
		g_mutex_unlock(&fake.lock);
		id = json_object_get_member(request, "id");
		if (id != NULL)
		{
			if (g_strcmp0(method, "tags.get") == 0)
				fake_reply(client->connection, id, "{\"monitor\":\"FAKE-1\",\"active\":4,\"previous\":1}");
			else if (g_strcmp0(method, "windows.list") == 0)
				fake_reply(client->connection, id, "[{\"id\":5,\"app_id\":\"librelaunch\",\"pid\":1}]");
			else
				fake_reply(client->connection, id, "{\"ok\":true}");
		}
	}
	fake_read(client);
}

static void
fake_read(
	FakeClient *client
){
	g_data_input_stream_read_line_async(client->input, G_PRIORITY_DEFAULT, NULL, on_fake_line, client);
}

static gboolean
on_fake_incoming(
	GSocketService    *service,
	GSocketConnection *connection,
	GObject           *source,
	gpointer           user_data
){
	FakeClient *client = g_new0(FakeClient, 1);

	(void)service;
	(void)source;
	(void)user_data;
	client->connection = g_object_ref(connection);
	client->input = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection)));
	g_mutex_lock(&fake.lock);
	g_clear_object(&fake.client);
	fake.client = g_object_ref(connection);
	g_mutex_unlock(&fake.lock);
	fake_read(client);
	return TRUE;
}

static gpointer
fake_thread(
	gpointer data
){
	const gchar *path = data;
	g_autoptr(GSocketAddress) address = g_unix_socket_address_new(path);
	g_autoptr(GError) error = NULL;

	g_main_context_push_thread_default(fake.context);
	fake.service = g_socket_service_new();
	g_assert_true(g_socket_listener_add_address(G_SOCKET_LISTENER(fake.service), address, G_SOCKET_TYPE_STREAM,
	                                            G_SOCKET_PROTOCOL_DEFAULT, NULL, NULL, &error));
	g_signal_connect(fake.service, "incoming", G_CALLBACK(on_fake_incoming), NULL);
	g_socket_service_start(fake.service);
	g_mutex_lock(&fake.lock);
	fake.listening = TRUE;
	g_cond_signal(&fake.ready);
	g_mutex_unlock(&fake.lock);
	g_main_loop_run(fake.loop);
	g_socket_service_stop(fake.service);
	g_socket_listener_close(G_SOCKET_LISTENER(fake.service));
	g_clear_object(&fake.service);
	/* end the client's pending read, then let every cancelled operation finish */
	g_mutex_lock(&fake.lock);
	if (fake.client != NULL)
		g_io_stream_close(G_IO_STREAM(fake.client), NULL, NULL);
	g_clear_object(&fake.client);
	g_mutex_unlock(&fake.lock);
	{
		guint i;

		for (i = 0; i < 50; i++)
		{
			while (g_main_context_iteration(fake.context, FALSE))
				;
			g_usleep(1000);
		}
	}
	g_main_context_pop_thread_default(fake.context);
	return NULL;
}

/* idle on the fake's thread: push one event to the connected client */
static gboolean
push_event(
	gpointer data
){
	g_autofree gchar *line = data;

	g_mutex_lock(&fake.lock);
	if (fake.client != NULL)
		g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(fake.client)), line, strlen(line), NULL, NULL,
		                          NULL);
	g_mutex_unlock(&fake.lock);
	return G_SOURCE_REMOVE;
}

static void
send_window_added(
	gint64 window,
	gint   pid
){
	gchar *line = g_strdup_printf("{\"jsonrpc\":\"2.0\",\"method\":\"event\",\"params\":{\"event\":\"window.added\",\"seq\":1,"
	                              "\"time\":0,\"data\":{\"id\":%" G_GINT64_FORMAT ",\"window\":{\"id\":%" G_GINT64_FORMAT
	                              ",\"app_id\":\"game\",\"pid\":%d}}}}\n", window, window, pid);

	g_main_context_invoke(fake.context, push_event, line);
}

/* -- the fixture ---------------------------------------------------------------- */

typedef struct
{
	gchar         *dir;
	gchar         *socket;
	LaunchConfig  *config;
	LaunchLibrary *library;
	LaunchService *service;
	LaunchGowl    *gowl;
} Fixture;

static void
fixture_setup(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *db = NULL;

	(void)data;
	f->dir = launch_test_tmpdir();
	f->socket = g_build_filename(f->dir, "gowl.sock", NULL);
	memset(&fake, 0, sizeof(fake));
	fake.context = g_main_context_new();
	fake.loop = g_main_loop_new(fake.context, FALSE);
	fake.requests = g_ptr_array_new_with_free_func(g_free);
	g_mutex_init(&fake.lock);
	g_cond_init(&fake.ready);
	fake.thread = g_thread_new("fake-gowl", fake_thread, f->socket);
	g_mutex_lock(&fake.lock);
	while (!fake.listening)
		g_cond_wait(&fake.ready, &fake.lock);
	g_mutex_unlock(&fake.lock);

	db = g_build_filename(f->dir, "library.db", NULL);
	f->config = launch_config_new();
	g_assert_true(launch_config_set_string(f->config, "gowl.socket", f->socket, &error));
	g_assert_true(launch_config_set_string(f->config, "saves.auto_backup", "off", &error));
	g_assert_no_error(error);
	f->library = launch_library_open(db, &error);
	g_assert_no_error(error);
	f->service = launch_service_new(f->config, f->library);
	launch_service_set_uses_scopes(f->service, FALSE);
	f->gowl = launch_gowl_new(f->config, f->library, f->service);
}

static void
fixture_teardown(
	Fixture       *f,
	gconstpointer  data
){
	(void)data;
	g_clear_object(&f->gowl);
	g_clear_object(&f->service);
	g_clear_object(&f->library);
	g_clear_object(&f->config);
	g_main_loop_quit(fake.loop);
	g_thread_join(fake.thread);
	g_main_loop_unref(fake.loop);
	g_main_context_unref(fake.context);
	g_ptr_array_unref(fake.requests);
	g_mutex_clear(&fake.lock);
	g_cond_clear(&fake.ready);
	launch_test_rmdir(f->dir);
	g_free(f->dir);
	g_free(f->socket);
}

/* whether a request starting with @prefix was received */
static gboolean
received(
	const gchar *prefix
){
	gboolean found = FALSE;
	guint i;

	g_mutex_lock(&fake.lock);
	for (i = 0; i < fake.requests->len && !found; i++)
		found = g_str_has_prefix(g_ptr_array_index(fake.requests, i), prefix);
	g_mutex_unlock(&fake.lock);
	return found;
}

/* runs the main context until @prefix arrives (or ten seconds pass) */
static gboolean
wait_for(
	const gchar *prefix
){
	gint64 until = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;

	while (!received(prefix) && g_get_monotonic_time() < until)
	{
		g_main_context_iteration(NULL, FALSE);
		g_usleep(5000);
	}
	return received(prefix);
}

/* runs the main context for @ms */
static void
spin(
	guint ms
){
	gint64 until = g_get_monotonic_time() + (gint64)ms * 1000;

	while (g_get_monotonic_time() < until)
	{
		g_main_context_iteration(NULL, FALSE);
		g_usleep(5000);
	}
}

/* an item whose program sleeps @seconds */
static LaunchItem *
sleeper(
	Fixture        *f,
	const gchar    *title,
	LaunchItemKind  kind,
	guint           seconds
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *file = g_strdup_printf("%s.sh", title);
	g_autofree gchar *path = g_build_filename(f->dir, file, NULL);
	g_autofree gchar *script = g_strdup_printf("#!/bin/sh\nsleep %u\n", seconds);
	LaunchItem *item;

	g_assert_true(g_file_set_contents(path, script, -1, NULL));
	g_assert_cmpint(g_chmod(path, 0755), ==, 0);
	item = launch_item_new(title, kind, LAUNCH_PROVIDER_PATH, path);
	g_assert_true(launch_library_add_item(f->library, item, NULL, &error));
	g_assert_no_error(error);
	return item;
}

/* -- tests ---------------------------------------------------------------------- */

static void
test_rules(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchItem) game = sleeper(f, "Game", LAUNCH_ITEM_KIND_GAME, 0);
	g_autoptr(LaunchItem) app = sleeper(f, "App", LAUNCH_ITEM_KIND_APP, 0);
	g_autoptr(LaunchGowlRule) none = launch_gowl_get_rule(f->gowl, game);
	g_autoptr(LaunchGowlRule) set = g_new0(LaunchGowlRule, 1);
	g_autoptr(LaunchGowlRule) back = NULL;
	g_autoptr(LaunchGowlRule) game_default = NULL;
	g_autoptr(LaunchGowlRule) app_default = NULL;

	(void)data;
	g_assert_cmpint(none->tag, ==, 0);
	g_assert_null(none->monitor);
	g_assert_false(none->set_fullscreen);

	set->tag = 9;
	set->monitor = g_strdup("DP-2");
	set->set_fullscreen = TRUE;
	set->fullscreen = TRUE;
	g_assert_true(launch_gowl_set_rule(f->gowl, game, set, &error));
	back = launch_gowl_get_rule(f->gowl, game);
	g_assert_cmpint(back->tag, ==, 9);
	g_assert_cmpstr(back->monitor, ==, "DP-2");
	g_assert_true(back->set_fullscreen && back->fullscreen);
	g_assert_false(back->set_floating);

	set->tag = 40;
	g_assert_false(launch_gowl_set_rule(f->gowl, game, set, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);

	/* defaults apply to games and ROMs only */
	g_assert_true(launch_config_set_int(f->config, "gowl.games_tag", 7, NULL));
	g_assert_true(launch_config_set_boolean(f->config, "gowl.fullscreen_games", TRUE, NULL));
	game_default = launch_gowl_get_effective_rule(f->gowl, game);
	g_assert_cmpint(game_default->tag, ==, 9);       /* its own rule wins */
	app_default = launch_gowl_get_effective_rule(f->gowl, app);
	g_assert_cmpint(app_default->tag, ==, 0);
	g_assert_false(app_default->set_fullscreen);
}

/* a launched game's window goes to its tag, full screen, and is followed; the view comes back */
static void
test_place_and_return(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchItem) game = sleeper(f, "Placed Game", LAUNCH_ITEM_KIND_GAME, 2);
	g_autoptr(LaunchGowlRule) rule = g_new0(LaunchGowlRule, 1);
	LaunchSession *session;

	(void)data;
	rule->tag = 9;
	rule->set_fullscreen = TRUE;
	rule->fullscreen = TRUE;
	g_assert_true(launch_gowl_set_rule(f->gowl, game, rule, &error));
	session = launch_service_launch(f->service, game, NULL, &error);
	g_assert_no_error(error);
	g_assert_nonnull(session);

	/* it connected, subscribed and asked what is in view */
	g_assert_true(wait_for("events.subscribe {\"events\":[\"window.added\"]}"));
	g_assert_true(wait_for("tags.get"));
	g_assert_true(launch_gowl_get_connected(f->gowl));
	spin(100);

	/* someone else's window: left alone */
	send_window_added(41, 1);
	spin(200);
	g_assert_false(received("window.set_tags"));

	/* the game's window (its process is the session's) */
	send_window_added(42, launch_session_get_pid(session));
	g_assert_true(wait_for("window.set_tags {\"id\":42,\"tag\":9}"));
	g_assert_true(wait_for("window.set_fullscreen {\"id\":42,\"value\":true}"));
	g_assert_true(wait_for("window.focus {\"id\":42}"));
	g_assert_false(received("window.set_floating"));

	/* the game exits: the tags in view before come back, and the connection closes */
	g_assert_true(wait_for("tags.view {\"monitor\":\"FAKE-1\",\"tags\":4}"));
	spin(100);
	g_assert_false(launch_gowl_get_connected(f->gowl));
}

/* a monitor sends it there; gowl.follow off leaves the view (and so no return) */
static void
test_monitor_no_follow(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchItem) game = sleeper(f, "Monitor Game", LAUNCH_ITEM_KIND_GAME, 1);
	g_autoptr(LaunchGowlRule) rule = g_new0(LaunchGowlRule, 1);
	LaunchSession *session;

	(void)data;
	g_assert_true(launch_config_set_boolean(f->config, "gowl.follow", FALSE, NULL));
	rule->tag = 3;
	rule->monitor = g_strdup("HDMI-A-1");
	rule->set_floating = TRUE;
	rule->floating = FALSE;
	g_assert_true(launch_gowl_set_rule(f->gowl, game, rule, &error));
	session = launch_service_launch(f->service, game, NULL, &error);
	g_assert_no_error(error);
	g_assert_true(wait_for("tags.get"));
	spin(100);
	send_window_added(50, launch_session_get_pid(session));
	g_assert_true(wait_for("window.send_to_monitor {\"id\":50,\"monitor\":\"HDMI-A-1\",\"tag\":3}"));
	g_assert_true(wait_for("window.set_floating {\"id\":50,\"value\":false}"));
	spin(1500);
	g_assert_false(received("window.focus"));
	g_assert_false(received("tags.view"));
}

/* the picker's own windows float, centred */
static void
test_float_picker(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;

	(void)data;
	g_assert_true(launch_gowl_float_own_windows(f->config, 640, 520, &error));
	g_assert_no_error(error);
	g_assert_true(received("windows.list {\"mine\":true}"));
	g_assert_true(received("window.center {\"id\":5,\"width\":640,\"height\":520}"));

	/* turned off: nothing is asked */
	g_ptr_array_set_size(fake.requests, 0);
	g_assert_true(launch_config_set_boolean(f->config, "gowl.float_picker", FALSE, NULL));
	g_assert_true(launch_gowl_float_own_windows(f->config, 640, 520, &error));
	g_assert_cmpuint(fake.requests->len, ==, 0);
}

/* without gowl: launches work and nothing connects */
static void
test_no_gowl(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchItem) game = sleeper(f, "Lonely Game", LAUNCH_ITEM_KIND_GAME, 0);
	g_autofree gchar *missing = g_build_filename(f->dir, "missing.sock", NULL);

	(void)data;
	g_assert_true(launch_config_set_string(f->config, "gowl.socket", missing, &error));
	g_assert_false(launch_gowl_is_available(f->config));
	g_assert_nonnull(launch_service_launch(f->service, game, NULL, &error));
	g_assert_no_error(error);
	spin(300);
	g_assert_false(launch_gowl_get_connected(f->gowl));
	g_assert_cmpuint(fake.requests->len, ==, 0);
	g_assert_true(launch_gowl_float_own_windows(f->config, 640, 520, &error));
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);
#define ADD(path, func) g_test_add(path, Fixture, NULL, fixture_setup, func, fixture_teardown)
	ADD("/gowl/rules", test_rules);
	ADD("/gowl/place-and-return", test_place_and_return);
	ADD("/gowl/monitor-no-follow", test_monitor_no_follow);
	ADD("/gowl/float-picker", test_float_picker);
	ADD("/gowl/no-gowl", test_no_gowl);
#undef ADD
	return g_test_run();
}
