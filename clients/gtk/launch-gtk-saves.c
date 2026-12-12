/* launch-gtk-saves.c - save-game backups in the window
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Two views of LaunchSaves:
 *
 *   the Save games dialog (save-backups): every game whose saves are
 *   known, each with a check box, so several are backed up or restored at
 *   once; and the settings that matter there (format, how many to keep,
 *   the automatic backups);
 *
 *   the Save games section of an item's page: where its saves are, its
 *   backups with Restore and Delete, Back up now, and Add a save folder
 *   for games the manifest does not know.
 *
 * Finding saves reads the Ludusavi manifest on a worker thread; backups
 * run there too.  Restoring asks first, and keeps a safety backup.
 */

#include <stdlib.h>
#include <string.h>
#include "launch-gtk-private.h"

static LaunchSaves *
saves_of(
	LaunchGtkWindow *window
){
	return launch_app_get_saves(launch_gtk_window_get_app(window));
}

static LaunchLibrary *
library_of(
	LaunchGtkWindow *window
){
	return launch_app_get_library(launch_gtk_window_get_app(window));
}

/* "Dec 12, 01:27" */
static gchar *
when_text(
	gint64 when
){
	g_autoptr(GDateTime) time = g_date_time_new_from_unix_local(when);

	return g_date_time_format(time, "%b %e, %H:%M");
}

/* $HOME as ~ */
static gchar *
short_path(
	const gchar *path
){
	const gchar *home = g_get_home_dir();
	g_autofree gchar *real_home = realpath(home, NULL);

	if (g_str_has_prefix(path, home) && path[strlen(home)] == '/')
		return g_strconcat("~", path + strlen(home), NULL);
	if (real_home != NULL && g_str_has_prefix(path, real_home) && path[strlen(real_home)] == '/')
		return g_strconcat("~", path + strlen(real_home), NULL);
	return g_strdup(path);
}

/* a summary of a backup run for a toast */
static gchar *
results_text(
	GPtrArray *results
){
	guint made = 0;
	guint same = 0;
	guint none = 0;
	guint failed = 0;
	const gchar *first_error = NULL;
	guint i;

	for (i = 0; i < results->len; i++)
	{
		LaunchSaveResult *r = g_ptr_array_index(results, i);

		switch (r->status)
		{
		case LAUNCH_SAVE_CREATED: made++; break;
		case LAUNCH_SAVE_UNCHANGED: same++; break;
		case LAUNCH_SAVE_NO_SAVES: none++; break;
		case LAUNCH_SAVE_FAILED:
		default:
			failed++;
			if (first_error == NULL)
				first_error = r->message;
			break;
		}
	}
	if (failed > 0)
		return g_strdup_printf("%u backed up, %u failed: %s", made, failed, first_error != NULL ? first_error : "");
	if (made == 0 && same > 0)
		return g_strdup("Nothing changed since the last backups");
	if (made == 0)
		return g_strdup("No save files found");
	if (none > 0)
		return g_strdup_printf("Backed up %u game%s; %u had no saves", made, made == 1 ? "" : "s", none);
	return g_strdup_printf("Backed up %u game%s%s", made, made == 1 ? "" : "s",
	                       same > 0 ? " (others unchanged)" : "");
}

/* -- the item page's section ---------------------------------------------------- */

typedef struct
{
	LaunchGtkWindow *window;   /* weak */
	LaunchItem      *item;
	GtkWidget       *locations;  /* the list the paths go in */
	GtkWidget       *status;     /* "Looking for saves…" */
} Section;

static void
section_free(
	gpointer data
){
	Section *section = data;

	if (section->window != NULL)
		g_object_remove_weak_pointer(G_OBJECT(section->window), (gpointer *)&section->window);
	g_object_unref(section->item);
	g_object_unref(section->locations);
	g_object_unref(section->status);
	g_free(section);
}

