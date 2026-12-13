/* launch-gtk-item-editor.c - add your own items; edit or remove any item
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * One dialog with two modes:
 *
 *  - Add: an item you make yourself, of one of two types.  A *program*
 *    (the "path" provider: a file, `~/...` or a name in $PATH, with
 *    optional arguments that go to its default profile) or a *link* (the
 *    "link" provider: a URI or a file, opened with its handler).  The
 *    title follows the program's name until you type one.
 *  - Edit: the fields any item has (title, kind, tags, description, icon,
 *    cover image), written through launch_library_save_item() with its
 *    version check, so a change made elsewhere meanwhile is reported, not
 *    overwritten.  Remove (confirmed) deletes the item and its records.
 *
 * Everything a profile holds (wrappers, runners, environment...) stays in
 * the profile editor; this dialog only seeds the arguments of a new item.
 */

#include <string.h>
#include "launch-gtk-private.h"

/* the types an added item can be, in the Type row's order */
enum
{
	TYPE_PROGRAM,
	TYPE_LINK
};

/* the kinds offered when adding (media kinds come from media servers) */
#define ADD_KINDS (LAUNCH_ITEM_KIND_LINK + 1)
#define ALL_KINDS (LAUNCH_ITEM_KIND_ALBUM + 1)

typedef struct
{
	LaunchGtkWindow *window;     /* weak */
	LaunchLibrary   *library;
	LaunchService   *service;
	LaunchItem      *item;       /* the item edited; NULL when adding */
	AdwDialog       *dialog;
	GtkWidget       *type;
	GtkWidget       *target;
	GtkWidget       *args;
	GtkWidget       *title;
	GtkWidget       *kind;
	GtkWidget       *tags;
	GtkWidget       *description;
	GtkWidget       *icon;
	GtkWidget       *cover;
	GtkLabel        *problem;
	gchar           *cover_was;  /* the cover path when the dialog opened */
	gboolean         title_typed;
	gboolean         filling;    /* set while the dialog fills a field */
} Editor;

static void
editor_free(
	gpointer data
){
	Editor *editor = data;

	if (editor->window != NULL)
		g_object_remove_weak_pointer(G_OBJECT(editor->window), (gpointer *)&editor->window);
	g_clear_object(&editor->item);
	g_free(editor->cover_was);
	g_free(editor);
}

/* the trimmed text of an entry row (owned by the caller) */
static gchar *
text_of(
	GtkWidget *row
){
	return g_strstrip(g_strdup(gtk_editable_get_text(GTK_EDITABLE(row))));
}

static void
set_text(
	Editor      *editor,
	GtkWidget   *row,
	const gchar *text
){
	editor->filling = TRUE;
	gtk_editable_set_text(GTK_EDITABLE(row), text != NULL ? text : "");
	editor->filling = FALSE;
}

static void
problem(
	Editor      *editor,
	const gchar *message
){
	gtk_label_set_text(editor->problem, message != NULL ? message : "");
	gtk_widget_set_visible(GTK_WIDGET(editor->problem), message != NULL);
}

static gboolean
adding_link(
	Editor *editor
){
	return editor->type != NULL && adw_combo_row_get_selected(ADW_COMBO_ROW(editor->type)) == TYPE_LINK;
}

/*
 * the title a new item gets when none is typed: a program's file name
 * ("quake.sh" -> "quake"), a file's name, or a URI's host
 */
static gchar *
default_title(
	Editor      *editor,
	const gchar *target
){
	g_autofree gchar *base = NULL;
	g_autoptr(GUri) uri = NULL;
	gchar *dot;

	if (target == NULL || *target == '\0')
		return g_strdup("");
	if (adding_link(editor) && (uri = g_uri_parse(target, G_URI_FLAGS_NONE, NULL)) != NULL &&
	    g_uri_get_host(uri) != NULL && *g_uri_get_host(uri) != '\0')
		return g_strdup(g_uri_get_host(uri));
	base = g_path_get_basename(target);
	dot = strrchr(base, '.');
	if (dot != NULL && dot != base)
		*dot = '\0';
	return g_steal_pointer(&base);
}

