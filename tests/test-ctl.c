/* test-ctl.c - librelaunch --daemon driven by the real librelaunchctl
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * End to end: a daemon in a private HOME, then librelaunchctl's commands,
 * exit statuses, events through `launch --wait`, the CLI handing a launch
 * to the daemon, a second daemon refused, MCP over stdio, and quit.
 */

#include <signal.h>
#include <sys/prctl.h>

#include "launch-test-util.h"

typedef struct
{
	gchar  *dir;
	gchar       *socket;
	gchar      **env;
	GSubprocess *daemon;    /* killed in teardown when a test fails early */
} Fixture;

/* runs @argv (NULL-terminated) with the fixture's environment */
static gint
run(
	Fixture             *f,
	const gchar * const *argv,
	const gchar         *input,
	gchar              **out,
	gchar              **err
){
	g_autoptr(GSubprocessLauncher) launcher = NULL;
	g_autoptr(GSubprocess) process = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *stdout_text = NULL;
	g_autofree gchar *stderr_text = NULL;

	launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE |
	                                     G_SUBPROCESS_FLAGS_STDERR_PIPE);
	g_subprocess_launcher_set_environ(launcher, f->env);
	process = g_subprocess_launcher_spawnv(launcher, argv, &error);
	g_assert_no_error(error);
	g_assert_true(g_subprocess_communicate_utf8(process, input, NULL, &stdout_text, &stderr_text, &error));
	g_assert_no_error(error);
	if (out != NULL)
		*out = g_steal_pointer(&stdout_text);
	if (err != NULL)
		*err = g_steal_pointer(&stderr_text);
	return g_subprocess_get_if_exited(process) ? g_subprocess_get_exit_status(process) : -1;
}

static gint
ctl(
	Fixture      *f,
	gchar       **out,
	const gchar  *first,
	...
){
	g_autoptr(GPtrArray) argv = g_ptr_array_new();
	const gchar *arg;
	va_list ap;

	g_ptr_array_add(argv, (gpointer)g_getenv("LAUNCH_TEST_CTL"));
	va_start(ap, first);
	for (arg = first; arg != NULL; arg = va_arg(ap, const gchar *))
		g_ptr_array_add(argv, (gpointer)arg);
	va_end(ap);
	g_ptr_array_add(argv, NULL);
	return run(f, (const gchar * const *)argv->pdata, NULL, out, NULL);
}

static void
fixture_setup(
	Fixture       *f,
	gconstpointer  data
){
	g_autofree gchar *config_dir = NULL;
	g_autofree gchar *config = NULL;
	g_autofree gchar *runtime = NULL;

	(void)data;
	f->dir = launch_test_tmpdir();
	config_dir = g_build_filename(f->dir, "config", "librelaunch", NULL);
	g_assert_cmpint(g_mkdir_with_parents(config_dir, 0700), ==, 0);
	config = g_build_filename(config_dir, "config.yaml", NULL);
	g_assert_true(g_file_set_contents(config, "library:\n  scan_on_start: false\nlaunch:\n  systemd_scope: false\n",
	                                  -1, NULL));
	runtime = g_build_filename(f->dir, "run", NULL);
	g_assert_cmpint(g_mkdir_with_parents(runtime, 0700), ==, 0);
	f->socket = g_build_filename(runtime, "librelaunch", "control.sock", NULL);
	f->env = g_get_environ();
	f->env = g_environ_setenv(f->env, "HOME", f->dir, TRUE);
	{
		static const gchar * const names[][2] = {
			{ "XDG_CONFIG_HOME", "config" }, { "XDG_DATA_HOME", "data" },
			{ "XDG_STATE_HOME", "state" }, { "XDG_CACHE_HOME", "cache" },
		};
		guint i;

		for (i = 0; i < G_N_ELEMENTS(names); i++)
		{
			g_autofree gchar *path = g_build_filename(f->dir, names[i][1], NULL);

			f->env = g_environ_setenv(f->env, names[i][0], path, TRUE);
		}
	}
	f->env = g_environ_setenv(f->env, "XDG_RUNTIME_DIR", runtime, TRUE);
	f->env = g_environ_unsetenv(f->env, "LAUNCH_CONTROL_SOCKET");
	f->env = g_environ_unsetenv(f->env, "LAUNCH_CONFIG");
}

static void
fixture_teardown(
	Fixture       *f,
	gconstpointer  data
){
	(void)data;
	if (f->daemon != NULL)
	{
		g_subprocess_force_exit(f->daemon);
		g_subprocess_wait(f->daemon, NULL, NULL);
		g_clear_object(&f->daemon);
	}
	launch_test_rmdir(f->dir);
	g_strfreev(f->env);
	g_free(f->socket);
	g_free(f->dir);
}