static void
on_open_folder(
	GtkButton *button,
	gpointer   user_data
){
	g_autoptr(GFile) file = g_file_new_for_path(g_object_get_data(G_OBJECT(button), "path"));
	g_autoptr(GtkFileLauncher) launcher = gtk_file_launcher_new(file);

	(void)user_data;
	gtk_file_launcher_open_containing_folder(launcher, GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(button))), NULL, NULL,
	                                         NULL);
}

static void
on_section_located(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	Section *section = user_data;
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) found = launch_saves_locate_items_finish(LAUNCH_SAVES(source), result, &error);
	GPtrArray *paths = found != NULL && found->len > 0 ? g_ptr_array_index(found, 0) : NULL;
	guint i;

	if (paths == NULL || paths->len == 0)
	{
		gtk_label_set_text(GTK_LABEL(section->status),
		                   found == NULL ? error->message
		                                 : "No saves found. The Ludusavi manifest does not know where this game "
		                                   "keeps them yet, or it has none: add a save folder.");
		section_free(section);
		return;
	}
	gtk_widget_set_visible(section->status, FALSE);
	for (i = 0; i < paths->len; i++)
	{
		const gchar *path = g_ptr_array_index(paths, i);
		g_autofree gchar *shown = short_path(path);
		g_autofree gchar *escaped = g_markup_escape_text(shown, -1);
		GtkWidget *row = adw_action_row_new();
		GtkWidget *open = gtk_button_new_from_icon_name("folder-open-symbolic");

		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), escaped);
		adw_action_row_set_title_lines(ADW_ACTION_ROW(row), 2);
		gtk_widget_add_css_class(row, "launch-save-path");
		gtk_widget_set_valign(open, GTK_ALIGN_CENTER);
		gtk_widget_add_css_class(open, "flat");
		gtk_widget_set_tooltip_text(open, "Show in the file manager");
		g_object_set_data_full(G_OBJECT(open), "path", g_strdup(path), g_free);
		g_signal_connect(open, "clicked", G_CALLBACK(on_open_folder), NULL);
		adw_action_row_add_suffix(ADW_ACTION_ROW(row), open);
		gtk_list_box_prepend(GTK_LIST_BOX(section->locations), row);
	}
	section_free(section);
}

static void
on_backed_up_now(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(LaunchGtkWindow) window = user_data;
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) results = launch_saves_backup_finish(LAUNCH_SAVES(source), result, &error);
	g_autofree gchar *text = results != NULL ? results_text(results) : g_strdup(error->message);

	launch_gtk_window_toast(window, text);
}

/* back up items (any number) in the background, then say how it went */
static void
backup_items(
	LaunchGtkWindow *window,
	GPtrArray       *items
){
	launch_gtk_window_toast(window, "Backing up saves…");
	launch_saves_backup_async(saves_of(window), items, "manual", LAUNCH_SAVES_NONE, NULL, on_backed_up_now,
	                          g_object_ref(window));
}

static void
on_backup_now(
	GtkButton *button,
	gpointer   user_data
){
	Section *section = user_data;
	g_autoptr(GPtrArray) items = g_ptr_array_new();

	(void)button;
	if (section->window == NULL)
		return;
	g_ptr_array_add(items, section->item);
	backup_items(section->window, items);
}

typedef struct
{
	LaunchGtkWindow *window;
	GPtrArray       *items;      /* LaunchItem */
	gint64           backup_id;  /* 0: each item's newest */
} Restore;

static void
restore_free(
	gpointer data
){
	Restore *restore = data;

	g_object_unref(restore->window);
	g_ptr_array_unref(restore->items);
	g_free(restore);
}

