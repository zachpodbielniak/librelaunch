/* launch-gtk-profile-editor.c - edit, add, delete launch profiles
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A dialog over one profile of an item: every field LaunchProfile has,
 * with the command it would run shown live underneath.  It edits a copy;
 * Save writes it through launch_library_save_profile() (which keeps its
 * version check), so a profile changed elsewhere meanwhile is reported,
 * not overwritten.  Lists are typed as shell words (arguments, KEY=VALUE
 * environment entries) or separated by ';' (wrappers, each a command).
 */

#include <string.h>
#include "launch-gtk-private.h"

typedef struct
{
	LaunchGtkWindow *window;    /* weak */
	LaunchLibrary   *library;
	LaunchService   *service;
	LaunchItem      *item;
	LaunchProfile   *profile;   /* the copy being edited */
	gboolean         is_new;
	AdwDialog       *dialog;
	GtkWidget       *name;
	GtkWidget       *command;
	GtkWidget       *args;
	GtkWidget       *env;
	GtkWidget       *wrappers;
	GtkWidget       *runner;
	GtkWidget       *gpu;
	GtkWidget       *sandbox;
	GtkWidget       *cwd;
	GtkWidget       *via;
	GtkWidget       *pre;
	GtkWidget       *post;
	GtkWidget       *provider_data;
	GtkLabel        *preview;
	GtkLabel        *problem;
} Editor;

static void
editor_free(
	gpointer data
){
	Editor *editor = data;

	if (editor->window != NULL)
		g_object_remove_weak_pointer(G_OBJECT(editor->window), (gpointer *)&editor->window);
	g_object_unref(editor->item);
	g_object_unref(editor->profile);
	g_free(editor);
}

/* shell words, each quoted, joined by spaces */
static gchar *
join_words(
	const gchar * const *words
){
	GString *out = g_string_new(NULL);
	guint i;

	for (i = 0; words != NULL && words[i] != NULL; i++)
	{
		g_autofree gchar *quoted = g_shell_quote(words[i]);

		if (out->len > 0)
			g_string_append_c(out, ' ');
		/* bare words read better: quote only what needs it */
		if (strpbrk(words[i], " \t\n'\"\\$`;&|<>()*?[]#~") != NULL || *words[i] == '\0')
			g_string_append(out, quoted);
		else
			g_string_append(out, words[i]);
	}
	return g_string_free(out, FALSE);
}

/* the text of an entry row */
static const gchar *
text_of(
	GtkWidget *row
){
	return gtk_editable_get_text(GTK_EDITABLE(row));
}

/*
 * apply_fields:
 *
 * Copies the rows into editor->profile.  Returns FALSE with @error for
 * text that does not parse (an unbalanced quote) or a via item that is
 * not in the library.
 */
static gboolean
apply_fields(
	Editor  *editor,
	GError **error
){
	g_auto(GStrv) args = NULL;
	g_auto(GStrv) env = NULL;
	g_auto(GStrv) parts = NULL;
	g_autoptr(GPtrArray) wrappers = g_ptr_array_new_with_free_func(g_free);
	g_autofree gchar *name = g_strstrip(g_strdup(text_of(editor->name)));
	const gchar *via;
	guint i;

	if (*name == '\0')
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "a profile needs a name");
		return FALSE;
	}
	if (*text_of(editor->args) != '\0' && !g_shell_parse_argv(text_of(editor->args), NULL, &args, error))
		return FALSE;
	if (*text_of(editor->env) != '\0' && !g_shell_parse_argv(text_of(editor->env), NULL, &env, error))
		return FALSE;
	for (i = 0; env != NULL && env[i] != NULL; i++)
	{
		if (strchr(env[i], '=') == NULL || env[i][0] == '=')
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "environment entry \"%s\" is not KEY=VALUE",
			            env[i]);
			return FALSE;
		}
	}
	parts = g_strsplit(text_of(editor->wrappers), ";", -1);
	for (i = 0; parts[i] != NULL; i++)
	{
		gchar *wrapper = g_strstrip(g_strdup(parts[i]));

		if (*wrapper != '\0')
			g_ptr_array_add(wrappers, wrapper);
		else
			g_free(wrapper);
	}
	g_ptr_array_add(wrappers, NULL);

	/* the via item: an id, an id prefix or a title */
	via = text_of(editor->via);
	if (*via != '\0')
	{
		LaunchItem *target = launch_library_lookup(editor->library, via, error);

		if (target == NULL)
			return FALSE;
		launch_profile_set_via_item(editor->profile, launch_item_get_id(target));
	}
	else
		launch_profile_set_via_item(editor->profile, "");

	launch_profile_set_name(editor->profile, name);
	launch_profile_set_command(editor->profile, text_of(editor->command));
	launch_profile_set_args(editor->profile, (const gchar * const *)args);
	launch_profile_set_env(editor->profile, (const gchar * const *)env);
	launch_profile_set_wrappers(editor->profile, (const gchar * const *)wrappers->pdata);
	launch_profile_set_runner(editor->profile, text_of(editor->runner));
	launch_profile_set_gpu(editor->profile, adw_switch_row_get_active(ADW_SWITCH_ROW(editor->gpu)) ? "dgpu" : "");
	launch_profile_set_sandbox(editor->profile, text_of(editor->sandbox));
	launch_profile_set_working_dir(editor->profile, text_of(editor->cwd));
	launch_profile_set_pre_launch(editor->profile, text_of(editor->pre));
	launch_profile_set_post_exit(editor->profile, text_of(editor->post));
	launch_profile_set_provider_data(editor->profile, text_of(editor->provider_data));
	return TRUE;
}

