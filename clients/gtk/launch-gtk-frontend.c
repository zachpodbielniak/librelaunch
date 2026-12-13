/* launch-gtk-frontend.c - the GTK frontend and its screenshot hooks
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Screenshots (docs, visual checks) are taken only on a private headless
 * display (`make screenshots` runs xvfb-run):
 *
 *   LAUNCH_SCREENSHOT=/path.png       render the window to a PNG and quit
 *   LAUNCH_SCREENSHOT_PAGE=PAGE       grid, list, detail, profile-editor,
 *                                     couch, lql, saves, minibuffer,
 *                                     whichkey, prefs, media (a show's
 *                                     page), media-servers, continue (the
 *                                     picker window is shot with --picker)
 *   LAUNCH_SCREENSHOT_SIZE=WxH        window size (default 1600x1000)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "clients.h"
#include "launch-gtk-private.h"

#define LAUNCH_TYPE_GTK_FRONTEND (launch_gtk_frontend_get_type ())
G_DECLARE_FINAL_TYPE(LaunchGtkFrontend, launch_gtk_frontend, LAUNCH, GTK_FRONTEND, LaunchFrontend)

struct _LaunchGtkFrontend
{
	LaunchFrontend parent_instance;
};

G_DEFINE_FINAL_TYPE(LaunchGtkFrontend, launch_gtk_frontend, LAUNCH_TYPE_FRONTEND)

static const gchar * const aliases[] = { "gtk4", "gui", NULL };

static const gchar *
gtk_get_name(
	LaunchFrontend *frontend
){
	(void)frontend;
	return "gtk";
}

static const gchar * const *
gtk_get_aliases(
	LaunchFrontend *frontend
){
	(void)frontend;
	return aliases;
}

static const gchar *
gtk_get_description(
	LaunchFrontend *frontend
){
	(void)frontend;
	return "the GTK4/libadwaita client (and the --picker quick launcher)";
}

/* a display to open: Wayland or X11 */
static gboolean
gtk_is_available(
	LaunchFrontend  *frontend,
	GError         **error
){
	(void)frontend;
	if (g_getenv("WAYLAND_DISPLAY") != NULL || g_getenv("DISPLAY") != NULL)
		return TRUE;
	g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_SUPPORTED, "no display (neither WAYLAND_DISPLAY nor DISPLAY)");
	return FALSE;
}

/* -- screenshots -------------------------------------------------------------- */

typedef struct
{
	GtkWindow    *window;
	GdkPaintable *paintable;
	gchar        *path;
	gchar        *page;
} Shot;

static gboolean
shot_render(
	gpointer data
){
	Shot *shot;
	GtkSnapshot *snapshot;
	g_autoptr(GskRenderNode) node = NULL;
	g_autoptr(GdkTexture) texture = NULL;
	GskRenderer *renderer;
	gint w;
	gint h;

	shot = data;
	w = gtk_widget_get_width(GTK_WIDGET(shot->window));
	h = gtk_widget_get_height(GTK_WIDGET(shot->window));
	snapshot = gtk_snapshot_new();
	gdk_paintable_snapshot(shot->paintable, snapshot, w, h);
	node = gtk_snapshot_free_to_node(snapshot);
	renderer = gtk_native_get_renderer(GTK_NATIVE(shot->window));
	if (node != NULL && renderer != NULL)
	{
		texture = gsk_renderer_render_texture(renderer, node, &GRAPHENE_RECT_INIT(0, 0, w, h));
		if (!gdk_texture_save_to_png(texture, shot->path))
			g_printerr("librelaunch: cannot write %s\n", shot->path);
	}
	else
		g_printerr("librelaunch: nothing rendered for the screenshot\n");
	g_application_quit(g_application_get_default());
	g_object_unref(shot->paintable);
	g_free(shot->path);
	g_free(shot->page);
	g_free(shot);
	return G_SOURCE_REMOVE;
}

/* the best rated (then most played) item: it makes the richest page */
static LaunchItem *
richest_item(
	LaunchGtkWindow *window
){
	LaunchLibrary *library = launch_app_get_library(launch_gtk_window_get_app(window));
	LaunchItem *best = NULL;
	guint i;

	for (i = 0; i < g_list_model_get_n_items(G_LIST_MODEL(library)); i++)
	{
		g_autoptr(LaunchItem) item = g_list_model_get_item(G_LIST_MODEL(library), i);

		if (best == NULL || launch_item_get_rating(item) > launch_item_get_rating(best) ||
		    (launch_item_get_rating(item) == launch_item_get_rating(best) &&
		     launch_item_get_playtime(item) > launch_item_get_playtime(best)))
			best = item;
	}
	return best;
}