static void
on_restore_response(
	AdwAlertDialog *alert,
	const gchar    *response,
	gpointer        user_data
){
	Restore *restore = user_data;
	guint restored = 0;
	g_autofree gchar *failure = NULL;
	guint i;

	(void)alert;
	if (g_strcmp0(response, "restore") != 0)
		return;
	for (i = 0; i < restore->items->len; i++)
	{
		LaunchItem *item = g_ptr_array_index(restore->items, i);
		g_autoptr(GError) error = NULL;

		if (launch_saves_restore(saves_of(restore->window), item, restore->backup_id, TRUE, NULL, &error))
			restored++;
		else if (failure == NULL)
			failure = g_strdup_printf("%s: %s", launch_item_get_title(item), error->message);
	}
	{
		g_autofree gchar *text = failure != NULL
		                         ? g_strdup_printf("Restored %u; %s", restored, failure)
		                         : g_strdup_printf("Restored the saves of %u game%s (the previous saves were backed up)",
		                                           restored, restored == 1 ? "" : "s");

		launch_gtk_window_toast(restore->window, text);
	}
}

/*
 * ask_restore:
 *
 * Confirms restoring @items (their newest backups, or @backup_id for one)
 * over their current saves, then restores with safety backups.
 */
static void
ask_restore(
	LaunchGtkWindow *window,
	GtkWidget       *parent,
	GPtrArray       *items,
	gint64           backup_id,
	const gchar     *what
){
	Restore *restore = g_new0(Restore, 1);
	g_autofree gchar *heading = NULL;
	g_autofree gchar *body = NULL;
	AdwDialog *alert;

	restore->window = g_object_ref(window);
	restore->items = g_ptr_array_ref(items);
	restore->backup_id = backup_id;
	heading = items->len == 1 ? g_strdup_printf("Restore the saves of %s?", launch_item_get_title(g_ptr_array_index(items, 0)))
	                          : g_strdup_printf("Restore the saves of %u games?", items->len);
	body = g_strdup_printf("%s replaces the current save files. The current saves are backed up first, so this can "
	                       "be undone.", what);
	alert = adw_alert_dialog_new(heading, body);
	adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(alert), "cancel", "Cancel", "restore", "Restore", NULL);
	adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(alert), "restore", ADW_RESPONSE_DESTRUCTIVE);
	adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(alert), "cancel");
	g_signal_connect_data(alert, "response", G_CALLBACK(on_restore_response), restore,
	                      (GClosureNotify)(void (*)(void))restore_free, 0);
	adw_dialog_present(alert, parent);
}

static void
on_restore_backup(
	GtkButton *button,
	gpointer   user_data
){
	Section *section = user_data;
	g_autoptr(GPtrArray) items = g_ptr_array_new_with_free_func(g_object_unref);
	g_autofree gchar *what = g_strdup_printf("The backup from %s", (const gchar *)g_object_get_data(G_OBJECT(button), "when"));

	if (section->window == NULL)
		return;
	g_ptr_array_add(items, g_object_ref(section->item));
	ask_restore(section->window, GTK_WIDGET(button), items,
	            *(gint64 *)g_object_get_data(G_OBJECT(button), "backup"), what);
}

static void
on_delete_backup(
	GtkButton *button,
	gpointer   user_data
){
	Section *section = user_data;
	g_autoptr(GError) error = NULL;

	if (section->window == NULL)
		return;
	if (!launch_saves_delete_backup(saves_of(section->window), *(gint64 *)g_object_get_data(G_OBJECT(button), "backup"),
	                                &error))
		launch_gtk_window_toast(section->window, error->message);
}

static void
on_folder_chosen(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	Section *section = user_data;
	g_autoptr(GError) error = NULL;
	g_autoptr(GFile) folder = gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(source), result, &error);

	if (folder != NULL && section->window != NULL)
	{
		g_autofree gchar *path = g_file_get_path(folder);
		g_autofree gchar *shown = short_path(path);

		if (!launch_saves_add_user_path(saves_of(section->window), section->item, shown, &error))
			launch_gtk_window_toast(section->window, error->message);
	}
	section_free(section);
}