/* the command these fields run, or why they do not */
static void
update_preview(
	Editor *editor
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchCommand) command = NULL;
	g_autofree gchar *line = NULL;

	if (apply_fields(editor, &error))
		command = launch_service_build_command(editor->service, editor->item, editor->profile, &error);
	if (command != NULL)
	{
		line = launch_command_to_string(command);
		gtk_label_set_text(editor->preview, line);
		gtk_widget_remove_css_class(GTK_WIDGET(editor->preview), "error");
	}
	else
	{
		gtk_label_set_text(editor->preview, error->message);
		gtk_widget_add_css_class(GTK_WIDGET(editor->preview), "error");
	}
}

static void
on_field_changed(
	GObject    *object,
	GParamSpec *pspec,
	gpointer    user_data
){
	(void)object;
	(void)pspec;
	update_preview(user_data);
}

static void
problem(
	Editor      *editor,
	const gchar *message
){
	gtk_label_set_text(editor->problem, message);
	gtk_widget_set_visible(GTK_WIDGET(editor->problem), message != NULL);
}

static void
on_save(
	GtkButton *button,
	gpointer   user_data
){
	Editor *editor = user_data;
	g_autoptr(GError) error = NULL;

	(void)button;
	if (!apply_fields(editor, &error) ||
	    !launch_library_save_profile(editor->library, launch_item_get_id(editor->item), editor->profile, &error))
	{
		problem(editor, error->message);
		return;
	}
	if (editor->window != NULL)
		launch_gtk_window_toast(editor->window, editor->is_new ? "Profile added" : "Profile saved");
	adw_dialog_close(editor->dialog);
}

static void
on_make_default(
	GtkButton *button,
	gpointer   user_data
){
	Editor *editor = user_data;
	g_autoptr(GError) error = NULL;

	(void)button;
	if (!launch_library_set_default_profile(editor->library, launch_profile_get_id(editor->profile), &error))
	{
		problem(editor, error->message);
		return;
	}
	if (editor->window != NULL)
		launch_gtk_window_toast(editor->window, "Default profile changed");
	adw_dialog_close(editor->dialog);
}

static void
on_delete_response(
	AdwAlertDialog *alert,
	const gchar    *response,
	gpointer        user_data
){
	Editor *editor = user_data;
	g_autoptr(GError) error = NULL;

	(void)alert;
	if (g_strcmp0(response, "delete") != 0)
		return;
	if (!launch_library_remove_profile(editor->library, launch_profile_get_id(editor->profile), &error))
	{
		problem(editor, error->message);
		return;
	}
	if (editor->window != NULL)
		launch_gtk_window_toast(editor->window, "Profile deleted");
	adw_dialog_close(editor->dialog);
}