/* the title follows the program until you type your own */
static void
on_target_changed(
	GObject    *row,
	GParamSpec *pspec,
	gpointer    user_data
){
	Editor *editor = user_data;
	g_autofree gchar *target = NULL;
	g_autofree gchar *title = NULL;

	(void)row; (void)pspec;
	problem(editor, NULL);
	if (editor->title_typed || editor->item != NULL)
		return;
	target = text_of(editor->target);
	title = default_title(editor, target);
	set_text(editor, editor->title, title);
}

static void
on_title_changed(
	GObject    *row,
	GParamSpec *pspec,
	gpointer    user_data
){
	Editor *editor = user_data;

	(void)row; (void)pspec;
	if (!editor->filling)
		editor->title_typed = *gtk_editable_get_text(GTK_EDITABLE(editor->title)) != '\0';
}

/* a program needs its arguments; a link has none and is usually a link */
static void
on_type_changed(
	GObject    *row,
	GParamSpec *pspec,
	gpointer    user_data
){
	Editor *editor = user_data;
	gboolean link = adding_link(editor);

	(void)row; (void)pspec;
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(editor->target),
	                              link ? "Address or file (https://…, steam://…, ~/notes.pdf)"
	                                   : "Program (a file, ~/path or a name in $PATH)");
	gtk_widget_set_visible(editor->args, !link);
	adw_combo_row_set_selected(ADW_COMBO_ROW(editor->kind), link ? LAUNCH_ITEM_KIND_LINK : LAUNCH_ITEM_KIND_GAME);
	on_target_changed(NULL, NULL, editor);
}

/* -- choosing files ------------------------------------------------------------------ */

static void
on_file_chosen(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GtkWidget *row = user_data;
	g_autoptr(GFile) file = NULL;
	g_autofree gchar *path = NULL;

	file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, NULL);
	if (file != NULL && (path = g_file_get_path(file)) != NULL)
		gtk_editable_set_text(GTK_EDITABLE(row), path);
	g_object_unref(row);
}

/* the Choose… button of a row: images only when it is an image row */
static void
on_choose(
	GtkButton *button,
	gpointer   user_data
){
	GtkWidget *row = user_data;
	g_autoptr(GtkFileDialog) chooser = gtk_file_dialog_new();
	g_autofree gchar *current = text_of(row);
	g_autofree gchar *expanded = launch_config_expand_path(current);

	if (g_object_get_data(G_OBJECT(row), "images") != NULL)
	{
		g_autoptr(GtkFileFilter) images = gtk_file_filter_new();
		g_autoptr(GListStore) filters = g_list_store_new(GTK_TYPE_FILE_FILTER);

		gtk_file_filter_set_name(images, "Images");
		gtk_file_filter_add_mime_type(images, "image/*");
		g_list_store_append(filters, images);
		gtk_file_dialog_set_filters(chooser, G_LIST_MODEL(filters));
	}
	if (expanded != NULL && g_path_is_absolute(expanded) && g_file_test(expanded, G_FILE_TEST_EXISTS))
	{
		g_autoptr(GFile) file = g_file_new_for_path(expanded);

		gtk_file_dialog_set_initial_file(chooser, file);
	}
	gtk_file_dialog_set_title(chooser, adw_preferences_row_get_title(ADW_PREFERENCES_ROW(row)));
	gtk_file_dialog_open(chooser, GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(button))), NULL, on_file_chosen,
	                     g_object_ref(row));
}

/* "Find online": the artwork picker instead of this dialog */
static void
on_find_cover(
	GtkButton *button,
	gpointer   user_data
){
	Editor *editor = user_data;

	(void)button;
	if (editor->window != NULL && editor->item != NULL)
		launch_gtk_art_picker_present(editor->window, editor->item, LAUNCH_ARTWORK_COVER);
	adw_dialog_close(editor->dialog);
}

/* -- building the dialog ----------------------------------------------------------- */

static GtkWidget *
group(
	GtkWidget   *page,
	const gchar *title,
	const gchar *description
){
	GtkWidget *g = adw_preferences_group_new();

	if (title != NULL)
		adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(g), title);
	if (description != NULL)
		adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(g), description);
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(g));
	return g;
}