static void
on_add_folder(
	GtkButton *button,
	gpointer   user_data
){
	Section *section = user_data;
	g_autoptr(GtkFileDialog) dialog = gtk_file_dialog_new();
	Section *copy;

	if (section->window == NULL)
		return;
	gtk_file_dialog_set_title(dialog, "Where this game keeps its saves");
	/* the callback outlives this click: its own reference */
	copy = g_new0(Section, 1);
	copy->window = section->window;
	g_object_add_weak_pointer(G_OBJECT(copy->window), (gpointer *)&copy->window);
	copy->item = g_object_ref(section->item);
	copy->locations = g_object_ref(section->locations);
	copy->status = g_object_ref(section->status);
	gtk_file_dialog_select_folder(dialog, GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(button))), NULL, on_folder_chosen,
	                              copy);
}

/**
 * launch_gtk_saves_section:
 * @window: the main window
 * @item: the item
 *
 * Returns: (transfer floating): the Save games section of an item's page
 */
GtkWidget *
launch_gtk_saves_section(
	LaunchGtkWindow *window,
	LaunchItem      *item
){
	g_autoptr(GPtrArray) backups = launch_library_list_save_backups(library_of(window), launch_item_get_id(item));
	g_autoptr(GPtrArray) one = g_ptr_array_new();
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	GtkWidget *title = gtk_label_new("Save games");
	GtkWidget *list = gtk_list_box_new();
	GtkWidget *status = gtk_label_new("Looking for saves…");
	GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	GtkWidget *backup = gtk_button_new_with_label("Back up now");
	GtkWidget *add = gtk_button_new_with_label("Add a save folder…");
	Section *section = g_new0(Section, 1);
	Section *keep;
	guint i;

	gtk_widget_add_css_class(title, "launch-section-title");
	gtk_label_set_xalign(GTK_LABEL(title), 0);
	gtk_box_append(GTK_BOX(box), title);
	gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
	gtk_widget_add_css_class(list, "boxed-list");
	gtk_box_append(GTK_BOX(box), list);
	gtk_label_set_wrap(GTK_LABEL(status), TRUE);
	gtk_label_set_xalign(GTK_LABEL(status), 0);
	gtk_widget_add_css_class(status, "dim-label");
	gtk_widget_set_margin_top(status, 6);
	gtk_box_append(GTK_BOX(box), status);

	section->window = window;
	g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&section->window);
	section->item = g_object_ref(item);
	section->locations = g_object_ref(list);
	section->status = g_object_ref(status);

	/* the backups, newest first */
	for (i = 0; i < backups->len; i++)
	{
		LaunchSaveBackup *b = g_ptr_array_index(backups, i);
		g_autofree gchar *when = when_text(b->created);
		g_autofree gchar *size = g_format_size_full((guint64)MAX(b->size, 0), G_FORMAT_SIZE_IEC_UNITS);
		g_autofree gchar *subtitle = g_strdup_printf("%s · %d file%s · %s · %s", size, b->files, b->files == 1 ? "" : "s",
		                                             b->format, b->reason);
		GtkWidget *row = adw_action_row_new();
		GtkWidget *restore = gtk_button_new_from_icon_name("document-revert-symbolic");
		GtkWidget *remove = gtk_button_new_from_icon_name("user-trash-symbolic");
		gint64 *id = g_new(gint64, 1);
		gint64 *id2 = g_new(gint64, 1);

		*id = b->id;
		*id2 = b->id;
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), when);
		adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle);
		adw_action_row_add_prefix(ADW_ACTION_ROW(row), gtk_image_new_from_icon_name("document-save-symbolic"));
		gtk_widget_set_valign(restore, GTK_ALIGN_CENTER);
		gtk_widget_add_css_class(restore, "flat");
		gtk_widget_set_tooltip_text(restore, "Restore this backup");
		g_object_set_data_full(G_OBJECT(restore), "backup", id, g_free);
		g_object_set_data_full(G_OBJECT(restore), "when", g_strdup(when), g_free);
		gtk_widget_set_valign(remove, GTK_ALIGN_CENTER);
		gtk_widget_add_css_class(remove, "flat");
		gtk_widget_set_tooltip_text(remove, "Delete this backup");
		g_object_set_data_full(G_OBJECT(remove), "backup", id2, g_free);
		adw_action_row_add_suffix(ADW_ACTION_ROW(row), restore);
		adw_action_row_add_suffix(ADW_ACTION_ROW(row), remove);
		gtk_list_box_append(GTK_LIST_BOX(list), row);
		/* the buttons share one section record, freed with the box */
		g_signal_connect(restore, "clicked", G_CALLBACK(on_restore_backup), section);
		g_signal_connect(remove, "clicked", G_CALLBACK(on_delete_backup), section);
	}

	gtk_widget_add_css_class(backup, "pill");
	gtk_widget_add_css_class(add, "pill");
	gtk_widget_add_css_class(add, "flat");
	gtk_widget_set_margin_top(actions, 10);
	gtk_box_append(GTK_BOX(actions), backup);
	gtk_box_append(GTK_BOX(actions), add);
	gtk_box_append(GTK_BOX(box), actions);
	g_signal_connect(backup, "clicked", G_CALLBACK(on_backup_now), section);
	g_signal_connect(add, "clicked", G_CALLBACK(on_add_folder), section);
	g_object_set_data_full(G_OBJECT(box), "launch-saves-section", section, section_free);

	/* the locations, found in the background (the manifest is large) */
	keep = g_new0(Section, 1);
	keep->window = window;
	g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&keep->window);
	keep->item = g_object_ref(item);
	keep->locations = g_object_ref(list);
	keep->status = g_object_ref(status);
	g_ptr_array_add(one, item);
	launch_saves_locate_items_async(saves_of(window), one, NULL, on_section_located, keep);
	return box;
}

