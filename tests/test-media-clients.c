/* test-media-clients.c - media servers through the CLI and the control socket
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The fake servers of media-fakes.h answer both: the `librelaunch media`
 * verb runs as a child process (secrets on its stdin), and the media.*
 * control methods are called from a worker thread while this thread's
 * main loop serves them.
 */

#include <sys/stat.h>
#include <glib/gstdio.h>
#include "media-fakes.h"

/* -- the CLI ---------------------------------------------------------------------- */

typedef struct
{
	gchar *dir;
	gchar *config;
} CliFixture;

static void
cli_setup(
	CliFixture    *f,
	gconstpointer  data
){
	g_autofree gchar *db = NULL;
	g_autofree gchar *text = NULL;

	(void)data;
	fakes_reset();
	f->dir = launch_test_tmpdir();
	db = g_build_filename(f->dir, "library.db", NULL);
	f->config = g_build_filename(f->dir, "config.yaml", NULL);
	/* the player: a program that exits at once (no IPC) */
	text = g_strdup_printf("library:\n  database: %s\nlaunch:\n  systemd_scope: false\n"
	                       "media:\n  player: \"true\"\n", db);
	g_assert_true(g_file_set_contents(f->config, text, -1, NULL));
}

static void
cli_teardown(
	CliFixture    *f,
	gconstpointer  data
){
	(void)data;
	launch_test_rmdir(f->dir);
	g_free(f->dir);
	g_free(f->config);
}

/* runs `librelaunch ARGS` with @input on stdin; returns the exit status */
static gint
run_cli(
	CliFixture   *f,
	const gchar  *input,
	gchar       **out,
	gchar       **err,
	...
){
	g_autoptr(GSubprocessLauncher) launcher = NULL;
	g_autoptr(GSubprocess) process = NULL;
	g_autoptr(GPtrArray) argv = g_ptr_array_new();
	g_autoptr(GError) error = NULL;
	g_autofree gchar *socket = g_build_filename(f->dir, "no-instance.sock", NULL);
	const gchar *arg;
	va_list args;

	g_ptr_array_add(argv, (gpointer)g_getenv("LAUNCH_TEST_BIN"));
	va_start(args, err);
	while ((arg = va_arg(args, const gchar *)) != NULL)
		g_ptr_array_add(argv, (gpointer)arg);
	va_end(args);
	g_ptr_array_add(argv, NULL);

	launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE |
	                                     G_SUBPROCESS_FLAGS_STDERR_PIPE);
	g_subprocess_launcher_setenv(launcher, "LAUNCH_CONFIG", f->config, TRUE);
	/* no running instance: the CLI does the work itself */
	g_subprocess_launcher_setenv(launcher, "LAUNCH_CONTROL_SOCKET", socket, TRUE);
	process = g_subprocess_launcher_spawnv(launcher, (const gchar * const *)argv->pdata, &error);
	g_assert_no_error(error);
	g_assert_true(g_subprocess_communicate_utf8(process, input, NULL, out, err, &error));
	g_assert_no_error(error);
	return g_subprocess_get_if_exited(process) ? g_subprocess_get_exit_status(process) : -1;
}