static GtkWidget *
entry_row(
	GtkWidget   *group,
	const gchar *title,
	const gchar *value
){
	GtkWidget *row = adw_entry_row_new();

	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
	gtk_editable_set_text(GTK_EDITABLE(row), value != NULL ? value : "");
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), row);
	return row;
}

/* an entry row with a Choose… button for a file */
static GtkWidget *
file_row(
	GtkWidget   *group,
	const gchar *title,
	const gchar *value,
	gboolean     images
){
	GtkWidget *row = entry_row(group, title, value);
	GtkWidget *choose = gtk_button_new_from_icon_name("document-open-symbolic");

	gtk_widget_set_valign(choose, GTK_ALIGN_CENTER);
	gtk_widget_add_css_class(choose, "flat");
	gtk_widget_set_tooltip_text(choose, "Choose a file");
	if (images)
		g_object_set_data(G_OBJECT(row), "images", GINT_TO_POINTER(1));
	g_signal_connect(choose, "clicked", G_CALLBACK(on_choose), row);
	adw_entry_row_add_suffix(ADW_ENTRY_ROW(row), choose);
	return row;
}

static GtkWidget *
combo_row(
	GtkWidget          *group,
	const gchar        *title,
	const gchar *const *choices,
	guint               selected
){
	GtkWidget *row = adw_combo_row_new();
	g_autoptr(GtkStringList) model = gtk_string_list_new(choices);

	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
	adw_combo_row_set_model(ADW_COMBO_ROW(row), G_LIST_MODEL(model));
	adw_combo_row_set_selected(ADW_COMBO_ROW(row), selected);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), row);
	return row;
}

/* the kinds a Kind row offers, by their nicks capitalized ("Game") */
static GtkWidget *
kind_row(
	GtkWidget      *group,
	guint           n_kinds,
	LaunchItemKind  selected
){
	const gchar *names[ALL_KINDS + 1];
	gchar *owned[ALL_KINDS];
	GtkWidget *row;
	guint i;

	for (i = 0; i < n_kinds; i++)
	{
		const gchar *nick = launch_enum_to_nick(LAUNCH_TYPE_ITEM_KIND, (gint)i);

		owned[i] = g_strdup(nick != NULL ? nick : "?");
		owned[i][0] = g_ascii_toupper(owned[i][0]);
		names[i] = owned[i];
	}
	names[n_kinds] = NULL;
	row = combo_row(group, "Kind", names, (guint)selected < n_kinds ? (guint)selected : 0);
	for (i = 0; i < n_kinds; i++)
		g_free(owned[i]);
	return row;
}

/* the tags typed as "a, b, c" (empty pieces dropped) */
static gchar **
split_tags(
	const gchar *text
){
	g_auto(GStrv) pieces = g_strsplit(text != NULL ? text : "", ",", -1);
	GPtrArray *tags = g_ptr_array_new();
	guint i;

	for (i = 0; pieces[i] != NULL; i++)
	{
		gchar *tag = g_strstrip(pieces[i]);

		if (*tag != '\0' && !g_ptr_array_find_with_equal_func(tags, tag, g_str_equal, NULL))
			g_ptr_array_add(tags, g_strdup(tag));
	}
	g_ptr_array_add(tags, NULL);
	return (gchar **)g_ptr_array_free(tags, FALSE);
}

/* -- saving -------------------------------------------------------------------------- */

/* tags, then the cover when its row changed (an empty row removes yours) */
static gboolean
save_records(
	Editor       *editor,
	const gchar  *item_id,
	GError      **error
){
	g_autofree gchar *tags_text = text_of(editor->tags);
	g_autofree gchar *cover = text_of(editor->cover);
	g_autofree gchar *cover_path = NULL;
	g_auto(GStrv) tags = split_tags(tags_text);

	if (!launch_library_set_tags(editor->library, item_id, (const gchar * const *)tags, error))
		return FALSE;
	if (g_strcmp0(cover, editor->cover_was) == 0)
		return TRUE;
	cover_path = *cover != '\0' ? launch_config_expand_path(cover) : NULL;
	if (cover_path != NULL && !g_file_test(cover_path, G_FILE_TEST_IS_REGULAR))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "No image at %s", cover);
		return FALSE;
	}
	return launch_library_set_artwork(editor->library, item_id, LAUNCH_ARTWORK_COVER, cover_path, NULL, "user", error);
}