/* -- the Save games dialog ----------------------------------------------------------- */

typedef struct
{
	LaunchGtkWindow *window;     /* weak */
	AdwDialog       *dialog;
	GPtrArray       *items;      /* LaunchItem, all of them */
	GtkWidget       *group;      /* the rows */
	GtkWidget       *status;
	GtkWidget       *backup_button;
	GtkWidget       *restore_button;
	GPtrArray       *checks;     /* GtkCheckButton per shown row */
	GCancellable    *cancellable;
} Dialog;

static void
dialog_free(
	gpointer data
){
	Dialog *d = data;

	g_cancellable_cancel(d->cancellable);
	g_object_unref(d->cancellable);
	if (d->window != NULL)
		g_object_remove_weak_pointer(G_OBJECT(d->window), (gpointer *)&d->window);
	g_ptr_array_unref(d->items);
	g_ptr_array_unref(d->checks);
	g_free(d);
}

/* the items whose box is ticked */
static GPtrArray *
checked_items(
	Dialog *d
){
	GPtrArray *items = g_ptr_array_new_with_free_func(g_object_unref);
	guint i;

	for (i = 0; i < d->checks->len; i++)
	{
		GtkCheckButton *check = g_ptr_array_index(d->checks, i);

		if (gtk_check_button_get_active(check))
			g_ptr_array_add(items, g_object_ref(g_object_get_data(G_OBJECT(check), "item")));
	}
	return items;
}

static void
update_buttons(
	Dialog *d
){
	g_autoptr(GPtrArray) items = checked_items(d);
	g_autofree gchar *label = items->len > 0 ? g_strdup_printf("Back up %u", items->len) : g_strdup("Back up");

	gtk_button_set_label(GTK_BUTTON(d->backup_button), label);
	gtk_widget_set_sensitive(d->backup_button, items->len > 0);
	gtk_widget_set_sensitive(d->restore_button, items->len > 0);
}

static void
on_check_toggled(
	GtkCheckButton *check,
	gpointer        user_data
){
	(void)check;
	update_buttons(user_data);
}

static void
select_all(
	Dialog   *d,
	gboolean  active
){
	guint i;

	for (i = 0; i < d->checks->len; i++)
		gtk_check_button_set_active(g_ptr_array_index(d->checks, i), active);
}

static void
on_select_all(
	GtkButton *button,
	gpointer   user_data
){
	(void)button;
	select_all(user_data, TRUE);
}