static void
test_cli(
	CliFixture    *f,
	gconstpointer  data
){
	g_autofree gchar *jf1 = g_strdup_printf("%s/jf1", fake.base);
	g_autofree gchar *jf2 = g_strdup_printf("%s/jf2", fake.base);
	gchar *out = NULL;
	gchar *err = NULL;
	gint status;

	(void)data;
#define RESET() G_STMT_START { g_clear_pointer(&out, g_free); g_clear_pointer(&err, g_free); } G_STMT_END
	status = run_cli(f, NULL, &out, &err, "media", "backends", NULL);
	g_assert_cmpint(status, ==, 0);
	g_assert_nonnull(strstr(out, "jellyfin\tJellyfin\t"));
	g_assert_nonnull(strstr(out, "plex\tPlex\t"));
	g_assert_nonnull(strstr(out, "quick-connect"));
	RESET();

	/* a wrong password: an error, nothing added */
	status = run_cli(f, "nope\n", &out, &err, "media", "server", "add", "jellyfin", jf1, "--user", "zach",
	                 "--password-stdin", NULL);
	g_assert_cmpint(status, ==, 1);
	g_assert_nonnull(strstr(err, "refused the credentials"));
	RESET();
	/* no way to sign in given: usage */
	status = run_cli(f, NULL, &out, &err, "media", "server", "add", "jellyfin", jf1, NULL);
	g_assert_cmpint(status, ==, 2);
	RESET();

	/* the password on stdin; added and synced */
	status = run_cli(f, "secret\n", &out, &err, "media", "server", "add", "jellyfin", jf1, "--user", "zach",
	                 "--password-stdin", "--name", "Living room", NULL);
	g_assert_cmpint(status, ==, 0);
	g_assert_nonnull(strstr(out, "\tjellyfin\tLiving room\t"));
	g_assert_nonnull(strstr(out, "3 added"));
	RESET();

	/* Quick Connect: the code is shown, then the server is added */
	g_mutex_lock(&fakes.lock);
	fakes.quick_polls = 0;
	g_mutex_unlock(&fakes.lock);
	status = run_cli(f, NULL, &out, &err, "media", "server", "add", "jellyfin", jf2, "--quick-connect", "--no-sync",
	                 NULL);
	g_assert_cmpint(status, ==, 0);
	g_assert_nonnull(strstr(err, "424242"));
	g_assert_nonnull(strstr(out, "Home jf2"));
	RESET();

	/* plex.tv: the link, the account's servers, the one that answers */
	status = run_cli(f, NULL, &out, &err, "media", "server", "add", "plex", "--pin", "--no-sync", NULL);
	g_assert_cmpint(status, ==, 0);
	g_assert_nonnull(strstr(err, "https://app.plex.tv/auth#?clientID="));
	g_assert_nonnull(strstr(out, "\tplex\tPlex Den\t"));
	g_assert_nonnull(strstr(out, "/plex1"));
	RESET();

	status = run_cli(f, NULL, &out, &err, "media", "servers", "--format", "json", NULL);
	g_assert_cmpint(status, ==, 0);
	g_assert_nonnull(strstr(out, "\"name\" : \"Living room\""));
	g_assert_nonnull(strstr(out, "\"name\" : \"Home jf2\""));
	g_assert_nonnull(strstr(out, "\"name\" : \"Plex Den\""));
	/* never a token */
	g_assert_null(strstr(out, JF_TOKEN));
	g_assert_null(strstr(out, PLEX_TOKEN));
	RESET();

	status = run_cli(f, NULL, &out, &err, "media", "sync", "Plex Den", NULL);
	g_assert_cmpint(status, ==, 0);
	g_assert_nonnull(strstr(out, "2 added"));
	RESET();
	status = run_cli(f, NULL, &out, &err, "media", "server", "test", "Plex Den", NULL);
	g_assert_cmpint(status, ==, 0);
	g_assert_cmpstr(out, ==, "Plex 1.41.3 on Plex Den\n");
	RESET();

	/* browsing */
	status = run_cli(f, NULL, &out, &err, "media", "continue", NULL);
	g_assert_cmpint(status, ==, 0);
	g_assert_nonnull(strstr(out, "pe2\tNinth Floor · S01E02 · Episode 2"));
	g_assert_nonnull(strstr(out, "e2\tLantern Run · S01E02 · The Long Haul\t0:30/43:20\tin progress"));
	RESET();
	status = run_cli(f, NULL, &out, &err, "media", "episodes", "Lantern Run", "--season", "1", NULL);
	g_assert_cmpint(status, ==, 0);
	g_assert_nonnull(strstr(out, "e1\tLantern Run · S01E01 · Departure\t-/43:20\twatched"));
	g_assert_nonnull(strstr(out, "e3\tLantern Run · S01E03 · Salvage"));
	RESET();
	status = run_cli(f, NULL, &out, &err, "media", "episodes", "Blue Hours", "--format", "json", NULL);
	g_assert_cmpint(status, ==, 0);
	g_assert_nonnull(strstr(out, "\"kind\" : \"track\""));
	RESET();
	/* not a media item */
	status = run_cli(f, NULL, &out, &err, "media", "episodes", "nothing-like-this", NULL);
	g_assert_cmpint(status, ==, 3);
	RESET();

	/* watched, by episode number */
	status = run_cli(f, NULL, &out, &err, "media", "watched", "Lantern Run", "--episode", "S01E03", NULL);
	g_assert_cmpint(status, ==, 0);
	g_assert_cmpuint(count_requests("POST /jf1/UserPlayedItems/e3", NULL), ==, 1);
	RESET();
	status = run_cli(f, NULL, &out, &err, "media", "watched", "Lantern Run", "--episode", "S09E09", NULL);
	g_assert_cmpint(status, ==, 3);
	RESET();

	/* play: the player (here `true`) runs; --dry-run shows what it plays
	 * without asking the server */
	status = run_cli(f, NULL, &out, &err, "launch", "Signal Garden", "--dry-run", NULL);
	g_assert_cmpint(status, ==, 0);
	g_assert_nonnull(strstr(out, "librelaunch-media:"));
	g_assert_nonnull(strstr(out, ":m1"));
	RESET();
	status = run_cli(f, NULL, &out, &err, "media", "play", "Lantern Run", "--episode", "S01E02", "--from-start", NULL);
	g_assert_cmpint(status, ==, 0);
	g_assert_nonnull(strstr(err, "playing Lantern Run"));
	RESET();

	/* libraries: each server's, and one switched out of All items */
	status = run_cli(f, NULL, &out, &err, "media", "libraries", "Living room", NULL);
	g_assert_cmpint(status, ==, 0);
	g_assert_nonnull(strstr(out, "Living room\tv-movies\tFilms\tmovies\t1 items\tin All items\n"));
	g_assert_nonnull(strstr(out, "Living room\tv-music\tMusic\tmusic\t1 items\tin All items\n"));
	g_assert_null(strstr(out, "Collections"));
	RESET();
	status = run_cli(f, NULL, &out, &err, "media", "library", "hide", "Living room", "music", NULL);
	g_assert_cmpint(status, ==, 0);
	g_assert_cmpstr(out, ==, "music left All items\n");
	RESET();
	status = run_cli(f, NULL, &out, &err, "media", "libraries", "--format", "json", NULL);
	g_assert_cmpint(status, ==, 0);
	g_assert_nonnull(strstr(out, "\"name\" : \"Music\""));
	g_assert_nonnull(strstr(out, "\"in_all_items\" : false"));
	RESET();
	status = run_cli(f, NULL, &out, &err, "media", "library", "hide", "Living room", "Podcasts", NULL);
	g_assert_cmpint(status, ==, 3);
	RESET();
	status = run_cli(f, NULL, &out, &err, "media", "libraries", "Attic", NULL);
	g_assert_cmpint(status, ==, 3);
	RESET();
	status = run_cli(f, NULL, &out, &err, "media", "library", "hide", NULL);
	g_assert_cmpint(status, ==, 2);
	RESET();
	status = run_cli(f, NULL, &out, &err, "media", "library", "show", "Living room", "Music", NULL);
	g_assert_cmpint(status, ==, 0);
	RESET();

	/* a server goes only when asked twice */
	status = run_cli(f, NULL, &out, &err, "media", "server", "remove", "Living room", NULL);
	g_assert_cmpint(status, ==, 2);
	RESET();
	status = run_cli(f, NULL, &out, &err, "media", "server", "remove", "Living room", "--yes", NULL);
	g_assert_cmpint(status, ==, 0);
	g_assert_nonnull(strstr(out, "removed Living room and 3 items"));
	RESET();
	status = run_cli(f, NULL, &out, &err, "media", "server", "test", "Living room", NULL);
	g_assert_cmpint(status, ==, 3);
	RESET();
#undef RESET
}