/* the daemon dies with the test, even when an assertion aborts it */
static void
die_with_parent(
	gpointer user_data
){
	(void)user_data;
	prctl(PR_SET_PDEATHSIG, SIGTERM);
}

/* starts the daemon and waits (up to 10 s) for its socket */
static GSubprocess *
start_daemon(
	Fixture *f
){
	g_autoptr(GSubprocessLauncher) launcher = NULL;
	g_autoptr(GError) error = NULL;
	GSubprocess *daemon;
	gint i;

	launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDERR_SILENCE);
	g_subprocess_launcher_set_environ(launcher, f->env);
	g_subprocess_launcher_set_child_setup(launcher, die_with_parent, NULL, NULL);
	daemon = g_subprocess_launcher_spawn(launcher, &error, g_getenv("LAUNCH_TEST_BIN"), "--no-c-config", "--daemon", NULL);
	g_assert_no_error(error);
	for (i = 0; i < 200 && !g_file_test(f->socket, G_FILE_TEST_EXISTS); i++)
		g_usleep(50000);
	f->daemon = g_object_ref(daemon);
	g_assert_true(g_file_test(f->socket, G_FILE_TEST_EXISTS));
	return daemon;
}

static void
test_ctl_without_instance(
	Fixture       *f,
	gconstpointer  data
){
	g_autofree gchar *help = NULL;
	g_autofree gchar *license = NULL;
	g_autofree gchar *completion = NULL;

	(void)data;
	if (g_getenv("LAUNCH_TEST_CTL") == NULL)
	{
		g_test_skip("LAUNCH_TEST_CTL is not set (run through make tests)");
		return;
	}
	g_assert_cmpint(ctl(f, NULL, "info", NULL), ==, 7);
	g_assert_cmpint(ctl(f, &help, "--help", NULL), ==, 0);
	g_assert_nonnull(strstr(help, "Examples:"));
	g_assert_cmpint(ctl(f, &license, "--license", NULL), ==, 0);
	g_assert_nonnull(strstr(license, "Affero"));
	g_assert_cmpint(ctl(f, &completion, "completion", "bash", NULL), ==, 0);
	g_assert_nonnull(strstr(completion, "complete -F _librelaunchctl librelaunchctl"));
	g_assert_cmpint(ctl(f, NULL, NULL), ==, 2);
}

