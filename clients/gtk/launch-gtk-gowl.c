/* launch-gtk-gowl.c - an item's window placement under gowl
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The "Window placement" section of an item's page, shown when the gowl
 * compositor is running: the tag and output its windows go to, and
 * whether they are full screen or floating ("default" follows the gowl.*
 * options).  Each change is saved as the item's rule at once
 * (launch_gowl_set_rule()); LaunchGowl applies it when the windows map.
 */

#include "launch-gtk-private.h"

typedef struct
{
	LaunchGowl *gowl;
	LaunchItem *item;
	GtkWidget  *tag;
	GtkWidget  *monitor;
	GtkWidget  *fullscreen;
	GtkWidget  *floating;
	gboolean    loading;   /* filling the rows, not the user */
} Placement;

static void
placement_free(
	gpointer data
){
	Placement *p = data;

	g_object_unref(p->gowl);
	g_object_unref(p->item);
	g_free(p);
}

/* "default", "yes", "no" (the combo rows' order) */
static guint
tristate_index(
	gboolean set,
	gboolean value
){
	return !set ? 0 : (value ? 1 : 2);
}

static void
from_index(
	guint     index,
	gboolean *set,
	gboolean *value
){
	*set = index != 0;
	*value = index == 1;
}

/* the rows into the item's rule */
static void
save(
	Placement *p
){
	g_autoptr(LaunchGowlRule) rule = g_new0(LaunchGowlRule, 1);
	g_autoptr(GError) error = NULL;
	const gchar *monitor;

	if (p->loading)
		return;
	rule->tag = (gint)adw_spin_row_get_value(ADW_SPIN_ROW(p->tag));
	monitor = gtk_editable_get_text(GTK_EDITABLE(p->monitor));
	rule->monitor = *monitor != '\0' ? g_strdup(monitor) : NULL;
	from_index(adw_combo_row_get_selected(ADW_COMBO_ROW(p->fullscreen)), &rule->set_fullscreen, &rule->fullscreen);
	from_index(adw_combo_row_get_selected(ADW_COMBO_ROW(p->floating)), &rule->set_floating, &rule->floating);
	if (!launch_gowl_set_rule(p->gowl, p->item, rule, &error))
		g_warning("gowl: %s", error->message);
}

static void
on_changed(
	GObject    *object,
	GParamSpec *pspec,
	gpointer    user_data
){
	(void)object;
	(void)pspec;
	save(user_data);
}

static void
on_apply(
	AdwEntryRow *row,
	gpointer     user_data
){
	(void)row;
	save(user_data);
}

static GtkWidget *
tristate_row(
	const gchar *title,
	const gchar *subtitle
){
	static const gchar * const choices[] = { "default", "yes", "no", NULL };
	GtkWidget *row = adw_combo_row_new();
	GtkStringList *model = gtk_string_list_new(choices);

	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle);
	adw_combo_row_set_model(ADW_COMBO_ROW(row), G_LIST_MODEL(model));
	g_object_unref(model);
	return row;
}

/**
 * launch_gtk_gowl_section:
 * @window: the main window
 * @item: the item
 *
 * Returns: (transfer floating) (nullable): the Window placement section,
 *   or %NULL when gowl is not running
 */
GtkWidget *
launch_gtk_gowl_section(
	LaunchGtkWindow *window,
	LaunchItem      *item
){
	LaunchApp *app = launch_gtk_window_get_app(window);
	LaunchGowl *gowl = launch_app_get_gowl(app);
	g_autoptr(LaunchGowlRule) rule = NULL;
	GtkWidget *box;
	GtkWidget *title;
	GtkWidget *list;
	Placement *p;

	if (gowl == NULL || !launch_gowl_is_available(launch_app_get_config(app)))
		return NULL;
	rule = launch_gowl_get_rule(gowl, item);
	p = g_new0(Placement, 1);
	p->gowl = g_object_ref(gowl);
	p->item = g_object_ref(item);
	p->loading = TRUE;

	box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	title = gtk_label_new("Window placement (gowl)");
	gtk_widget_add_css_class(title, "launch-section-title");
	gtk_label_set_xalign(GTK_LABEL(title), 0);
	gtk_box_append(GTK_BOX(box), title);
	list = gtk_list_box_new();
	gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
	gtk_widget_add_css_class(list, "boxed-list");

	p->tag = adw_spin_row_new_with_range(0, 31, 1);
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(p->tag), "Tag");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(p->tag), "0 leaves its windows where they open");
	adw_spin_row_set_value(ADW_SPIN_ROW(p->tag), rule->tag);
	p->monitor = adw_entry_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(p->monitor), "Output (DP-1, HDMI-A-1; empty for any)");
	gtk_editable_set_text(GTK_EDITABLE(p->monitor), rule->monitor != NULL ? rule->monitor : "");
	p->fullscreen = tristate_row("Full screen", "default follows gowl.fullscreen_games for games");
	adw_combo_row_set_selected(ADW_COMBO_ROW(p->fullscreen), tristate_index(rule->set_fullscreen, rule->fullscreen));
	p->floating = tristate_row("Floating", "default leaves it to the layout");
	adw_combo_row_set_selected(ADW_COMBO_ROW(p->floating), tristate_index(rule->set_floating, rule->floating));
	gtk_list_box_append(GTK_LIST_BOX(list), p->tag);
	gtk_list_box_append(GTK_LIST_BOX(list), p->monitor);
	gtk_list_box_append(GTK_LIST_BOX(list), p->fullscreen);
	gtk_list_box_append(GTK_LIST_BOX(list), p->floating);
	gtk_box_append(GTK_BOX(box), list);
	g_object_set_data_full(G_OBJECT(box), "launch-gowl-placement", p, placement_free);

	g_signal_connect(p->tag, "notify::value", G_CALLBACK(on_changed), p);
	g_signal_connect(p->monitor, "apply", G_CALLBACK(on_apply), p);
	adw_entry_row_set_show_apply_button(ADW_ENTRY_ROW(p->monitor), TRUE);
	g_signal_connect(p->fullscreen, "notify::selected", G_CALLBACK(on_changed), p);
	g_signal_connect(p->floating, "notify::selected", G_CALLBACK(on_changed), p);
	p->loading = FALSE;
	return box;
}