/* the terminal UI with @keys on stdin; returns its last frame */
static gchar *
run_tui(
	CliFixture  *f,
	const gchar *keys
){
	g_autoptr(GSubprocessLauncher) launcher = NULL;
	g_autoptr(GSubprocess) process = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(GBytes) input = g_bytes_new(keys, strlen(keys));
	g_autoptr(GBytes) err = NULL;
	g_autofree gchar *snapshot = g_build_filename(f->dir, "frame.txt", NULL);
	g_autofree gchar *socket = g_build_filename(f->dir, "no-instance.sock", NULL);
	gchar *frame = NULL;

	launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE);
	g_subprocess_launcher_setenv(launcher, "LAUNCH_TUI_SNAPSHOT", snapshot, TRUE);
	g_subprocess_launcher_setenv(launcher, "LAUNCH_TUI_SIZE", "120x48", TRUE);
	g_subprocess_launcher_setenv(launcher, "LAUNCH_CONTROL_SOCKET", socket, TRUE);
	process = g_subprocess_launcher_spawn(launcher, &error, g_getenv("LAUNCH_TEST_BIN"), "--no-c-config", "--config",
	                                      f->config, "--frontend", "tui", NULL);
	g_assert_no_error(error);
	g_assert_true(g_subprocess_communicate(process, input, NULL, NULL, &err, &error));
	g_assert_no_error(error);
	g_assert_true(g_subprocess_get_successful(process));
	/* a GLib critical or warning is a bug */
	g_assert_cmpuint(g_bytes_get_size(err), ==, 0);
	g_assert_true(g_file_get_contents(snapshot, &frame, NULL, NULL));
	return frame;
}

