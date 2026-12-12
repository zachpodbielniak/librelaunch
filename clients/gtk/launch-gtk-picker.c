/* launch-gtk-picker.c - the quick-launch window (`librelaunch --picker`)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A small undecorated window: type, move with arrows or C-n/C-p, RET
 * launches, ESC closes.  After a launch the window goes away but the
 * process stays until the session ends, so its playtime is recorded.
 * Bind it to a key in your compositor.
 */

#include "launch-gtk-private.h"

typedef struct
{
	GtkWindow          *window;
	LaunchApp          *app;
	LaunchLibrary      *library;
	LaunchService      *service;
	GtkSearchEntry     *entry;
	GtkListView        *list;
	GtkSingleSelection *selection;
	GtkCustomFilter    *filter;
	gboolean            held;
} Picker;

static void
picker_free(
	gpointer data
){
	Picker *picker;

	picker = data;
	g_clear_object(&picker->selection);
	g_clear_object(&picker->filter);
	g_clear_object(&picker->app);
	g_free(picker);
}

static gboolean
picker_filter(
	gpointer object,
	gpointer user_data
){
	Picker *picker;
	LaunchItem *item;
	g_autofree gchar *tags = NULL;
	g_autofree gchar *haystack = NULL;

	picker = user_data;
	item = object;
	if (launch_item_get_hidden(item))
		return FALSE;
	tags = g_strjoinv(" ", (gchar **)launch_item_get_tags(item));
	haystack = g_strdup_printf("%s %s %s", launch_item_get_title(item), tags, launch_item_get_provider(item));
	return launch_fuzzy_match(gtk_editable_get_text(GTK_EDITABLE(picker->entry)), haystack);
}

/* most recently played first, then by title */
static gint
picker_sort(
	gconstpointer a,
	gconstpointer b,
	gpointer      user_data
){
	gint64 x;
	gint64 y;

	(void)user_data;
	x = launch_item_get_last_played((LaunchItem *)a);
	y = launch_item_get_last_played((LaunchItem *)b);
	if (x != y)
		return x < y ? 1 : -1;
	return g_utf8_collate(launch_item_get_sort_title((LaunchItem *)a), launch_item_get_sort_title((LaunchItem *)b));
}

static void
row_setup(
	GtkSignalListItemFactory *factory,
	GtkListItem              *list_item,
	gpointer                  user_data
){
	Picker *picker;
	GtkWidget *row;
	GtkWidget *cover;
	GtkWidget *texts;
	GtkWidget *title;
	GtkWidget *detail;

	(void)factory;
	picker = user_data;
	row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	gtk_widget_add_css_class(row, "launch-picker-row");
	cover = launch_gtk_cover_new(picker->library, FALSE);
	launch_gtk_cover_set_size(LAUNCH_GTK_COVER(cover), 32, 48);
	texts = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_set_valign(texts, GTK_ALIGN_CENTER);
	title = gtk_label_new(NULL);
	gtk_widget_add_css_class(title, "launch-card-title");
	gtk_widget_set_margin_top(title, 0);
	gtk_label_set_xalign(GTK_LABEL(title), 0.0f);
	detail = gtk_label_new(NULL);
	gtk_widget_add_css_class(detail, "launch-card-subtitle");
	gtk_label_set_xalign(GTK_LABEL(detail), 0.0f);
	gtk_box_append(GTK_BOX(texts), title);
	gtk_box_append(GTK_BOX(texts), detail);
	gtk_box_append(GTK_BOX(row), cover);
	gtk_box_append(GTK_BOX(row), texts);
	g_object_set_data(G_OBJECT(row), "cover", cover);
	g_object_set_data(G_OBJECT(row), "title", title);
	g_object_set_data(G_OBJECT(row), "detail", detail);
	gtk_list_item_set_child(list_item, row);
}