static void
on_delete(
	GtkButton *button,
	gpointer   user_data
){
	Editor *editor = user_data;
	AdwDialog *alert;
	g_autofree gchar *body = g_strdup_printf("\"%s\" and its settings are removed. Sessions launched with it stay "
	                                         "in the history.", launch_profile_get_name(editor->profile));

	(void)button;
	alert = adw_alert_dialog_new("Delete this profile?", body);
	adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(alert), "cancel", "Cancel", "delete", "Delete", NULL);
	adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(alert), "delete", ADW_RESPONSE_DESTRUCTIVE);
	adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(alert), "cancel");
	g_signal_connect(alert, "response", G_CALLBACK(on_delete_response), editor);
	adw_dialog_present(alert, GTK_WIDGET(editor->dialog));
}

/* an entry row with a value and a hint */
static GtkWidget *
entry_row(
	Editor      *editor,
	GtkWidget   *group,
	const gchar *title,
	const gchar *value
){
	GtkWidget *row = adw_entry_row_new();

	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
	gtk_editable_set_text(GTK_EDITABLE(row), value != NULL ? value : "");
	g_signal_connect(row, "notify::text", G_CALLBACK(on_field_changed), editor);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), row);
	return row;
}

static GtkWidget *
group(
	GtkWidget   *page,
	const gchar *title,
	const gchar *description
){
	GtkWidget *g = adw_preferences_group_new();

	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(g), title);
	if (description != NULL)
		adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(g), description);
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(g));
	return g;
}

/**
 * launch_gtk_profile_editor_present:
 * @window: the main window
 * @item: the item the profile belongs to
 * @profile: (nullable): the profile to edit, or %NULL for a new one
 *
 * Opens the profile editor over @window.
 */