static void
test_tui(
	CliFixture    *f,
	gconstpointer  data
){
	g_autofree gchar *jf1 = g_strdup_printf("%s/jf1", fake.base);
	g_autofree gchar *frame = NULL;
	gchar *out = NULL;
	gchar *err = NULL;

	(void)data;
	g_assert_cmpint(run_cli(f, "secret\n", &out, &err, "media", "server", "add", "jellyfin", jf1, "--user", "zach",
	                        "--password-stdin", "--name", "Living room", NULL), ==, 0);
	g_free(out);
	g_free(err);

	/* g w: continue watching, newest first; the detail says what plays */
	frame = run_tui(f, "gw");
	g_assert_nonnull(strstr(frame, "Continue watching"));
	g_assert_nonnull(strstr(frame, "Lantern Run"));
	g_assert_nonnull(strstr(frame, "Signal Garden"));
	g_assert_true(strstr(frame, "▸") != NULL && strstr(strstr(frame, "▸"), "Lantern Run") != NULL);
	g_assert_nonnull(strstr(frame, "next: Lantern Run · S01E02 · The Long Haul at 0:30"));
	g_clear_pointer(&frame, g_free);

	/* the expanded page of a show: seasons and episodes, watched marks */
	frame = run_tui(f, "/Lantern Run\ro");
	g_assert_nonnull(strstr(frame, "Episodes"));
	g_assert_nonnull(strstr(frame, "Season 1"));
	g_assert_nonnull(strstr(frame, "✓  1. Departure"));
	g_assert_nonnull(strstr(frame, "◐  2. The Long Haul  0:30 / 43:20"));
	g_assert_nonnull(strstr(frame, "3. Salvage"));
	g_assert_null(strstr(frame, "Save games"));
	g_clear_pointer(&frame, g_free);

	/* the compact detail of a movie: its server, where it was left */
	frame = run_tui(f, "/Signal Garden\r");
	g_assert_nonnull(strstr(frame, "Living room · 1:00 / 2:00:00 · in progress"));
	g_clear_pointer(&frame, g_free);

	/* a library switched out of All items: gone from the library view,
	 * still in its own view (g c, then its name) */
	g_assert_cmpint(run_cli(f, NULL, &out, &err, "media", "library", "hide", "Living room", "Music", NULL), ==, 0);
	g_free(out);
	g_free(err);
	frame = run_tui(f, "");
	g_assert_nonnull(strstr(frame, "Signal Garden"));
	g_assert_null(strstr(frame, "Blue Hours"));
	g_clear_pointer(&frame, g_free);
	frame = run_tui(f, "gcLiving room / Music\r");
	g_assert_nonnull(strstr(frame, "Living room / Music"));
	g_assert_nonnull(strstr(frame, "Blue Hours"));
	g_assert_null(strstr(frame, "Signal Garden"));
}

/* -- the control socket ------------------------------------------------------------- */

typedef struct
{
	gchar     *dir;
	LaunchApp *app;
	GMainLoop *loop;
} CtlFixture;