/* the first item of @kind (by title), or NULL */
static LaunchItem *
first_of_kind(
	LaunchGtkWindow *window,
	LaunchItemKind   kind
){
	LaunchLibrary *library = launch_app_get_library(launch_gtk_window_get_app(window));
	guint i;

	for (i = 0; i < g_list_model_get_n_items(G_LIST_MODEL(library)); i++)
	{
		g_autoptr(LaunchItem) item = g_list_model_get_item(G_LIST_MODEL(library), i);

		if (launch_item_get_kind(item) == kind)
			return item; /* the library keeps it alive */
	}
	return NULL;
}

/*
 * the "toggle-view" page checks the layout button both ways: from the
 * list to the grid (once broken) and back; a wrong result fails the run,
 * and with it `make gui-smoke`
 */
static void
check_toggle_view(
	LaunchGtkWindow *window
){
	LaunchConfig *config = launch_app_get_config(launch_gtk_window_get_app(window));
	static const gchar * const steps[] = { "grid", "list", "grid" };
	guint i;

	launch_config_set_string(config, "ui.view", "list", NULL);
	for (i = 0; i < G_N_ELEMENTS(steps); i++)
	{
		launch_gtk_window_run_command(window, "toggle-view");
		if (g_strcmp0(config->ui.view, steps[i]) != 0 ||
		    g_strcmp0(launch_gtk_window_get_layout(window), steps[i]) != 0)
		{
			g_printerr("toggle-view: step %u shows %s (ui.view %s), not %s\n", i + 1,
			           launch_gtk_window_get_layout(window), config->ui.view, steps[i]);
			exit(1);
		}
	}
}

/*
 * the "item-menu" page opens the selected item's menu (what a right click
 * shows) and fails the run unless it is open with its entries; a popover
 * is its own surface, so the screenshot cannot show it
 */
static void
check_item_menu(
	LaunchGtkWindow *window
){
	g_autofree gchar *labels = NULL;
	static const gchar * const wanted[] = { "Launch\n", "Open its page\n", "Edit…\n", "Remove…\n", NULL };
	guint i;

	launch_gtk_window_select_item(window, richest_item(window));
	launch_gtk_window_run_command(window, "item-menu");
	labels = launch_gtk_window_get_item_menu(window);
	for (i = 0; wanted[i] != NULL; i++)
		if (labels == NULL || strstr(labels, wanted[i]) == NULL)
		{
			g_printerr("item-menu: the menu is %s; \"%.*s\" is missing\n", labels == NULL ? "not open" : "open",
			           (gint)strlen(wanted[i]) - 1, wanted[i]);
			exit(1);
		}
}