/* a program must be there to run: checked now rather than at launch */
static gboolean
check_program(
	const gchar  *target,
	GError      **error
){
	g_autofree gchar *program = launch_config_expand_path(target);
	g_autofree gchar *found = NULL;

	if (program != NULL && *program != '\0')
		found = strchr(program, '/') != NULL ? g_strdup(program) : g_find_program_in_path(program);
	if (found == NULL || !g_file_test(found, G_FILE_TEST_IS_EXECUTABLE) || g_file_test(found, G_FILE_TEST_IS_DIR))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID,
		            "%s is not an executable program (to open a file or address with its app, choose the Link type)",
		            target);
		return FALSE;
	}
	return TRUE;
}

/*
 * add: the item, then its arguments on the default profile the library
 * made with it, then its tags and cover; a failure after the item exists
 * is shown and leaves the dialog open with the item kept
 */
static gboolean
add_item(
	Editor  *editor,
	GError **error
){
	g_autofree gchar *target = text_of(editor->target);
	g_autofree gchar *title = text_of(editor->title);
	g_autofree gchar *args_text = text_of(editor->args);
	g_autofree gchar *description = text_of(editor->description);
	g_autofree gchar *icon = text_of(editor->icon);
	g_auto(GStrv) args = NULL;
	g_autoptr(LaunchItem) item = NULL;
	gboolean link = adding_link(editor);
	LaunchItem *canonical;

	if (*target == '\0')
	{
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID,
		                    link ? "Give the address or file to open" : "Give the program to run");
		return FALSE;
	}
	if (!link && !check_program(target, error))
		return FALSE;
	if (!link && *args_text != '\0' && !g_shell_parse_argv(args_text, NULL, &args, error))
		return FALSE;
	if (*title == '\0')
	{
		g_free(title);
		title = default_title(editor, target);
	}

	item = launch_item_new(title, (LaunchItemKind)adw_combo_row_get_selected(ADW_COMBO_ROW(editor->kind)),
	                       link ? LAUNCH_PROVIDER_LINK : LAUNCH_PROVIDER_PATH, target);
	if (*description != '\0')
		launch_item_set_description(item, description);
	if (*icon != '\0')
		launch_item_set_icon(item, icon);
	if (!launch_service_add_item(editor->service, item, error))
		return FALSE;

	/* it exists from here: later steps edit it */
	editor->item = g_object_ref(item);
	if (args != NULL)
	{
		g_autoptr(LaunchProfile) profile = launch_library_get_default_profile(editor->library, launch_item_get_id(item));

		if (profile != NULL)
		{
			launch_profile_set_args(profile, (const gchar * const *)args);
			if (!launch_library_save_profile(editor->library, launch_item_get_id(item), profile, error))
				return FALSE;
		}
	}
	if (!save_records(editor, launch_item_get_id(item), error))
		return FALSE;
	if (editor->window != NULL)
	{
		g_autofree gchar *toast = g_strdup_printf("Added \"%s\"", title);

		canonical = launch_library_get_item_by_id(editor->library, launch_item_get_id(item));
		if (canonical != NULL)
			launch_gtk_window_select_item(editor->window, canonical);
		launch_gtk_window_toast(editor->window, toast);
	}
	return TRUE;
}

