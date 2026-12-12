/* launch-daemon-frontend.c - librelaunch --daemon: the headless service
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Becomes the primary instance (owns the control socket and tracks every
 * session launched through it), optionally scans on start, and runs until
 * SIGINT/SIGTERM or the `instance.quit` method.  It never draws a window:
 * `ui.show` starts a separate GTK process, which attaches to this daemon.
 * See docs/clients/daemon.org.
 */

#include <glib-unix.h>

#include "clients.h"

#define LAUNCH_TYPE_DAEMON_FRONTEND (launch_daemon_frontend_get_type ())
G_DECLARE_FINAL_TYPE(LaunchDaemonFrontend, launch_daemon_frontend, LAUNCH, DAEMON_FRONTEND, LaunchFrontend)

struct _LaunchDaemonFrontend
{
	LaunchFrontend  parent_instance;
	GMainLoop      *loop;
};

G_DEFINE_FINAL_TYPE(LaunchDaemonFrontend, launch_daemon_frontend, LAUNCH_TYPE_FRONTEND)

static const gchar *
daemon_get_name(
	LaunchFrontend *frontend
){
	(void)frontend;
	return "daemon";
}

static const gchar *
daemon_get_description(
	LaunchFrontend *frontend
){
	(void)frontend;
	return "headless service: the control socket, session tracking, scans";
}

/* only --daemon / --frontend daemon selects it, never a fallback */
static gboolean
daemon_get_explicit_only(
	LaunchFrontend *frontend
){
	(void)frontend;
	return TRUE;
}

static gboolean
on_quit_signal(
	gpointer user_data
){
	LaunchDaemonFrontend *self = user_data;

	g_message("daemon: stopping");
	g_main_loop_quit(self->loop);
	return G_SOURCE_CONTINUE;
}

/* instance.quit: stop the daemon after answering */
static void
method_quit(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	LaunchDaemonFrontend *self = user_data;

	(void)server;
	launch_control_invocation_return_value(inv, json_node_init_boolean(json_node_alloc(), TRUE));
	/* give the answer a moment to reach the caller before the socket closes */
	g_timeout_add_once(100, (GSourceOnceFunc)g_main_loop_quit, self->loop);
}

/*
 * ui.show {spawn}: the daemon has no window.  With spawn (the default) and
 * a display it starts `librelaunch --frontend gtk`, which finds this
 * daemon primary and attaches to it; the GTK process itself calls with
 * spawn false and learns it should run.
 */
static void
method_ui_show(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	JsonObject *result;
	gboolean spawned;

	(void)server;
	(void)user_data;
	spawned = FALSE;
	if (launch_control_invocation_get_bool(inv, "spawn", TRUE) &&
	    (g_getenv("WAYLAND_DISPLAY") != NULL || g_getenv("DISPLAY") != NULL))
	{
		g_autofree gchar *self_exe = g_file_read_link("/proc/self/exe", NULL);
		gchar *argv[4];

		argv[0] = self_exe != NULL ? self_exe : (gchar *)"librelaunch";
		argv[1] = (gchar *)"--frontend";
		argv[2] = (gchar *)"gtk";
		argv[3] = NULL;
		spawned = g_spawn_async(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL,
		                        NULL, NULL, NULL, &error);
		if (!spawned)
			g_warning("daemon: cannot start the GTK client: %s", error->message);
	}
	result = json_object_new();
	json_object_set_boolean_member(result, "shown", FALSE);
	json_object_set_boolean_member(result, "spawned", spawned);
	launch_control_invocation_return_value(inv, json_node_init_object(json_node_alloc(), result));
	json_object_unref(result);
}

static void
on_scanned(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GError) error = NULL;
	guint added = 0;
	guint updated = 0;

	(void)user_data;
	if (!launch_service_scan_finish(LAUNCH_SERVICE(source), result, &added, &updated, &error))
		g_warning("daemon: scan failed: %s", error->message);
	else
		g_message("daemon: scan added %u, updated %u", added, updated);
}

static gint
daemon_run(
	LaunchFrontend  *frontend,
	LaunchApp       *app,
	gint             argc,
	gchar          **argv
){
	LaunchDaemonFrontend *self = LAUNCH_DAEMON_FRONTEND(frontend);
	g_autoptr(GError) error = NULL;
	LaunchControlServer *control;
	LaunchConfig *config;
	guint sigint;
	guint sigterm;

	(void)argc;
	(void)argv;
	config = launch_app_get_config(app);
	if (!config->control.enabled)
	{
		g_printerr("librelaunch: --daemon needs control.enabled (it exists to serve the control socket)\n");
		return 1;
	}
	if (!launch_app_startup(app, &error) || !launch_app_start_control(app, &error))
	{
		g_printerr("librelaunch: %s\n", error->message);
		return g_error_matches(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFLICT) ? 4 : 1;
	}
	control = launch_app_get_control(app);
	g_object_set_data(G_OBJECT(control), "launch-frontend", frontend);
	self->loop = g_main_loop_new(NULL, FALSE);
	launch_control_server_register_method(control, "instance.quit", "Stop this instance", method_quit, self, NULL);
	launch_control_server_register_method(control, "ui.show", "Show a window: {spawn}; the daemon starts a GTK client",
	                                      method_ui_show, NULL, NULL);
	sigint = g_unix_signal_add(SIGINT, on_quit_signal, self);
	sigterm = g_unix_signal_add(SIGTERM, on_quit_signal, self);
	if (config->library.scan_on_start)
		launch_service_scan_async(launch_app_get_service(app), NULL, NULL, on_scanned, NULL);
	g_message("daemon: serving %s", launch_control_server_get_path(control));

	g_main_loop_run(self->loop);

	g_source_remove(sigint);
	g_source_remove(sigterm);
	launch_control_server_unregister_method(control, "instance.quit");
	launch_control_server_stop(control);
	g_clear_pointer(&self->loop, g_main_loop_unref);
	return 0;
}

static void
launch_daemon_frontend_class_init(
	LaunchDaemonFrontendClass *klass
){
	LaunchFrontendClass *frontend_class = LAUNCH_FRONTEND_CLASS(klass);

	frontend_class->get_name = daemon_get_name;
	frontend_class->get_description = daemon_get_description;
	frontend_class->get_explicit_only = daemon_get_explicit_only;
	frontend_class->run = daemon_run;
}

static void
launch_daemon_frontend_init(
	LaunchDaemonFrontend *self
){
	(void)self;
}

/**
 * launch_daemon_frontend_new:
 *
 * Returns: (transfer full): the daemon frontend
 */
LaunchFrontend *
launch_daemon_frontend_new(
	void
){
	return g_object_new(LAUNCH_TYPE_DAEMON_FRONTEND, NULL);
}
