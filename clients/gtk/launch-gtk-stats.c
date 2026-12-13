/* launch-gtk-stats.c - the Stats page: playtime over the last weeks
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A page pushed over the library (like an item's page) with what
 * launch_library_get_stats() sums for 4, 12, 26 or 52 weeks:
 *
 *  - three figures: time played, sessions, days played;
 *  - a bar per week, drawn in the accent colour;
 *  - the most played items, each with a bar against the first and its
 *    time; a click opens the item's page.
 *
 * "Export to org…" saves launch_stats_to_org() to a file of your choice,
 * for your notes.  The page builds itself again when the period changes
 * and when a session ends.
 */

#include "launch-gtk-private.h"

#define STATS_TOP (15)

typedef struct
{
	LaunchGtkWindow *window;   /* weak */
	LaunchLibrary   *library;
	LaunchService   *service;
	LaunchStats     *stats;
	GtkWidget       *body;     /* rebuilt on every change */
	GtkWidget       *period;
	gulong           ended_id;
} StatsPage;

static const guint period_weeks[] = { 4, 12, 26, 52 };

static void
stats_page_free(
	gpointer data
){
	StatsPage *page = data;

	if (page->ended_id != 0)
		g_signal_handler_disconnect(page->service, page->ended_id);
	if (page->window != NULL)
		g_object_remove_weak_pointer(G_OBJECT(page->window), (gpointer *)&page->window);
	g_clear_pointer(&page->stats, launch_stats_free);
	g_free(page);
}

/* "6h 52m", "12m" */
static gchar *
duration(
	gint64 seconds
){
	if (seconds >= 3600)
		return g_strdup_printf("%" G_GINT64_FORMAT "h %02" G_GINT64_FORMAT "m", seconds / 3600, (seconds % 3600) / 60);
	return g_strdup_printf("%" G_GINT64_FORMAT "m", seconds / 60);
}

/* -- the weekly chart --------------------------------------------------------------- */

/*
 * a bar per week, the tallest filling the height; the first, middle and
 * last weeks are labelled under their bars ("Dec 7")
 */
static void
draw_weeks(
	GtkDrawingArea *area,
	cairo_t        *cr,
	gint            width,
	gint            height,
	gpointer        user_data
){
	StatsPage *page = user_data;
	GPtrArray *weeks = page->stats->weeks;
	GdkRGBA color;
	GdkRGBA text;
	gint64 most = 1;
	gdouble slot;
	gdouble chart;
	guint i;

	gtk_widget_get_color(GTK_WIDGET(area), &color);
	/* labels in the page's own text colour, not the accent */
	gtk_widget_get_color(page->body, &text);
	if (weeks->len == 0)
		return;
	for (i = 0; i < weeks->len; i++)
		most = MAX(most, ((LaunchStatsEntry *)g_ptr_array_index(weeks, i))->seconds);
	slot = (gdouble)width / weeks->len;
	chart = height - 22.0;
	for (i = 0; i < weeks->len; i++)
	{
		LaunchStatsEntry *entry = g_ptr_array_index(weeks, i);
		gdouble bar = entry->seconds > 0 ? MAX(3.0, chart * entry->seconds / most) : 2.0;
		gdouble x = i * slot + slot * 0.15;

		cairo_set_source_rgba(cr, color.red, color.green, color.blue, entry->seconds > 0 ? 0.85 : 0.18);
		cairo_rectangle(cr, x, chart - bar, slot * 0.7, bar);
		cairo_fill(cr);

		/* labels: first, middle, last */
		if (i == 0 || i == weeks->len - 1 || i == weeks->len / 2)
		{
			g_autoptr(GDateTime) day = NULL;
			g_autofree gchar *label = NULL;
			gint y;
			gint m;
			gint d;
			cairo_text_extents_t extents;

			if (sscanf(entry->key, "%d-%d-%d", &y, &m, &d) != 3)
				continue;
			day = g_date_time_new_local(y, m, d, 0, 0, 0);
			{
				g_autofree gchar *month = g_date_time_format(day, "%b");

				label = g_strdup_printf("%s %d", month, d);
			}
			cairo_set_source_rgba(cr, text.red, text.green, text.blue, 0.6);
			cairo_set_font_size(cr, 11.0);
			cairo_text_extents(cr, label, &extents);
			cairo_move_to(cr, MIN(MAX(0.0, x + slot * 0.35 - extents.width / 2), width - extents.width), height - 4.0);
			cairo_show_text(cr, label);
		}
	}
}