static void
ctl_setup(
	CtlFixture    *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *db = NULL;
	LaunchConfig *config;

	(void)data;
	fakes_reset();
	f->dir = launch_test_tmpdir();
	db = g_build_filename(f->dir, "library.db", NULL);
	config = launch_config_new();
	g_assert_true(launch_config_set_string(config, "library.database", db, &error));
	g_assert_true(launch_config_set_boolean(config, "launch.systemd_scope", FALSE, &error));
	g_assert_true(launch_config_set_string(config, "media.player", "true", &error));
	f->app = launch_app_new(config);
	g_object_unref(config);
	g_assert_true(launch_app_startup(f->app, &error));
	g_assert_no_error(error);
	launch_service_set_uses_scopes(launch_app_get_service(f->app), FALSE);
	g_assert_true(launch_app_start_control(f->app, &error));
	g_assert_no_error(error);
	f->loop = g_main_loop_new(NULL, FALSE);
}

static void
ctl_teardown(
	CtlFixture    *f,
	gconstpointer  data
){
	guint i;

	(void)data;
	for (i = 0; i < 40; i++)
	{
		while (g_main_context_iteration(NULL, FALSE))
			;
		g_usleep(10000);
	}
	g_clear_object(&f->app);
	g_main_loop_unref(f->loop);
	launch_test_rmdir(f->dir);
	g_free(f->dir);
}

static gboolean
quit_loop(
	gpointer user_data
){
	g_main_loop_quit(user_data);
	return G_SOURCE_REMOVE;
}

/* a call with parameters as JSON text */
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

/* the answer as JSON text, for substring checks */
static gchar *
call_text(
	LaunchControlClient *client,
	const gchar         *method,
	const gchar         *params_json
){
	g_autoptr(GError) error = NULL;
	g_autoptr(JsonNode) answer = call(client, method, params_json, &error);

	g_assert_no_error(error);
	g_assert_nonnull(answer);
	return json_to_string(answer, FALSE);
}