/* edit: the item's fields on a copy (version-checked), then its records */
static gboolean
edit_item(
	Editor  *editor,
	GError **error
){
	g_autofree gchar *title = text_of(editor->title);
	g_autofree gchar *description = text_of(editor->description);
	g_autofree gchar *icon = text_of(editor->icon);
	g_autoptr(LaunchItem) copy = launch_item_copy(editor->item);
	LaunchItemKind kind = (LaunchItemKind)adw_combo_row_get_selected(ADW_COMBO_ROW(editor->kind));

	if (*title == '\0')
	{
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "An item needs a title");
		return FALSE;
	}
	/* only what changed: an untouched field stays the provider's */
	if (g_strcmp0(title, launch_item_get_title(copy)) != 0)
		launch_item_set_title(copy, title);
	if (kind != launch_item_get_kind(copy))
		launch_item_set_kind(copy, kind);
	if (g_strcmp0(description, launch_item_get_description(copy)) != 0)
		launch_item_set_description(copy, description);
	if (g_strcmp0(icon, launch_item_get_icon(copy)) != 0)
		launch_item_set_icon(copy, icon);
	if (!launch_library_save_item(editor->library, copy, error))
		return FALSE;
	if (!save_records(editor, launch_item_get_id(copy), error))
		return FALSE;
	if (editor->window != NULL)
		launch_gtk_window_toast(editor->window, "Saved");
	return TRUE;
}

static void
on_save(
	GtkButton *button,
	gpointer   user_data
){
	Editor *editor = user_data;
	g_autoptr(GError) error = NULL;
	gboolean was_new = editor->item == NULL;
	gboolean ok;

	(void)button;
	ok = was_new ? add_item(editor, &error) : edit_item(editor, &error);
	if (!ok)
	{
		problem(editor, error->message);
		/* an item added before a later step failed: the rest is an edit now */
		if (was_new && editor->item != NULL)
			adw_dialog_set_title(editor->dialog, "Edit item");
		return;
	}
	adw_dialog_close(editor->dialog);
}

static void
on_remove_response(
	AdwAlertDialog *alert,
	const gchar    *response,
	gpointer        user_data
){
	Editor *editor = user_data;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *toast = NULL;

	(void)alert;
	if (g_strcmp0(response, "remove") != 0)
		return;
	toast = g_strdup_printf("Removed \"%s\"", launch_item_get_title(editor->item));
	if (!launch_library_remove_item(editor->library, launch_item_get_id(editor->item), &error))
	{
		problem(editor, error->message);
		return;
	}
	if (editor->window != NULL)
	{
		/* its page, when open, is of an item that is gone */
		launch_gtk_window_run_command(editor->window, "go-back");
		launch_gtk_window_toast(editor->window, toast);
	}
	adw_dialog_close(editor->dialog);
}

/**
 * launch_gtk_item_remove_confirm:
 * @window: the main window
 * @parent: (nullable): the widget the question is shown over (@window
 *   when %NULL)
 * @item: the item to remove
 *
 * Asks before removing @item with everything recorded about it; the
 * library removes it on "Remove".
 */
void
launch_gtk_item_remove_confirm(
	LaunchGtkWindow *window,
	GtkWidget       *parent,
	LaunchItem      *item
){
	LaunchApp *app = launch_gtk_window_get_app(window);
	Editor *editor;
	AdwDialog *alert;
	g_autofree gchar *heading = g_strdup_printf("Remove \"%s\"?", launch_item_get_title(item));

	/* the alert owns a small editor of its own: it may outlive any dialog */
	editor = g_new0(Editor, 1);
	editor->window = window;
	g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&editor->window);
	editor->library = launch_app_get_library(app);
	editor->item = g_object_ref(item);
	alert = adw_alert_dialog_new(heading,
	                             "Its profiles, notes, links, tags, artwork and play history are removed too. "
	                             "This cannot be undone; a provider that finds it again adds it back on its next scan.");
	g_object_set_data_full(G_OBJECT(alert), "editor", editor, editor_free);
	editor->dialog = alert;
	{
		GtkWidget *label = gtk_label_new(NULL);

		/* on_remove_response reports into it when the removal fails */
		editor->problem = GTK_LABEL(label);
		gtk_widget_add_css_class(label, "error");
		gtk_label_set_wrap(editor->problem, TRUE);
		gtk_widget_set_visible(label, FALSE);
		adw_alert_dialog_set_extra_child(ADW_ALERT_DIALOG(alert), label);
	}
	adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(alert), "cancel", "Cancel", "remove", "Remove", NULL);
	adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(alert), "remove", ADW_RESPONSE_DESTRUCTIVE);
	adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(alert), "cancel");
	adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(alert), "cancel");
	g_signal_connect(alert, "response", G_CALLBACK(on_remove_response), editor);
	adw_dialog_present(alert, parent != NULL ? parent : GTK_WIDGET(window));
}