/* -- the page ------------------------------------------------------------------------- */

static GtkWidget *
figure(
	const gchar *value,
	const gchar *label
){
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	GtkWidget *number = gtk_label_new(value);
	GtkWidget *caption = gtk_label_new(label);

	gtk_widget_add_css_class(box, "launch-stats-figure");
	gtk_widget_add_css_class(number, "launch-stats-number");
	gtk_widget_add_css_class(caption, "launch-card-subtitle");
	gtk_label_set_xalign(GTK_LABEL(number), 0.0f);
	gtk_label_set_xalign(GTK_LABEL(caption), 0.0f);
	gtk_box_append(GTK_BOX(box), number);
	gtk_box_append(GTK_BOX(box), caption);
	return box;
}

static GtkWidget *
section(
	const gchar *title
){
	GtkWidget *label = gtk_label_new(title);

	gtk_widget_add_css_class(label, "launch-section-title");
	gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
	gtk_widget_set_margin_top(label, 24);
	gtk_widget_set_margin_bottom(label, 8);
	return label;
}

static void
on_item_row_activated(
	GtkListBox    *box,
	GtkListBoxRow *row,
	gpointer       user_data
){
	StatsPage *page = user_data;
	LaunchItem *item = launch_library_get_item_by_id(page->library, g_object_get_data(G_OBJECT(row), "item-id"));

	(void)box;
	if (item != NULL && page->window != NULL)
	{
		launch_gtk_window_select_item(page->window, item);
		launch_gtk_window_show_detail(page->window, item);
	}
}

/* one most-played row: cover, title, a bar against the first, the time */
static GtkWidget *
item_row(
	StatsPage        *page,
	LaunchStatsEntry *entry,
	gint64            most
){
	LaunchItem *item = launch_library_get_item_by_id(page->library, entry->key);
	GtkWidget *row = gtk_list_box_row_new();
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
	GtkWidget *texts = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
	GtkWidget *title = gtk_label_new(item != NULL ? launch_item_get_title(item) : entry->key);
	GtkWidget *bar = gtk_level_bar_new_for_interval(0.0, 1.0);
	g_autofree gchar *time_text = duration(entry->seconds);
	g_autofree gchar *sessions_text = g_strdup_printf("%u session%s", entry->sessions, entry->sessions == 1 ? "" : "s");
	GtkWidget *time = gtk_label_new(time_text);
	GtkWidget *sessions = gtk_label_new(sessions_text);
	GtkWidget *numbers = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

	if (item != NULL)
	{
		GtkWidget *cover = launch_gtk_cover_new(page->library, FALSE);

		launch_gtk_cover_set_item(LAUNCH_GTK_COVER(cover), item);
		launch_gtk_cover_set_size(LAUNCH_GTK_COVER(cover), 32, 48);
		gtk_widget_add_css_class(cover, "launch-list-cover");
		gtk_box_append(GTK_BOX(box), cover);
	}
	gtk_widget_add_css_class(title, "launch-card-title");
	gtk_label_set_xalign(GTK_LABEL(title), 0.0f);
	gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
	gtk_level_bar_set_value(GTK_LEVEL_BAR(bar), (gdouble)entry->seconds / (gdouble)MAX(most, 1));
	/* one colour whatever the value: the bar compares, it does not warn */
	gtk_level_bar_remove_offset_value(GTK_LEVEL_BAR(bar), GTK_LEVEL_BAR_OFFSET_LOW);
	gtk_level_bar_remove_offset_value(GTK_LEVEL_BAR(bar), GTK_LEVEL_BAR_OFFSET_HIGH);
	gtk_level_bar_remove_offset_value(GTK_LEVEL_BAR(bar), GTK_LEVEL_BAR_OFFSET_FULL);
	gtk_widget_add_css_class(bar, "launch-stats-bar");
	gtk_widget_set_valign(texts, GTK_ALIGN_CENTER);
	gtk_widget_set_hexpand(texts, TRUE);
	gtk_box_append(GTK_BOX(texts), title);
	gtk_box_append(GTK_BOX(texts), bar);
	gtk_widget_add_css_class(time, "launch-card-title");
	gtk_label_set_xalign(GTK_LABEL(time), 1.0f);
	gtk_widget_add_css_class(sessions, "launch-card-subtitle");
	gtk_label_set_xalign(GTK_LABEL(sessions), 1.0f);
	gtk_widget_set_valign(numbers, GTK_ALIGN_CENTER);
	gtk_widget_set_size_request(numbers, 96, -1);
	gtk_box_append(GTK_BOX(numbers), time);
	gtk_box_append(GTK_BOX(numbers), sessions);
	gtk_box_append(GTK_BOX(box), texts);
	gtk_box_append(GTK_BOX(box), numbers);
	gtk_widget_set_margin_top(box, 6);
	gtk_widget_set_margin_bottom(box, 6);
	gtk_widget_set_margin_start(box, 10);
	gtk_widget_set_margin_end(box, 12);
	gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
	g_object_set_data_full(G_OBJECT(row), "item-id", g_strdup(entry->key), g_free);
	return row;
}