static gpointer
ctl_client(
	gpointer user_data
){
	CtlFixture *f = user_data;
	g_autoptr(LaunchControlClient) client = NULL;
	g_autoptr(LaunchControlClient) watcher = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(JsonNode) failed = NULL;
	static const gchar * const topics[] = { "media", NULL };
	g_autofree gchar *params = NULL;
	g_autofree gchar *text = NULL;
	g_autofree gchar *login = NULL;
	gboolean saw_synced = FALSE;
	guint polls;

	client = launch_control_client_connect(NULL, &error);
	g_assert_no_error(error);
	watcher = launch_control_client_connect(NULL, &error);
	g_assert_true(launch_control_client_subscribe(watcher, topics, &error));

	text = call_text(client, "media.backends", NULL);
	g_assert_nonnull(strstr(text, "\"id\":\"jellyfin\""));
	g_assert_nonnull(strstr(text, "\"quick-connect\""));
	g_clear_pointer(&text, g_free);

	/* a password sign-in; the server is synced in the background */
	params = g_strdup_printf("{\"backend\":\"jellyfin\",\"url\":\"%s/jf1\",\"name\":\"Living room\","
	                         "\"method\":\"password\",\"user\":\"zach\",\"secret\":\"secret\"}", fake.base);
	text = call_text(client, "media.server_add", params);
	g_assert_nonnull(strstr(text, "\"name\":\"Living room\""));
	g_assert_null(strstr(text, JF_TOKEN));
	g_clear_pointer(&text, g_free);
	g_clear_pointer(&params, g_free);
	/* the sync's event */
	while (!saw_synced)
	{
		g_autoptr(JsonObject) event = launch_control_client_next_event(watcher, &error);

		g_assert_no_error(error);
		saw_synced = g_strcmp0(json_object_get_string_member_with_default(event, "type", ""), "synced") == 0;
	}

	/* its libraries, and one switched out of All items (with its event) */
	text = call_text(client, "media.libraries", "{\"server\":\"Living room\"}");
	g_assert_nonnull(strstr(text, "\"name\":\"Music\""));
	g_assert_nonnull(strstr(text, "\"kind\":\"music\""));
	g_clear_pointer(&text, g_free);
	text = call_text(client, "media.library_update",
	                 "{\"server\":\"Living room\",\"library\":\"Music\",\"in_all_items\":false}");
	g_assert_nonnull(strstr(text, "\"in_all_items\":false"));
	g_clear_pointer(&text, g_free);
	{
		gboolean saw_libraries = FALSE;

		while (!saw_libraries)
		{
			g_autoptr(JsonObject) event = launch_control_client_next_event(watcher, &error);

			g_assert_no_error(error);
			saw_libraries = g_strcmp0(json_object_get_string_member_with_default(event, "type", ""),
			                          "libraries-changed") == 0;
		}
	}
	failed = call(client, "media.library_update", "{\"server\":\"Living room\",\"library\":\"Music\"}", &error);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
	g_clear_error(&error);
	failed = call(client, "media.library_update",
	              "{\"server\":\"Living room\",\"library\":\"Podcasts\",\"in_all_items\":true}", &error);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND);
	g_clear_error(&error);
	failed = call(client, "media.libraries", "{\"server\":\"Attic\"}", &error);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND);
	g_clear_error(&error);

	/* wrong password: an auth error */
	params = g_strdup_printf("{\"backend\":\"jellyfin\",\"url\":\"%s/jf1\",\"method\":\"password\",\"user\":\"zach\","
	                         "\"secret\":\"nope\"}", fake.base);
	failed = call(client, "media.server_add", params, &error);
	g_assert_null(failed);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_AUTH);
	g_clear_error(&error);
	g_clear_pointer(&params, g_free);

	/* Quick Connect over the socket: begin, poll until added */
	g_mutex_lock(&fakes.lock);
	fakes.quick_polls = 1;
	g_mutex_unlock(&fakes.lock);
	params = g_strdup_printf("{\"backend\":\"jellyfin\",\"url\":\"%s/jf2\",\"method\":\"quick-connect\","
	                         "\"sync\":false}", fake.base);
	{
		g_autoptr(JsonNode) begun = call(client, "media.login_begin", params, &error);

		g_assert_no_error(error);
		g_assert_cmpstr(json_object_get_string_member(json_node_get_object(begun), "code"), ==, "424242");
		login = g_strdup(json_object_get_string_member(json_node_get_object(begun), "login"));
	}
	g_clear_pointer(&params, g_free);
	params = g_strdup_printf("{\"login\":\"%s\"}", login);
	for (polls = 0; polls < 5; polls++)
	{
		g_autoptr(JsonNode) state = call(client, "media.login_poll", params, &error);
		const gchar *status;

		g_assert_no_error(error);
		status = json_object_get_string_member_with_default(json_node_get_object(state), "status", "");
		if (g_strcmp0(status, "pending") != 0)
		{
			g_assert_cmpstr(json_object_get_string_member(json_node_get_object(state), "name"), ==, "Home jf2");
			break;
		}
	}
	g_assert_cmpuint(polls, ==, 1);
	/* the sign-in is over */
	failed = call(client, "media.login_poll", params, &error);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND);
	g_clear_error(&error);
	g_clear_pointer(&params, g_free);
	g_clear_pointer(&login, g_free);

	/* plex.tv: begin, poll (choose), choose */
	{
		g_autoptr(JsonNode) begun = call(client, "media.login_begin", "{\"backend\":\"plex\",\"method\":\"pin\","
		                                 "\"sync\":false}", &error);
		g_autoptr(JsonNode) state = NULL;
		g_autoptr(JsonNode) added = NULL;

		g_assert_no_error(error);
		g_assert_true(g_str_has_prefix(json_object_get_string_member(json_node_get_object(begun), "link"),
		                               "https://app.plex.tv/auth#?clientID="));
		login = g_strdup(json_object_get_string_member(json_node_get_object(begun), "login"));
		params = g_strdup_printf("{\"login\":\"%s\"}", login);
		state = call(client, "media.login_poll", params, &error);
		g_assert_no_error(error);
		g_assert_cmpstr(json_object_get_string_member(json_node_get_object(state), "status"), ==, "choose");
		text = json_to_string(state, FALSE);
		g_assert_nonnull(strstr(text, "\"name\":\"Plex Den\""));
		g_assert_null(strstr(text, PLEX_TOKEN));
		g_clear_pointer(&text, g_free);
		g_clear_pointer(&params, g_free);
		params = g_strdup_printf("{\"login\":\"%s\",\"server\":\"Plex Den\"}", login);
		added = call(client, "media.login_choose", params, &error);
		g_assert_no_error(error);
		g_assert_true(g_str_has_suffix(json_object_get_string_member(json_node_get_object(added), "url"), "/plex1"));
		g_clear_pointer(&params, g_free);
	}

	text = call_text(client, "media.servers", NULL);
	g_assert_nonnull(strstr(text, "Living room"));
	g_assert_nonnull(strstr(text, "Home jf2"));
	g_assert_nonnull(strstr(text, "Plex Den"));
	g_clear_pointer(&text, g_free);

	text = call_text(client, "media.sync", "{\"server\":\"Plex Den\",\"full\":true}");
	g_assert_cmpstr(text, ==, "{\"added\":2,\"updated\":0,\"removed\":0}");
	g_clear_pointer(&text, g_free);
	text = call_text(client, "media.server_test", "{\"server\":\"Plex Den\"}");
	g_assert_cmpstr(text, ==, "\"Plex 1.41.3 on Plex Den\"");
	g_clear_pointer(&text, g_free);

	text = call_text(client, "media.continue", "{\"refresh\":true}");
	g_assert_nonnull(strstr(text, "\"ref\":\"pe2\""));
	g_assert_nonnull(strstr(text, "\"ref\":\"m1\""));
	g_clear_pointer(&text, g_free);
	text = call_text(client, "media.children", "{\"item\":\"Lantern Run\"}");
	g_assert_nonnull(strstr(text, "\"kind\":\"season\""));
	g_clear_pointer(&text, g_free);
	text = call_text(client, "media.children", "{\"item\":\"Lantern Run\",\"ref\":\"s1s1\"}");
	g_assert_nonnull(strstr(text, "\"title\":\"Salvage\""));
	g_clear_pointer(&text, g_free);

	text = call_text(client, "media.set_played", "{\"item\":\"Lantern Run\",\"entry\":\"e1\",\"played\":false}");
	g_assert_cmpstr(text, ==, "true");
	g_assert_cmpuint(count_requests("DELETE /jf1/UserPlayedItems/e1", NULL), ==, 1);
	g_clear_pointer(&text, g_free);

	text = call_text(client, "media.play", "{\"item\":\"Signal Garden\",\"start\":0}");
	g_assert_nonnull(strstr(text, "\"title\":\"Signal Garden\""));
	g_clear_pointer(&text, g_free);

	text = call_text(client, "media.server_update", "{\"server\":\"Home jf2\",\"enabled\":false,\"name\":\"Parents\"}");
	g_assert_nonnull(strstr(text, "\"enabled\":false"));
	g_assert_nonnull(strstr(text, "\"name\":\"Parents\""));
	g_clear_pointer(&text, g_free);
	failed = call(client, "media.server_update", "{\"server\":\"Parents\",\"url\":\"ftp://x\"}", &error);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
	g_clear_error(&error);

	text = call_text(client, "media.server_remove", "{\"server\":\"Living room\"}");
	g_assert_nonnull(strstr(text, "\"removed_items\":3"));
	g_clear_pointer(&text, g_free);
	failed = call(client, "media.server_remove", "{\"server\":\"Living room\"}", &error);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND);
	g_clear_error(&error);

	g_idle_add(quit_loop, f->loop);
	return NULL;
}

static void
test_control(
	CtlFixture    *f,
	gconstpointer  data
){
	GThread *thread;

	(void)data;
	thread = g_thread_new("client", ctl_client, f);
	g_main_loop_run(f->loop);
	g_thread_join(thread);
}

int
main(
	int    argc,
	char **argv
){
	g_autofree gchar *socket = NULL;
	gint status;

	g_setenv("GIO_USE_PROXY_RESOLVER", "dummy", TRUE);
	/* one control socket for the run, set before any thread */
	socket = g_build_filename(g_get_user_runtime_dir(), "media-clients.sock", NULL);
	g_setenv("LAUNCH_CONTROL_SOCKET", socket, TRUE);
	g_test_init(&argc, &argv, NULL);
	fakes_start();
	g_test_add("/media-clients/cli", CliFixture, NULL, cli_setup, test_cli, cli_teardown);
	g_test_add("/media-clients/tui", CliFixture, NULL, cli_setup, test_tui, cli_teardown);
	g_test_add("/media-clients/control", CtlFixture, NULL, ctl_setup, test_control, ctl_teardown);
	status = g_test_run();
	fakes_stop();
	return status;
}