static void
on_select_none(
	GtkButton *button,
	gpointer   user_data
){
	(void)button;
	select_all(user_data, FALSE);
}

/* the rows: games with saves found or backups made */
static void
fill_rows(
	Dialog    *d,
	GPtrArray *found
){
	g_autoptr(GHashTable) counts = g_hash_table_new(g_str_hash, g_str_equal);
	g_autoptr(GHashTable) latest = g_hash_table_new(g_str_hash, g_str_equal);
	g_autoptr(GPtrArray) backups = launch_library_list_save_backups(library_of(d->window), NULL);
	guint shown = 0;
	guint i;

	for (i = 0; i < backups->len; i++)
	{
		LaunchSaveBackup *b = g_ptr_array_index(backups, i);

		g_hash_table_insert(counts, b->item_id, GUINT_TO_POINTER(GPOINTER_TO_UINT(g_hash_table_lookup(counts, b->item_id)) + 1));
		if (!g_hash_table_contains(latest, b->item_id))
			g_hash_table_insert(latest, b->item_id, b);
	}
	for (i = 0; i < d->items->len; i++)
	{
		LaunchItem *item = g_ptr_array_index(d->items, i);
		GPtrArray *paths = g_ptr_array_index(found, i);
		guint count = GPOINTER_TO_UINT(g_hash_table_lookup(counts, launch_item_get_id(item)));
		LaunchSaveBackup *last = g_hash_table_lookup(latest, launch_item_get_id(item));
		g_autofree gchar *escaped = NULL;
		g_autofree gchar *subtitle = NULL;
		g_autofree gchar *when = last != NULL ? when_text(last->created) : NULL;
		GtkWidget *row;
		GtkWidget *check;

		if (paths->len == 0 && count == 0)
			continue;
		escaped = g_markup_escape_text(launch_item_get_title(item), -1);
		subtitle = g_strdup_printf("%u save location%s · %u backup%s%s%s", paths->len, paths->len == 1 ? "" : "s", count,
		                           count == 1 ? "" : "s", when != NULL ? " · last " : "", when != NULL ? when : "");
		row = adw_action_row_new();
		check = gtk_check_button_new();
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), escaped);
		adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle);
		adw_action_row_add_prefix(ADW_ACTION_ROW(row), check);
		adw_action_row_set_activatable_widget(ADW_ACTION_ROW(row), check);
		g_object_set_data_full(G_OBJECT(check), "item", g_object_ref(item), g_object_unref);
		g_signal_connect(check, "toggled", G_CALLBACK(on_check_toggled), d);
		g_ptr_array_add(d->checks, check);
		adw_preferences_group_add(ADW_PREFERENCES_GROUP(d->group), row);
		shown++;
	}
	{
		g_autofree gchar *text = shown > 0
		                         ? g_strdup_printf("%u game%s with saves. Tick the ones to back up or restore.", shown,
		                                           shown == 1 ? "" : "s")
		                         : g_strdup("No saves found. Run `librelaunch saves update-manifest`, or add save "
		                                    "folders on a game's page.");

		gtk_label_set_text(GTK_LABEL(d->status), text);
	}
	update_buttons(d);
}

static void
on_dialog_located(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) found = launch_saves_locate_items_finish(LAUNCH_SAVES(source), result, &error);
	Dialog *d = user_data;

	/* the dialog closed meanwhile: its cancellable says so */
	if (found == NULL && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		return;
	if (found == NULL)
	{
		gtk_label_set_text(GTK_LABEL(d->status), error->message);
		return;
	}
	if (d->window != NULL)
		fill_rows(d, found);
}

static void
on_dialog_backup(
	GtkButton *button,
	gpointer   user_data
){
	Dialog *d = user_data;
	g_autoptr(GPtrArray) items = checked_items(d);

	(void)button;
	if (d->window != NULL && items->len > 0)
		backup_items(d->window, items);
}