static void
row_bind(
	GtkSignalListItemFactory *factory,
	GtkListItem              *list_item,
	gpointer                  user_data
){
	GtkWidget *row;
	LaunchItem *item;
	g_autofree gchar *tags = NULL;
	g_autofree gchar *detail = NULL;

	(void)factory;
	(void)user_data;
	row = gtk_list_item_get_child(list_item);
	item = gtk_list_item_get_item(list_item);
	launch_gtk_cover_set_item(g_object_get_data(G_OBJECT(row), "cover"), item);
	gtk_label_set_text(g_object_get_data(G_OBJECT(row), "title"), launch_item_get_title(item));
	tags = g_strjoinv(" #", (gchar **)launch_item_get_tags(item));
	detail = g_strdup_printf("%s%s%s", launch_item_get_provider(item), *tags != '\0' ? "  #" : "", tags);
	gtk_label_set_text(g_object_get_data(G_OBJECT(row), "detail"), detail);
}

/* the game ended: now the picker process may go */
static void
on_session_ended(
	LaunchService *service,
	LaunchSession *session,
	gpointer       user_data
){
	Picker *picker;

	(void)service;
	(void)session;
	picker = user_data;
	if (picker->held)
	{
		picker->held = FALSE;
		g_application_release(g_application_get_default());
	}
}

static void
launch_selected(
	Picker *picker
){
	g_autoptr(GError) error = NULL;
	LaunchItem *item;

	item = gtk_single_selection_get_selected_item(picker->selection);
	if (item == NULL)
		return;
	/* a running instance tracks sessions: hand the launch over and go */
	if (launch_control_forward_launch(launch_item_get_id(item), NULL, FALSE, NULL, NULL, &error))
	{
		gtk_window_close(picker->window);
		return;
	}
	if (!g_error_matches(error, LAUNCH_ERROR, LAUNCH_ERROR_NO_INSTANCE))
		g_warning("picker: the running instance refused the launch: %s", error->message);
	g_clear_error(&error);
	if (launch_service_launch(picker->service, item, NULL, &error) == NULL)
	{
		g_printerr("librelaunch: %s\n", error->message);
		return;
	}
	/* stay (windowless) until the session ends, then exit */
	g_application_hold(g_application_get_default());
	picker->held = TRUE;
	g_signal_connect(picker->service, "session-ended", G_CALLBACK(on_session_ended), picker);
	gtk_widget_set_visible(GTK_WIDGET(picker->window), FALSE);
}

static void
move(
	Picker *picker,
	gint    delta
){
	guint n;
	gint current;

	n = g_list_model_get_n_items(G_LIST_MODEL(picker->selection));
	if (n == 0)
		return;
	current = (gint)gtk_single_selection_get_selected(picker->selection);
	current = CLAMP(current + delta, 0, (gint)n - 1);
	gtk_single_selection_set_selected(picker->selection, (guint)current);
	gtk_list_view_scroll_to(picker->list, (guint)current, GTK_LIST_SCROLL_NONE, NULL);
}

static gboolean
on_key(
	GtkEventControllerKey *controller,
	guint                  keyval,
	guint                  keycode,
	GdkModifierType        state,
	gpointer               user_data
){
	Picker *picker;
	gboolean ctrl;

	(void)controller;
	(void)keycode;
	picker = user_data;
	ctrl = (state & GDK_CONTROL_MASK) != 0;
	if (keyval == GDK_KEY_Escape || (ctrl && keyval == GDK_KEY_g))
	{
		gtk_window_close(picker->window);
		return TRUE;
	}
	if (keyval == GDK_KEY_Down || (ctrl && (keyval == GDK_KEY_n || keyval == GDK_KEY_j)))
	{
		move(picker, 1);
		return TRUE;
	}
	if (keyval == GDK_KEY_Up || (ctrl && (keyval == GDK_KEY_p || keyval == GDK_KEY_k)))
	{
		move(picker, -1);
		return TRUE;
	}
	if (keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter)
	{
		launch_selected(picker);
		return TRUE;
	}
	return FALSE;
}

static void
on_changed(
	GtkSearchEntry *entry,
	gpointer        user_data
){
	Picker *picker;

	(void)entry;
	picker = user_data;
	gtk_filter_changed(GTK_FILTER(picker->filter), GTK_FILTER_CHANGE_DIFFERENT);
	if (g_list_model_get_n_items(G_LIST_MODEL(picker->selection)) > 0)
		gtk_single_selection_set_selected(picker->selection, 0);
}

static void
on_activate_row(
	GtkListView *view,
	guint        position,
	gpointer     user_data
){
	Picker *picker;

	(void)view;
	picker = user_data;
	gtk_single_selection_set_selected(picker->selection, position);
	launch_selected(picker);
}