/* the page's contents for the period chosen */
static void
rebuild(
	StatsPage *page
){
	guint weeks = period_weeks[MIN(gtk_drop_down_get_selected(GTK_DROP_DOWN(page->period)),
	                               G_N_ELEMENTS(period_weeks) - 1)];
	GtkWidget *child;
	GtkWidget *figures;
	GtkWidget *chart;
	g_autofree gchar *total = NULL;
	g_autofree gchar *sessions = NULL;
	g_autofree gchar *days = NULL;
	g_autofree gchar *average = NULL;

	g_clear_pointer(&page->stats, launch_stats_free);
	page->stats = launch_library_get_stats(page->library, weeks);
	while ((child = gtk_widget_get_first_child(page->body)) != NULL)
		gtk_box_remove(GTK_BOX(page->body), child);

	/* the figures */
	total = duration(page->stats->seconds);
	sessions = g_strdup_printf("%u", page->stats->sessions);
	days = g_strdup_printf("%u", page->stats->days);
	average = duration(page->stats->seconds / weeks);
	figures = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 40);
	gtk_box_append(GTK_BOX(figures), figure(total, "played"));
	gtk_box_append(GTK_BOX(figures), figure(average, "a week, on average"));
	gtk_box_append(GTK_BOX(figures), figure(sessions, "sessions"));
	gtk_box_append(GTK_BOX(figures), figure(days, "days played"));
	gtk_box_append(GTK_BOX(page->body), figures);

	/* the weeks */
	gtk_box_append(GTK_BOX(page->body), section("BY WEEK"));
	chart = gtk_drawing_area_new();
	gtk_widget_add_css_class(chart, "launch-stats-chart");
	gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(chart), 180);
	gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(chart), draw_weeks, page, NULL);
	gtk_box_append(GTK_BOX(page->body), chart);

	/* the most played */
	gtk_box_append(GTK_BOX(page->body), section("MOST PLAYED"));
	if (page->stats->items->len == 0)
	{
		GtkWidget *none = gtk_label_new("Nothing played in this period. Sessions count once they end.");

		gtk_widget_add_css_class(none, "launch-card-subtitle");
		gtk_label_set_xalign(GTK_LABEL(none), 0.0f);
		gtk_box_append(GTK_BOX(page->body), none);
	}
	else
	{
		GtkWidget *list = gtk_list_box_new();
		gint64 most = ((LaunchStatsEntry *)g_ptr_array_index(page->stats->items, 0))->seconds;
		guint i;

		gtk_widget_add_css_class(list, "boxed-list");
		gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
		g_signal_connect(list, "row-activated", G_CALLBACK(on_item_row_activated), page);
		for (i = 0; i < page->stats->items->len && i < STATS_TOP; i++)
			gtk_list_box_append(GTK_LIST_BOX(list), item_row(page, g_ptr_array_index(page->stats->items, i), most));
		gtk_box_append(GTK_BOX(page->body), list);
	}
}

static void
on_period_changed(
	GObject    *object,
	GParamSpec *pspec,
	gpointer    user_data
){
	(void)object; (void)pspec;
	rebuild(user_data);
}