static void
on_dialog_restore(
	GtkButton *button,
	gpointer   user_data
){
	Dialog *d = user_data;
	g_autoptr(GPtrArray) items = checked_items(d);

	if (d->window != NULL && items->len > 0)
		ask_restore(d->window, GTK_WIDGET(button), items, 0, "Each game's newest backup");
}

/* a combo row for an enum option, kept in step with the configuration */
static GtkWidget *
option_combo(
	LaunchConfig *config,
	const gchar  *key,
	const gchar  *title,
	const gchar  *subtitle
){
	const LaunchConfigOption *option = launch_config_schema_lookup(key);
	g_auto(GStrv) choices = g_strsplit(option->choices, "|", -1);
	g_autofree gchar *current = launch_config_get_value_text(config, key);
	GtkWidget *row = adw_combo_row_new();
	GtkStringList *model = gtk_string_list_new((const gchar * const *)choices);
	guint i;

	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle);
	adw_combo_row_set_model(ADW_COMBO_ROW(row), G_LIST_MODEL(model));
	for (i = 0; choices[i] != NULL; i++)
	{
		if (g_strcmp0(choices[i], current) == 0)
			adw_combo_row_set_selected(ADW_COMBO_ROW(row), i);
	}
	g_object_set_data_full(G_OBJECT(row), "key", g_strdup(key), g_free);
	g_object_unref(model);
	return row;
}

static void
on_combo_changed(
	AdwComboRow *row,
	GParamSpec  *pspec,
	gpointer     user_data
){
	LaunchConfig *config = user_data;
	GtkStringObject *item = adw_combo_row_get_selected_item(row);
	g_autoptr(GError) error = NULL;

	(void)pspec;
	if (item != NULL &&
	    !launch_config_set_string(config, g_object_get_data(G_OBJECT(row), "key"), gtk_string_object_get_string(item),
	                              &error))
		g_warning("%s", error->message);
}

static void
on_keep_changed(
	AdwSpinRow *row,
	GParamSpec *pspec,
	gpointer    user_data
){
	g_autoptr(GError) error = NULL;

	(void)pspec;
	if (!launch_config_set_int(user_data, "saves.keep", (gint)adw_spin_row_get_value(row), &error))
		g_warning("%s", error->message);
}

/**
 * launch_gtk_saves_present:
 * @window: the main window
 *
 * The Save games dialog: every game with saves, selectable many at once
 * for backing up or restoring, and the backup settings.
 */