/* puts the window into the requested state, then renders a moment later */
static gboolean
shot_prepare(
	gpointer data
){
	Shot *shot;
	LaunchGtkWindow *window;

	shot = data;
	window = LAUNCH_IS_GTK_WINDOW(shot->window) ? LAUNCH_GTK_WINDOW(shot->window) : NULL;
	if (window != NULL)
	{
		if (g_strcmp0(shot->page, "detail") == 0)
			launch_gtk_window_show_detail(window, richest_item(window));
		else if (g_strcmp0(shot->page, "profile-editor") == 0)
		{
			LaunchItem *best = richest_item(window);

			launch_gtk_window_select_item(window, best);
			launch_gtk_window_show_detail(window, best);
			launch_gtk_window_run_command(window, "edit-profile");
		}
		else if (g_strcmp0(shot->page, "welcome") == 0)
			launch_gtk_window_run_command(window, "welcome");
		else if (g_strcmp0(shot->page, "art-picker") == 0)
		{
			launch_gtk_window_select_item(window, richest_item(window));
			launch_gtk_window_run_command(window, "choose-cover");
		}
		else if (g_strcmp0(shot->page, "stats") == 0)
			launch_gtk_window_run_command(window, "show-stats");
		else if (g_strcmp0(shot->page, "health") == 0)
			launch_gtk_window_run_command(window, "show-health");
		else if (g_strcmp0(shot->page, "item-menu") == 0)
			check_item_menu(window);
		else if (g_strcmp0(shot->page, "add-item") == 0)
			launch_gtk_window_run_command(window, "add-item");
		else if (g_strcmp0(shot->page, "edit-item") == 0)
		{
			LaunchItem *best = richest_item(window);

			launch_gtk_window_select_item(window, best);
			launch_gtk_window_show_detail(window, best);
			launch_gtk_window_run_command(window, "edit-item");
		}
		else if (g_strcmp0(shot->page, "saves") == 0)
			launch_gtk_window_run_command(window, "save-backups");
		else if (g_strcmp0(shot->page, "couch") == 0)
			launch_gtk_window_run_command(window, "toggle-couch-mode");
		else if (g_strcmp0(shot->page, "lql") == 0)
			launch_gtk_window_set_search(window, "| filter playtime_h > 0.5 | sort playtime DESC");
		else if (g_strcmp0(shot->page, "list") == 0)
			launch_gtk_window_run_command(window, "toggle-view");
		else if (g_strcmp0(shot->page, "minibuffer") == 0)
		{
			launch_gtk_window_open_minibuffer(window, "find-item");
			launch_gtk_window_feed_keys(window, "a");
		}
		else if (g_strcmp0(shot->page, "whichkey") == 0)
			launch_gtk_window_feed_keys(window, "SPC");
		else if (g_strcmp0(shot->page, "prefs") == 0)
			launch_gtk_window_run_command(window, "preferences");
		else if (g_strcmp0(shot->page, "mx") == 0)
			launch_gtk_window_run_command(window, "execute-command");
		else if (g_strcmp0(shot->page, "media") == 0)
		{
			LaunchItem *show = first_of_kind(window, LAUNCH_ITEM_KIND_SHOW);

			if (show != NULL)
			{
				launch_gtk_window_select_item(window, show);
				launch_gtk_window_show_detail(window, show);
			}
		}
		else if (g_strcmp0(shot->page, "media-servers") == 0)
			launch_gtk_window_run_command(window, "media-servers");
		else if (g_strcmp0(shot->page, "continue") == 0)
			launch_gtk_window_run_command(window, "show-continue");
		else if (g_strcmp0(shot->page, "toggle-view") == 0)
			check_toggle_view(window);
		else if (g_strcmp0(shot->page, "media-libraries") == 0)
		{
			/* a server's library tree, its music kept out of All items */
			LaunchMediaManager *media = launch_app_get_media(launch_gtk_window_get_app(window));

			launch_media_manager_set_library_in_all_items(media, "Living room", "Music", FALSE, NULL);
		}
	}
	g_timeout_add(1200, shot_render, shot);
	return G_SOURCE_REMOVE;
}

/**
 * launch_gtk_screenshot_arm:
 *
 * With $LAUNCH_SCREENSHOT set, sizes @window, creates its paintable now
 * (it must exist before the frame that fills it) and schedules the shot.
 */
void
launch_gtk_screenshot_arm(
	GtkWindow *window
){
	const gchar *path;
	const gchar *size;
	Shot *shot;
	gint w;
	gint h;

	path = g_getenv("LAUNCH_SCREENSHOT");
	if (path == NULL || *path == '\0')
		return;
	w = 1600;
	h = 1000;
	size = g_getenv("LAUNCH_SCREENSHOT_SIZE");
	if (size != NULL)
		sscanf(size, "%dx%d", &w, &h);
	gtk_window_set_default_size(window, w, h);
	shot = g_new0(Shot, 1);
	shot->window = window;
	shot->paintable = gtk_widget_paintable_new(GTK_WIDGET(window));
	shot->path = g_strdup(path);
	shot->page = g_strdup(g_getenv("LAUNCH_SCREENSHOT_PAGE") != NULL ? g_getenv("LAUNCH_SCREENSHOT_PAGE") : "grid");
	g_timeout_add(1500, shot_prepare, shot);
}

/* -- running -------------------------------------------------------------------- */

typedef struct
{
	LaunchApp *app;
	gboolean   picker;
	gboolean   primary;     /* this process serves the control socket */
	gboolean   held;        /* ui.keep_running holds the application */
	gboolean   scanned;     /* the start-up scan ran (library.scan_on_start) */
} RunData;

/* the start-up scan finished: new and changed items arrive through the
 * library's own signals; only a failure is worth a line */
static void
on_start_scanned(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GError) error = NULL;

	(void)user_data;
	if (!launch_service_scan_finish(LAUNCH_SERVICE(source), result, NULL, NULL, &error))
		g_message("start-up scan: %s", error->message);
}