void
launch_gtk_profile_editor_present(
	LaunchGtkWindow *window,
	LaunchItem      *item,
	LaunchProfile   *profile
){
	LaunchApp *app = launch_gtk_window_get_app(window);
	Editor *editor = g_new0(Editor, 1);
	g_autofree gchar *args = NULL;
	g_autofree gchar *env = NULL;
	g_autofree gchar *wrappers = NULL;
	const gchar *via_title = "";
	GtkWidget *toolbar;
	GtkWidget *header;
	GtkWidget *page;
	GtkWidget *g;
	GtkWidget *save;
	GtkWidget *buttons;
	GtkWidget *content;
	GtkWidget *row;

	editor->window = window;
	g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&editor->window);
	editor->library = launch_app_get_library(app);
	editor->service = launch_app_get_service(app);
	editor->item = g_object_ref(item);
	editor->is_new = profile == NULL;
	editor->profile = profile != NULL ? launch_profile_copy(profile) : launch_profile_new("New profile");
	if (*launch_profile_get_via_item(editor->profile) != '\0')
	{
		LaunchItem *via = launch_library_get_item_by_id(editor->library, launch_profile_get_via_item(editor->profile));

		via_title = via != NULL ? launch_item_get_title(via) : launch_profile_get_via_item(editor->profile);
	}
	args = join_words(launch_profile_get_args(editor->profile));
	env = join_words(launch_profile_get_env(editor->profile));
	wrappers = g_strjoinv("; ", (gchar **)launch_profile_get_wrappers(editor->profile));

	editor->dialog = adw_dialog_new();
	adw_dialog_set_title(editor->dialog, editor->is_new ? "New profile" : "Edit profile");
	adw_dialog_set_content_width(editor->dialog, 640);
	adw_dialog_set_content_height(editor->dialog, 760);
	g_object_set_data_full(G_OBJECT(editor->dialog), "editor", editor, editor_free);

	page = adw_preferences_page_new();

	/* what it runs */
	g = group(page, launch_item_get_title(item), "Leave a field empty to keep the provider's behaviour.");
	editor->name = entry_row(editor, g, "Name", launch_profile_get_name(editor->profile));
	editor->command = entry_row(editor, g, "Command (replaces the provider's)", launch_profile_get_command(editor->profile));
	editor->args = entry_row(editor, g, "Extra arguments (shell words)", args);
	editor->env = entry_row(editor, g, "Environment (KEY=VALUE …)", env);
	editor->cwd = entry_row(editor, g, "Working directory", launch_profile_get_working_dir(editor->profile));

	/* how it runs */
	g = group(page, "Wrappers and runners",
	          "Wrappers run outermost first, separated by ';' — gamemoderun; mangohud; gamescope -W 2560 -H 1440 -f");
	editor->wrappers = entry_row(editor, g, "Wrappers", wrappers);
	editor->runner = entry_row(editor, g, "Runner (wine, wine:NAME, proton:NAME, umu:PROTON)",
	                           launch_profile_get_runner(editor->profile));
	editor->sandbox = entry_row(editor, g, "Sandbox (nonet, firejail, bwrap:ARGS)", launch_profile_get_sandbox(editor->profile));
	editor->gpu = adw_switch_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(editor->gpu), "Run on the discrete GPU");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(editor->gpu), "DRI_PRIME and the NVIDIA offload variables");
	adw_switch_row_set_active(ADW_SWITCH_ROW(editor->gpu), g_strcmp0(launch_profile_get_gpu(editor->profile), "dgpu") == 0);
	g_signal_connect(editor->gpu, "notify::active", G_CALLBACK(on_field_changed), editor);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), editor->gpu);
	editor->via = entry_row(editor, g, "Launch through (an emulator item)", via_title);

	/* around it */
	g = group(page, "Hooks and provider options", NULL);
	editor->pre = entry_row(editor, g, "Before launching (shell)", launch_profile_get_pre_launch(editor->profile));
	editor->post = entry_row(editor, g, "After it exits (shell)", launch_profile_get_post_exit(editor->profile));
	editor->provider_data = entry_row(editor, g, "Provider options", launch_profile_get_provider_data(editor->profile));

	/* the result */
	g = group(page, "Command", NULL);
	row = gtk_label_new(NULL);
	editor->preview = GTK_LABEL(row);
	gtk_label_set_wrap(editor->preview, TRUE);
	gtk_label_set_wrap_mode(editor->preview, PANGO_WRAP_WORD_CHAR);
	gtk_label_set_selectable(editor->preview, TRUE);
	gtk_label_set_xalign(editor->preview, 0);
	gtk_widget_add_css_class(row, "monospace");
	gtk_widget_add_css_class(row, "launch-command-preview");
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), row);

	row = gtk_label_new(NULL);
	editor->problem = GTK_LABEL(row);
	gtk_label_set_wrap(editor->problem, TRUE);
	gtk_widget_add_css_class(row, "error");
	gtk_widget_set_visible(row, FALSE);
	gtk_widget_set_margin_top(row, 12);

	buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	gtk_widget_set_halign(buttons, GTK_ALIGN_CENTER);
	gtk_widget_set_margin_top(buttons, 12);
	gtk_widget_set_margin_bottom(buttons, 18);
	if (!editor->is_new)
	{
		GtkWidget *remove = gtk_button_new_with_label("Delete");
		GtkWidget *make_default = gtk_button_new_with_label("Make default");

		gtk_widget_add_css_class(remove, "destructive-action");
		gtk_widget_add_css_class(remove, "pill");
		gtk_widget_add_css_class(make_default, "pill");
		gtk_widget_set_sensitive(make_default, !launch_profile_get_is_default(editor->profile));
		gtk_widget_set_sensitive(remove, !launch_profile_get_is_default(editor->profile));
		g_signal_connect(remove, "clicked", G_CALLBACK(on_delete), editor);
		g_signal_connect(make_default, "clicked", G_CALLBACK(on_make_default), editor);
		gtk_box_append(GTK_BOX(buttons), remove);
		gtk_box_append(GTK_BOX(buttons), make_default);
	}

	content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_set_vexpand(page, TRUE);
	gtk_box_append(GTK_BOX(content), page);
	gtk_box_append(GTK_BOX(content), row);
	gtk_box_append(GTK_BOX(content), buttons);

	header = adw_header_bar_new();
	adw_header_bar_set_show_end_title_buttons(ADW_HEADER_BAR(header), FALSE);
	adw_header_bar_set_show_start_title_buttons(ADW_HEADER_BAR(header), FALSE);
	{
		GtkWidget *cancel = gtk_button_new_with_label("Cancel");

		g_signal_connect_swapped(cancel, "clicked", G_CALLBACK(adw_dialog_close), editor->dialog);
		adw_header_bar_pack_start(ADW_HEADER_BAR(header), cancel);
	}
	save = gtk_button_new_with_label(editor->is_new ? "Add" : "Save");
	gtk_widget_add_css_class(save, "suggested-action");
	g_signal_connect(save, "clicked", G_CALLBACK(on_save), editor);
	adw_header_bar_pack_end(ADW_HEADER_BAR(header), save);

	toolbar = adw_toolbar_view_new();
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), header);
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), content);
	adw_dialog_set_child(editor->dialog, toolbar);
	adw_dialog_set_default_widget(editor->dialog, save);

	update_preview(editor);
	adw_dialog_present(editor->dialog, GTK_WIDGET(window));
}