void
launch_gtk_saves_present(
	LaunchGtkWindow *window
){
	LaunchApp *app = launch_gtk_window_get_app(window);
	LaunchConfig *config = launch_app_get_config(app);
	GListModel *model = G_LIST_MODEL(launch_app_get_library(app));
	Dialog *d = g_new0(Dialog, 1);
	GtkWidget *page = adw_preferences_page_new();
	GtkWidget *settings = adw_preferences_group_new();
	GtkWidget *format;
	GtkWidget *automatic;
	GtkWidget *keep;
	GtkWidget *header = adw_header_bar_new();
	GtkWidget *toolbar = adw_toolbar_view_new();
	GtkWidget *bottom = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	GtkWidget *all = gtk_button_new_with_label("All");
	GtkWidget *none = gtk_button_new_with_label("None");
	GtkWidget *picks = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	guint i;

	d->window = window;
	g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&d->window);
	d->items = g_ptr_array_new_with_free_func(g_object_unref);
	d->checks = g_ptr_array_new();
	d->cancellable = g_cancellable_new();
	for (i = 0; i < g_list_model_get_n_items(model); i++)
		g_ptr_array_add(d->items, g_list_model_get_item(model, i));

	/* the settings that matter here */
	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(settings), "Backups");
	format = option_combo(config, "saves.format", "Format", "The archive new backups are written as");
	automatic = option_combo(config, "saves.auto_backup", "Automatic backups", "Around every launch");
	keep = adw_spin_row_new_with_range(0, 1000, 1);
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(keep), "Keep per game");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(keep), "Older backups are deleted; 0 keeps all");
	adw_spin_row_set_value(ADW_SPIN_ROW(keep), config->saves.keep);
	g_signal_connect(format, "notify::selected", G_CALLBACK(on_combo_changed), config);
	g_signal_connect(automatic, "notify::selected", G_CALLBACK(on_combo_changed), config);
	g_signal_connect(keep, "notify::value", G_CALLBACK(on_keep_changed), config);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(settings), format);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(settings), automatic);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(settings), keep);
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(settings));

	/* the games */
	d->group = adw_preferences_group_new();
	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(d->group), "Games");
	gtk_widget_add_css_class(all, "flat");
	gtk_widget_add_css_class(none, "flat");
	g_signal_connect(all, "clicked", G_CALLBACK(on_select_all), d);
	g_signal_connect(none, "clicked", G_CALLBACK(on_select_none), d);
	gtk_box_append(GTK_BOX(picks), all);
	gtk_box_append(GTK_BOX(picks), none);
	adw_preferences_group_set_header_suffix(ADW_PREFERENCES_GROUP(d->group), picks);
	d->status = gtk_label_new("Looking for saves…");
	gtk_label_set_wrap(GTK_LABEL(d->status), TRUE);
	gtk_label_set_xalign(GTK_LABEL(d->status), 0);
	gtk_widget_add_css_class(d->status, "dim-label");
	adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(d->group), NULL);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(d->group), d->status);
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(d->group));

	/* the actions */
	d->backup_button = gtk_button_new_with_label("Back up");
	d->restore_button = gtk_button_new_with_label("Restore newest…");
	gtk_widget_add_css_class(d->backup_button, "suggested-action");
	gtk_widget_add_css_class(d->backup_button, "pill");
	gtk_widget_add_css_class(d->restore_button, "pill");
	g_signal_connect(d->backup_button, "clicked", G_CALLBACK(on_dialog_backup), d);
	g_signal_connect(d->restore_button, "clicked", G_CALLBACK(on_dialog_restore), d);
	gtk_widget_set_halign(bottom, GTK_ALIGN_CENTER);
	gtk_widget_set_margin_top(bottom, 10);
	gtk_widget_set_margin_bottom(bottom, 14);
	gtk_box_append(GTK_BOX(bottom), d->restore_button);
	gtk_box_append(GTK_BOX(bottom), d->backup_button);

	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), header);
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), page);
	adw_toolbar_view_add_bottom_bar(ADW_TOOLBAR_VIEW(toolbar), bottom);
	d->dialog = adw_dialog_new();
	adw_dialog_set_title(d->dialog, "Save games");
	adw_dialog_set_content_width(d->dialog, 720);
	adw_dialog_set_content_height(d->dialog, 760);
	adw_dialog_set_child(d->dialog, toolbar);
	g_object_set_data_full(G_OBJECT(d->dialog), "launch-saves-dialog", d, dialog_free);
	update_buttons(d);
	adw_dialog_present(d->dialog, GTK_WIDGET(window));

	launch_saves_locate_items_async(launch_app_get_saves(app), d->items, d->cancellable, on_dialog_located, d);
}

/**
 * launch_gtk_saves_backup_item:
 * @window: the main window
 * @item: an item
 *
 * Backs up one item's saves in the background (the backup-saves command).
 */
void
launch_gtk_saves_backup_item(
	LaunchGtkWindow *window,
	LaunchItem      *item
){
	g_autoptr(GPtrArray) items = g_ptr_array_new();

	g_ptr_array_add(items, item);
	backup_items(window, items);
}

/**
 * launch_gtk_saves_restore_item:
 * @window: the main window
 * @item: an item
 *
 * Asks, then restores the item's newest backup (the restore-saves command).
 */
void
launch_gtk_saves_restore_item(
	LaunchGtkWindow *window,
	LaunchItem      *item
){
	g_autoptr(GPtrArray) items = g_ptr_array_new_with_free_func(g_object_unref);

	g_ptr_array_add(items, g_object_ref(item));
	ask_restore(window, GTK_WIDGET(window), items, 0, "The newest backup");
}