static void
test_daemon_and_ctl(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GSubprocess) daemon = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *info = NULL;
	g_autofree gchar *list = NULL;
	g_autofree gchar *cli_err = NULL;
	const gchar *bin;
	const gchar *add_true[6];
	const gchar *add_false[6];
	const gchar *cli_launch[4];
	const gchar *second[4];

	(void)data;
	bin = g_getenv("LAUNCH_TEST_BIN");
	if (bin == NULL || g_getenv("LAUNCH_TEST_CTL") == NULL)
	{
		g_test_skip("LAUNCH_TEST_BIN / LAUNCH_TEST_CTL are not set (run through make tests)");
		return;
	}
	daemon = start_daemon(f);

	g_assert_cmpint(ctl(f, &info, "-j", "info", NULL), ==, 0);
	g_assert_nonnull(strstr(info, "\"frontend\":\"daemon\""));

	/* the CLI writes the database directly; the daemon sees it */
	add_true[0] = bin; add_true[1] = "add"; add_true[2] = "/bin/true"; add_true[3] = "--title"; add_true[4] = "Truthy";
	add_true[5] = NULL;
	g_assert_cmpint(run(f, add_true, NULL, NULL, NULL), ==, 0);
	add_false[0] = bin; add_false[1] = "add"; add_false[2] = "/bin/false"; add_false[3] = "--title";
	add_false[4] = "Falsy"; add_false[5] = NULL;
	g_assert_cmpint(run(f, add_false, NULL, NULL, NULL), ==, 0);
	g_assert_cmpint(ctl(f, &list, "list", NULL), ==, 0);
	g_assert_nonnull(strstr(list, "\tTruthy\tpath"));

	/* --wait returns the program's own exit status */
	g_assert_cmpint(ctl(f, NULL, "launch", "Truthy", "--wait", NULL), ==, 0);
	g_assert_cmpint(ctl(f, NULL, "launch", "Falsy", "--wait", NULL), ==, 1);

	/* exit statuses for scripts */
	g_assert_cmpint(ctl(f, NULL, "show", "no such item", NULL), ==, 3);
	g_assert_cmpint(ctl(f, NULL, "call", NULL), ==, 2);
	g_assert_cmpint(ctl(f, NULL, "call", "items.get", NULL), ==, 2);
	g_assert_cmpint(ctl(f, NULL, "config", "set", "plugins.enabled", "true", NULL), ==, 6);
	g_assert_cmpint(ctl(f, NULL, "tag", "Truthy", "demo", NULL), ==, 0);

	/* the CLI hands launches to the running instance */
	cli_launch[0] = bin; cli_launch[1] = "launch"; cli_launch[2] = "Truthy"; cli_launch[3] = NULL;
	g_assert_cmpint(run(f, cli_launch, NULL, NULL, &cli_err), ==, 0);
	g_assert_nonnull(strstr(cli_err, "through the running instance"));

	/* only one primary instance */
	second[0] = bin; second[1] = "--no-c-config"; second[2] = "--daemon"; second[3] = NULL;
	g_assert_cmpint(run(f, second, NULL, NULL, NULL), ==, 4);

	/* MCP, as a real client talks to it: stdin stays open until the
	 * answer to the last request arrived */
	{
		g_autoptr(GSubprocessLauncher) launcher = NULL;
		g_autoptr(GSubprocess) server = NULL;
		g_autoptr(GDataInputStream) in = NULL;
		g_autoptr(GString) seen = g_string_new(NULL);
		const gchar *requests =
			"{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"protocolVersion\":"
			"\"2025-06-18\",\"capabilities\":{},\"clientInfo\":{\"name\":\"test\",\"version\":\"1\"}}}\n"
			"{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}\n"
			"{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/list\"}\n"
			"{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\",\"params\":{\"name\":\"get_item\","
			"\"arguments\":{\"item\":\"Truthy\"}}}\n"
			"{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"tools/call\",\"params\":{\"name\":\"list_media_servers\","
			"\"arguments\":{}}}\n";
		gint lines;

		launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE |
		                                     G_SUBPROCESS_FLAGS_STDERR_SILENCE);
		g_subprocess_launcher_set_environ(launcher, f->env);
		server = g_subprocess_launcher_spawn(launcher, &error, g_getenv("LAUNCH_TEST_CTL"), "mcp", NULL);
		g_assert_no_error(error);
		g_assert_true(g_output_stream_write_all(g_subprocess_get_stdin_pipe(server), requests, strlen(requests),
		                                        NULL, NULL, &error));
		g_assert_true(g_output_stream_flush(g_subprocess_get_stdin_pipe(server), NULL, &error));
		in = g_data_input_stream_new(g_subprocess_get_stdout_pipe(server));
		for (lines = 0; lines < 4; lines++)
		{
			g_autofree gchar *line = g_data_input_stream_read_line(in, NULL, NULL, &error);

			g_assert_no_error(error);
			g_assert_nonnull(line);
			g_string_append(seen, line);
		}
		g_assert_true(g_output_stream_close(g_subprocess_get_stdin_pipe(server), NULL, &error));
		g_assert_true(g_subprocess_wait(server, NULL, &error));
		g_assert_nonnull(strstr(seen->str, "\"serverInfo\""));
		g_assert_nonnull(strstr(seen->str, "\"launch_item\""));
		g_assert_nonnull(strstr(seen->str, "Truthy"));
		/* the media tools are listed and answer (no servers here) */
		g_assert_nonnull(strstr(seen->str, "\"play_media\""));
		g_assert_nonnull(strstr(seen->str, "\"media_continue\""));
		g_assert_nonnull(strstr(seen->str, "\"id\":4"));
		g_assert_null(strstr(seen->str, "\"isError\":true"));
	}

	/* quit stops the daemon cleanly and removes its socket */
	g_assert_cmpint(ctl(f, NULL, "quit", NULL), ==, 0);
	g_assert_true(g_subprocess_wait(daemon, NULL, &error));
	g_assert_no_error(error);
	g_assert_cmpint(g_subprocess_get_exit_status(daemon), ==, 0);
	g_assert_false(g_file_test(f->socket, G_FILE_TEST_EXISTS));
	g_assert_cmpint(ctl(f, NULL, "info", NULL), ==, 7);
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);
	g_test_add("/ctl/without-instance", Fixture, NULL, fixture_setup, test_ctl_without_instance, fixture_teardown);
	g_test_add("/ctl/daemon", Fixture, NULL, fixture_setup, test_daemon_and_ctl, fixture_teardown);
	return g_test_run();
}