/* -- session logs ------------------------------------------------------------------------ */

/* the last 256 KiB of a log: enough for a crash, never a huge read */
#define LOG_TAIL_BYTES (256 * 1024)

/**
 * launch_gtk_log_viewer_present:
 * @window: the main window
 * @title: what the log belongs to
 * @path: the log file
 *
 * Shows the end of a session's output log.
 */
void
launch_gtk_log_viewer_present(
	LaunchGtkWindow *window,
	const gchar     *title,
	const gchar     *path
){
	g_autofree gchar *contents = NULL;
	g_autofree gchar *shown = NULL;
	g_autoptr(GError) error = NULL;
	GtkWidget *text;
	GtkWidget *scroller;
	GtkWidget *toolbar;
	GtkWidget *header;
	AdwDialog *dialog;
	gsize length;

	if (!g_file_get_contents(path, &contents, &length, &error))
	{
		launch_gtk_window_toast(window, error->message);
		return;
	}
	if (length > LOG_TAIL_BYTES)
	{
		const gchar *start = contents + length - LOG_TAIL_BYTES;
		const gchar *newline = strchr(start, '\n');

		shown = g_strdup_printf("… (the last %u KiB)\n%s", LOG_TAIL_BYTES / 1024, newline != NULL ? newline + 1 : start);
	}
	else
		shown = g_strdup(length > 0 ? contents : "(no output)");
	if (!g_utf8_validate(shown, -1, NULL))
	{
		gchar *valid = g_utf8_make_valid(shown, -1);

		g_free(shown);
		shown = valid;
	}

	text = gtk_text_view_new();
	gtk_text_view_set_editable(GTK_TEXT_VIEW(text), FALSE);
	gtk_text_view_set_monospace(GTK_TEXT_VIEW(text), TRUE);
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(text), GTK_WRAP_WORD_CHAR);
	gtk_text_view_set_left_margin(GTK_TEXT_VIEW(text), 12);
	gtk_text_view_set_right_margin(GTK_TEXT_VIEW(text), 12);
	gtk_text_view_set_top_margin(GTK_TEXT_VIEW(text), 12);
	gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(text), 12);
	gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(text)), shown, -1);
	scroller = gtk_scrolled_window_new();
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), text);
	gtk_widget_set_vexpand(scroller, TRUE);

	header = adw_header_bar_new();
	toolbar = adw_toolbar_view_new();
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), header);
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), scroller);
	dialog = adw_dialog_new();
	adw_dialog_set_title(dialog, title);
	adw_dialog_set_content_width(dialog, 900);
	adw_dialog_set_content_height(dialog, 640);
	adw_dialog_set_child(dialog, toolbar);
	adw_dialog_present(dialog, GTK_WIDGET(window));

	/* open at the end, where a crash is */
	{
		GtkTextIter end;
		GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(text));
		GtkTextMark *mark;

		gtk_text_buffer_get_end_iter(buffer, &end);
		mark = gtk_text_buffer_create_mark(buffer, NULL, &end, FALSE);
		gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(text), mark, 0.0, FALSE, 0.0, 1.0);
	}
}

/* -- media ------------------------------------------------------------------------------- */

/**
 * launch_gtk_image_viewer_present:
 * @window: the main window
 * @title: a title
 * @path: an image file
 *
 * Shows one image (a screenshot, the hero art) as large as the window allows.
 */
void
launch_gtk_image_viewer_present(
	LaunchGtkWindow *window,
	const gchar     *title,
	const gchar     *path
){
	GtkWidget *picture = gtk_picture_new_for_filename(path);
	GtkWidget *toolbar = adw_toolbar_view_new();
	AdwDialog *dialog = adw_dialog_new();

	gtk_picture_set_content_fit(GTK_PICTURE(picture), GTK_CONTENT_FIT_CONTAIN);
	gtk_widget_add_css_class(picture, "launch-media-full");
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), adw_header_bar_new());
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), picture);
	adw_dialog_set_title(dialog, title);
	adw_dialog_set_content_width(dialog, 1280);
	adw_dialog_set_content_height(dialog, 800);
	adw_dialog_set_child(dialog, toolbar);
	adw_dialog_present(dialog, GTK_WIDGET(window));
}