static void
on_activate(
	GApplication *application,
	gpointer      user_data
){
	RunData *data;
	GtkWindow *window;
	GList *windows;

	data = user_data;
	windows = gtk_application_get_windows(GTK_APPLICATION(application));
	if (windows != NULL)
	{
		gtk_window_present(windows->data);
		return;
	}
	launch_gtk_style_init(launch_app_get_config(data->app));
	if (data->picker)
		window = launch_gtk_picker_new(ADW_APPLICATION(application), data->app);
	else
		window = GTK_WINDOW(launch_gtk_window_new(ADW_APPLICATION(application), data->app));
	/* the primary instance may outlive its window (ui.keep_running): the
	 * window hides on close and `librelaunchctl ui show` brings it back */
	if (data->primary && !data->picker && launch_app_get_config(data->app)->ui.keep_running)
	{
		gtk_window_set_hide_on_close(window, TRUE);
		if (!data->held)
		{
			g_application_hold(application);
			data->held = TRUE;
		}
	}
	launch_gtk_screenshot_arm(window);
	gtk_window_present(window);
	/* library.scan_on_start: once, in the primary instance (a second
	 * window or the picker leaves it to the primary; screenshot runs are
	 * never primary), in the background after the window is up */
	if (data->primary && !data->picker && !data->scanned && launch_app_get_config(data->app)->library.scan_on_start)
	{
		data->scanned = TRUE;
		launch_service_scan_async(launch_app_get_service(data->app), NULL, NULL, on_start_scanned, NULL);
	}
}

/*
 * become_primary:
 *
 * Serves the control socket.  When another instance already does, asks it
 * to raise its window: a GTK primary does and this process exits; a
 * --daemon primary has no window, so this process runs attached to it
 * (launches still go to the daemon through the picker and CLI).
 *
 * Returns: TRUE to go on, FALSE when the other instance took over
 */
static gboolean
become_primary(
	RunData *data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchControlClient) client = NULL;
	g_autoptr(JsonObject) params = NULL;
	g_autoptr(JsonNode) result = NULL;

	if (launch_app_start_control(data->app, &error))
	{
		data->primary = launch_app_get_control(data->app) != NULL;
		return TRUE;
	}
	if (!g_error_matches(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFLICT))
	{
		g_warning("gtk: no control socket: %s", error->message);
		return TRUE;
	}
	g_clear_error(&error);
	client = launch_control_client_connect(NULL, &error);
	if (client == NULL)
		return TRUE;
	params = json_object_new();
	json_object_set_boolean_member(params, "spawn", FALSE);
	result = launch_control_client_call(client, "ui.show", params, &error);
	if (result != NULL && JSON_NODE_HOLDS_OBJECT(result) &&
	    json_object_get_boolean_member_with_default(json_node_get_object(result), "shown", FALSE))
		return FALSE;
	g_message("gtk: attached to the running instance");
	return TRUE;
}

static gint
gtk_run(
	LaunchFrontend  *frontend,
	LaunchApp       *app,
	gint             argc,
	gchar          **argv
){
	g_autoptr(AdwApplication) application = NULL;
	g_autoptr(GError) error = NULL;
	RunData data;
	gchar *gapp_argv[2];
	gint i;

	if (!launch_app_startup(app, &error))
	{
		g_printerr("librelaunch: %s\n", error->message);
		return 1;
	}
	data.app = app;
	data.picker = FALSE;
	data.primary = FALSE;
	data.held = FALSE;
	for (i = 1; i < argc; i++)
	{
		if (g_strcmp0(argv[i], "--picker") == 0)
			data.picker = TRUE;
	}

	/* the control socket decides uniqueness, not D-Bus: a second
	 * `librelaunch` raises the first window (see docs/architecture/
	 * process-model.org); the picker is a short-lived helper and never
	 * primary.  Screenshot runs stay out of it. */
	if (!data.picker && g_getenv("LAUNCH_SCREENSHOT") == NULL && !become_primary(&data))
		return 0;
	application = adw_application_new(data.picker ? "org.librelaunch.Picker" : "org.librelaunch.Launcher",
	                                  G_APPLICATION_NON_UNIQUE);
	g_signal_connect(application, "activate", G_CALLBACK(on_activate), &data);
	if (data.primary)
	{
		g_object_set_data(G_OBJECT(launch_app_get_control(app)), "launch-frontend", frontend);
		launch_gtk_control_register(GTK_APPLICATION(application), launch_app_get_control(app));
	}
	gapp_argv[0] = argv[0];
	gapp_argv[1] = NULL;
	return g_application_run(G_APPLICATION(application), 1, gapp_argv);
}

static void
launch_gtk_frontend_class_init(
	LaunchGtkFrontendClass *klass
){
	LaunchFrontendClass *frontend_class;

	frontend_class = LAUNCH_FRONTEND_CLASS(klass);
	frontend_class->get_name = gtk_get_name;
	frontend_class->get_aliases = gtk_get_aliases;
	frontend_class->get_description = gtk_get_description;
	frontend_class->is_available = gtk_is_available;
	frontend_class->run = gtk_run;
}

static void
launch_gtk_frontend_init(
	LaunchGtkFrontend *self
){
	(void)self;
}

LaunchFrontend *
launch_gtk_frontend_new(
	void
){
	return g_object_new(LAUNCH_TYPE_GTK_FRONTEND, NULL);
}