static gboolean
on_float(
	gpointer user_data
){
	Picker *picker = user_data;
	LaunchConfig *config = launch_app_get_config(picker->app);
	g_autoptr(GError) error = NULL;

	if (!launch_gowl_float_own_windows(config, config->ui.picker_width, 520, &error))
		g_debug("picker: %s", error->message);
	return G_SOURCE_REMOVE;
}

/* the window is mapped: gowl knows it now */
static void
on_mapped(
	GtkWidget *widget,
	gpointer   user_data
){
	(void)widget;
	g_timeout_add(50, on_float, user_data);
}

GtkWindow *
launch_gtk_picker_new(
	AdwApplication *application,
	LaunchApp      *app
){
	Picker *picker;
	GtkWidget *box;
	GtkWidget *scroller;
	GtkListItemFactory *factory;
	GtkFilterListModel *filtered;
	GtkSortListModel *sorted;
	GtkEventController *keys;
	LaunchConfig *config;

	picker = g_new0(Picker, 1);
	picker->app = g_object_ref(app);
	picker->library = launch_app_get_library(app);
	picker->service = launch_app_get_service(app);
	config = launch_app_get_config(app);

	picker->window = GTK_WINDOW(adw_application_window_new(GTK_APPLICATION(application)));
	gtk_window_set_title(picker->window, "librelaunch");
	gtk_window_set_default_size(picker->window, config->ui.picker_width, 520);
	gtk_window_set_decorated(picker->window, FALSE);
	gtk_widget_add_css_class(GTK_WIDGET(picker->window), "launch-picker");
	g_object_set_data_full(G_OBJECT(picker->window), "picker", picker, picker_free);

	picker->entry = GTK_SEARCH_ENTRY(gtk_search_entry_new());
	gtk_search_entry_set_placeholder_text(picker->entry, "Launch…");
	gtk_widget_add_css_class(GTK_WIDGET(picker->entry), "launch-picker-entry");
	g_signal_connect(picker->entry, "search-changed", G_CALLBACK(on_changed), picker);

	picker->filter = gtk_custom_filter_new(picker_filter, picker, NULL);
	filtered = gtk_filter_list_model_new(G_LIST_MODEL(g_object_ref(picker->library)),
	                                     GTK_FILTER(g_object_ref(picker->filter)));
	sorted = gtk_sort_list_model_new(G_LIST_MODEL(filtered), GTK_SORTER(gtk_custom_sorter_new(picker_sort, NULL, NULL)));
	picker->selection = gtk_single_selection_new(G_LIST_MODEL(sorted));
	factory = gtk_signal_list_item_factory_new();
	g_signal_connect(factory, "setup", G_CALLBACK(row_setup), picker);
	g_signal_connect(factory, "bind", G_CALLBACK(row_bind), picker);
	picker->list = GTK_LIST_VIEW(gtk_list_view_new(GTK_SELECTION_MODEL(g_object_ref(picker->selection)), factory));
	g_signal_connect(picker->list, "activate", G_CALLBACK(on_activate_row), picker);
	gtk_widget_add_css_class(GTK_WIDGET(picker->list), "navigation-sidebar");
	scroller = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), GTK_WIDGET(picker->list));
	gtk_widget_set_vexpand(scroller, TRUE);

	box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	gtk_widget_set_margin_top(box, 14);
	gtk_widget_set_margin_bottom(box, 14);
	gtk_widget_set_margin_start(box, 14);
	gtk_widget_set_margin_end(box, 14);
	gtk_box_append(GTK_BOX(box), GTK_WIDGET(picker->entry));
	gtk_box_append(GTK_BOX(box), scroller);
	adw_application_window_set_content(ADW_APPLICATION_WINDOW(picker->window), box);

	keys = gtk_event_controller_key_new();
	gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
	g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key), picker);
	gtk_widget_add_controller(GTK_WIDGET(picker->window), keys);
	gtk_widget_grab_focus(GTK_WIDGET(picker->entry));
	/* under gowl: a floating, centred box, not a tile */
	g_signal_connect(picker->window, "map", G_CALLBACK(on_mapped), picker);
	return picker->window;
}