static void
on_remove(
	GtkButton *button,
	gpointer   user_data
){
	Editor *editor = user_data;

	(void)button;
	if (editor->window != NULL)
	{
		launch_gtk_item_remove_confirm(editor->window, NULL, editor->item);
		adw_dialog_close(editor->dialog);
	}
}

/**
 * launch_gtk_item_editor_present:
 * @window: the main window
 * @item: (nullable): the item to edit, or %NULL to add one
 * @target: (nullable): when adding, the program, file or address to
 *   start with (a dropped file, say); a URI or a file that is not
 *   executable starts the dialog on the Link type
 *
 * Opens the Add item dialog (@item %NULL) or the Edit item dialog over
 * @window.
 */
void
launch_gtk_item_editor_present(
	LaunchGtkWindow *window,
	LaunchItem      *item,
	const gchar     *target
){
	LaunchApp *app = launch_gtk_window_get_app(window);
	Editor *editor = g_new0(Editor, 1);
	g_autoptr(LaunchArtwork) cover = NULL;
	g_autofree gchar *tags = NULL;
	static const gchar * const types[] = { "Program", "Link (a web address, URI or file)", NULL };
	GtkWidget *toolbar;
	GtkWidget *header;
	GtkWidget *page;
	GtkWidget *g;
	GtkWidget *save;
	GtkWidget *content;
	GtkWidget *label;

	editor->window = window;
	g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&editor->window);
	editor->library = launch_app_get_library(app);
	editor->service = launch_app_get_service(app);
	editor->item = item != NULL ? g_object_ref(item) : NULL;
	if (item != NULL)
	{
		cover = launch_library_get_artwork(editor->library, launch_item_get_id(item), LAUNCH_ARTWORK_COVER);
		/* only your own cover is shown to edit; a fetched one stays */
		if (cover != NULL && g_strcmp0(cover->source, "user") == 0)
			editor->cover_was = g_strdup(cover->path);
		tags = g_strjoinv(", ", (gchar **)launch_item_get_tags(item));
	}
	if (editor->cover_was == NULL)
		editor->cover_was = g_strdup("");

	editor->dialog = adw_dialog_new();
	adw_dialog_set_title(editor->dialog, item == NULL ? "Add item" : "Edit item");
	adw_dialog_set_content_width(editor->dialog, 620);
	adw_dialog_set_content_height(editor->dialog, 700);
	g_object_set_data_full(G_OBJECT(editor->dialog), "editor", editor, editor_free);

	page = adw_preferences_page_new();

	/* what it runs: chosen when adding, shown when editing */
	if (item == NULL)
	{
		g = group(page, "What it opens", "Your own program, script or game, or a link opened with its app.");
		editor->type = combo_row(g, "Type", types, TYPE_PROGRAM);
		editor->target = file_row(g, "Program", NULL, FALSE);
		editor->args = entry_row(g, "Arguments (shell words, optional)", NULL);
		g_signal_connect(editor->target, "notify::text", G_CALLBACK(on_target_changed), editor);
	}
	else
	{
		GtkWidget *row = adw_action_row_new();
		LaunchProvider *provider = launch_provider_registry_lookup(launch_service_get_providers(editor->service),
		                                                           launch_item_get_provider(item));
		g_autofree gchar *subtitle = g_markup_escape_text(launch_item_get_provider_ref(item), -1);

		g = group(page, "What it opens", "Arguments, wrappers and runners are set in its profiles, on its page.");
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row),
		                              provider != NULL ? launch_provider_get_name(provider) : launch_item_get_provider(item));
		adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle);
		adw_action_row_set_subtitle_selectable(ADW_ACTION_ROW(row), TRUE);
		adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), row);
	}

	/* about it */
	g = group(page, "About it", NULL);
	editor->title = entry_row(g, "Title", item != NULL ? launch_item_get_title(item) : NULL);
	g_signal_connect(editor->title, "notify::text", G_CALLBACK(on_title_changed), editor);
	editor->kind = kind_row(g, item == NULL ? ADD_KINDS : ALL_KINDS,
	                        item != NULL ? launch_item_get_kind(item) : LAUNCH_ITEM_KIND_GAME);
	editor->tags = entry_row(g, "Tags (comma separated)", tags);
	editor->description = entry_row(g, "Description", item != NULL ? launch_item_get_description(item) : NULL);

	/* how it looks */
	g = group(page, "Artwork", "Leave these empty to let metadata sources find artwork.");
	editor->icon = file_row(g, "Icon (an icon name or an image)", item != NULL ? launch_item_get_icon(item) : NULL, TRUE);
	editor->cover = file_row(g, "Cover image (portrait, 2:3)", editor->cover_was, TRUE);
	if (item != NULL)
	{
		GtkWidget *find = gtk_button_new_from_icon_name("system-search-symbolic");

		gtk_widget_set_valign(find, GTK_ALIGN_CENTER);
		gtk_widget_add_css_class(find, "flat");
		gtk_widget_set_tooltip_text(find, "Find a cover online (SteamGridDB, Steam)");
		g_signal_connect(find, "clicked", G_CALLBACK(on_find_cover), editor);
		adw_entry_row_add_suffix(ADW_ENTRY_ROW(editor->cover), find);
	}

	label = gtk_label_new(NULL);
	editor->problem = GTK_LABEL(label);
	gtk_label_set_wrap(editor->problem, TRUE);
	gtk_widget_add_css_class(label, "error");
	gtk_widget_set_visible(label, FALSE);
	gtk_widget_set_margin_top(label, 12);
	gtk_widget_set_margin_bottom(label, 12);

	content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_set_vexpand(page, TRUE);
	gtk_box_append(GTK_BOX(content), page);
	gtk_box_append(GTK_BOX(content), label);
	if (item != NULL)
	{
		GtkWidget *remove = gtk_button_new_with_label("Remove from library");

		gtk_widget_add_css_class(remove, "destructive-action");
		gtk_widget_add_css_class(remove, "pill");
		gtk_widget_set_halign(remove, GTK_ALIGN_CENTER);
		gtk_widget_set_margin_bottom(remove, 18);
		g_signal_connect(remove, "clicked", G_CALLBACK(on_remove), editor);
		gtk_box_append(GTK_BOX(content), remove);
	}

	header = adw_header_bar_new();
	adw_header_bar_set_show_end_title_buttons(ADW_HEADER_BAR(header), FALSE);
	adw_header_bar_set_show_start_title_buttons(ADW_HEADER_BAR(header), FALSE);
	{
		GtkWidget *cancel = gtk_button_new_with_label("Cancel");

		g_signal_connect_swapped(cancel, "clicked", G_CALLBACK(adw_dialog_close), editor->dialog);
		adw_header_bar_pack_start(ADW_HEADER_BAR(header), cancel);
	}
	save = gtk_button_new_with_label(item == NULL ? "Add" : "Save");
	gtk_widget_add_css_class(save, "suggested-action");
	g_signal_connect(save, "clicked", G_CALLBACK(on_save), editor);
	adw_header_bar_pack_end(ADW_HEADER_BAR(header), save);

	toolbar = adw_toolbar_view_new();
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), header);
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), content);
	adw_dialog_set_child(editor->dialog, toolbar);
	adw_dialog_set_default_widget(editor->dialog, save);

	/* a starting target: a URI or a plain file is a link, else a program */
	if (item == NULL)
	{
		g_signal_connect(editor->type, "notify::selected", G_CALLBACK(on_type_changed), editor);
		on_type_changed(NULL, NULL, editor);
		if (target != NULL && *target != '\0')
		{
			const gchar *scheme = g_uri_peek_scheme(target);
			gboolean program = scheme == NULL && g_file_test(target, G_FILE_TEST_IS_EXECUTABLE) &&
			                   !g_file_test(target, G_FILE_TEST_IS_DIR);

			if (!program)
				adw_combo_row_set_selected(ADW_COMBO_ROW(editor->type), TYPE_LINK);
			gtk_editable_set_text(GTK_EDITABLE(editor->target), target);
		}
		gtk_widget_grab_focus(editor->target);
	}
	adw_dialog_present(editor->dialog, GTK_WIDGET(window));
}