static void
on_session_ended(
	LaunchService *service,
	LaunchSession *session,
	gpointer       user_data
){
	(void)service; (void)session;
	rebuild(user_data);
}

/* -- export ------------------------------------------------------------------------- */

static void
on_export_chosen(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GtkWidget *root = user_data;
	StatsPage *page = g_object_get_data(G_OBJECT(root), "stats-page");
	g_autoptr(GFile) file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), result, NULL);
	g_autoptr(GError) error = NULL;
	g_autofree gchar *org = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *toast = NULL;

	if (file != NULL && page != NULL && page->stats != NULL)
	{
		org = launch_stats_to_org(page->stats, page->library, 0);
		path = g_file_get_path(file);
		if (!g_file_replace_contents(file, org, strlen(org), NULL, FALSE, G_FILE_CREATE_NONE, NULL, NULL, &error))
			toast = g_strdup_printf("Could not save: %s", error->message);
		else
			toast = g_strdup_printf("Saved to %s", path != NULL ? path : "the file");
		if (page->window != NULL)
			launch_gtk_window_toast(page->window, toast);
	}
	g_object_unref(root);
}

/* "Export to org…": a file of your choice, playtime-DATE.org by default */
static void
on_export(
	GtkButton *button,
	gpointer   user_data
){
	GtkWidget *root = user_data;
	g_autoptr(GtkFileDialog) dialog = gtk_file_dialog_new();
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	g_autofree gchar *name = g_date_time_format(now, "playtime-%Y-%m-%d.org");

	gtk_file_dialog_set_title(dialog, "Export playtime to org");
	gtk_file_dialog_set_initial_name(dialog, name);
	gtk_file_dialog_save(dialog, GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(button))), NULL, on_export_chosen,
	                     g_object_ref(root));
}

/**
 * launch_gtk_stats_present:
 * @window: the main window
 *
 * Pushes the Stats page over the library.
 */
void
launch_gtk_stats_present(
	LaunchGtkWindow *window
){
	LaunchApp *app = launch_gtk_window_get_app(window);
	StatsPage *page = g_new0(StatsPage, 1);
	static const gchar * const periods[] = { "Last 4 weeks", "Last 12 weeks", "Last 26 weeks", "Last 52 weeks", NULL };
	GtkWidget *toolbar;
	GtkWidget *header;
	GtkWidget *scroller;
	GtkWidget *content;
	GtkWidget *heading;
	GtkWidget *export;

	page->window = window;
	g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&page->window);
	page->library = launch_app_get_library(app);
	page->service = launch_app_get_service(app);

	page->period = gtk_drop_down_new_from_strings(periods);
	gtk_drop_down_set_selected(GTK_DROP_DOWN(page->period), 1);
	export = gtk_button_new_with_label("Export to org…");
	gtk_widget_set_tooltip_text(export, "Save this period as an org-mode section, for your notes");

	heading = gtk_label_new("Stats");
	gtk_widget_add_css_class(heading, "launch-heading");
	gtk_label_set_xalign(GTK_LABEL(heading), 0.0f);
	page->body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
	gtk_widget_add_css_class(content, "launch-stats");
	gtk_box_append(GTK_BOX(content), heading);
	gtk_box_append(GTK_BOX(content), page->body);
	scroller = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), content);
	gtk_widget_set_vexpand(scroller, TRUE);

	header = adw_header_bar_new();
	gtk_widget_add_css_class(header, "flat");
	adw_header_bar_pack_end(ADW_HEADER_BAR(header), export);
	adw_header_bar_pack_end(ADW_HEADER_BAR(header), page->period);
	toolbar = adw_toolbar_view_new();
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), header);
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), scroller);
	g_object_set_data_full(G_OBJECT(toolbar), "stats-page", page, stats_page_free);

	g_signal_connect(page->period, "notify::selected", G_CALLBACK(on_period_changed), page);
	g_signal_connect(export, "clicked", G_CALLBACK(on_export), toolbar);
	page->ended_id = g_signal_connect(page->service, "session-ended", G_CALLBACK(on_session_ended), page);
	rebuild(page);
	launch_gtk_window_push_page(window, adw_navigation_page_new(toolbar, "Stats"), "stats");
}
