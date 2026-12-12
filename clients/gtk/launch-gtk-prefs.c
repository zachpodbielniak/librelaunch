/* launch-gtk-prefs.c - preferences, generated from the option schema
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Every option has a row: a switch, a spin button, a choice, or a text
 * field, built from its schema row (type, bounds, choices, doc).  Rows
 * call the config setters, which validate; the window saves the YAML file
 * (comments kept) after every change.  Options flagged security-relevant
 * ask first.
 */

#include <string.h>
#include "launch-gtk-private.h"

typedef struct
{
	LaunchGtkWindow  *window;
	LaunchConfig     *config;
	AdwDialog        *dialog;
	gboolean          reverting;
} Prefs;

/* "card_size" -> "Card size" */
static gchar *
humanize(
	const gchar *key
){
	const gchar *leaf;
	gchar *text;

	leaf = strrchr(key, '.');
	leaf = leaf != NULL ? leaf + 1 : key;
	text = g_strdelimit(g_strdup(leaf), "_", ' ');
	text[0] = g_ascii_toupper(text[0]);
	return text;
}

/* the first line of a doc string, markup-escaped */
static gchar *
doc_line(
	const gchar *doc
){
	g_auto(GStrv) lines = g_strsplit(doc, "\n", 2);

	return g_markup_escape_text(lines[0] != NULL ? lines[0] : "", -1);
}

static void
report(
	Prefs  *prefs,
	GError *error
){
	adw_preferences_dialog_add_toast(ADW_PREFERENCES_DIALOG(prefs->dialog), adw_toast_new(error->message));
}

/* tells the user when a saved change only applies after a restart */
static void
restart_notice(
	Prefs       *prefs,
	const gchar *key
){
	const LaunchConfigOption *option;

	option = launch_config_schema_lookup(key);
	if (option != NULL && (option->flags & LAUNCH_CONFIG_FLAG_RESTART))
		adw_preferences_dialog_add_toast(ADW_PREFERENCES_DIALOG(prefs->dialog),
		                                 adw_toast_new("Saved; restart librelaunch for this to take effect"));
}

/* -- confirming security-relevant changes ------------------------------------ */

typedef struct
{
	Prefs     *prefs;
	gchar     *key;
	gchar     *value;     /* as text, for launch_config_set_from_text() */
	GtkWidget *row;
} Pending;

static void
pending_free(
	Pending *pending
){
	g_free(pending->key);
	g_free(pending->value);
	g_object_unref(pending->row);
	g_free(pending);
}

/* puts @row back to the stored value of @key */
static void
revert_row(
	Prefs       *prefs,
	GtkWidget   *row,
	const gchar *key
){
	g_autofree gchar *text = launch_config_get_value_text(prefs->config, key);

	prefs->reverting = TRUE;
	if (ADW_IS_SWITCH_ROW(row))
		adw_switch_row_set_active(ADW_SWITCH_ROW(row), g_strcmp0(text, "true") == 0);
	else if (ADW_IS_ENTRY_ROW(row))
		gtk_editable_set_text(GTK_EDITABLE(row), text);
	prefs->reverting = FALSE;
}

static void
on_confirm_response(
	AdwAlertDialog *dialog,
	const gchar    *response,
	gpointer        user_data
){
	Pending *pending;
	g_autoptr(GError) error = NULL;

	(void)dialog;
	pending = user_data;
	if (g_strcmp0(response, "change") == 0)
	{
		if (!launch_config_set_from_text(pending->prefs->config, pending->key, pending->value, &error))
		{
			report(pending->prefs, error);
			revert_row(pending->prefs, pending->row, pending->key);
		}
		else
			restart_notice(pending->prefs, pending->key);
	}
	else
		revert_row(pending->prefs, pending->row, pending->key);
	pending_free(pending);
}

/* applies @value to @key, asking first when the option is security-relevant */
static void
apply(
	Prefs       *prefs,
	GtkWidget   *row,
	const gchar *key,
	const gchar *value
){
	g_autoptr(GError) error = NULL;

	if (prefs->reverting)
		return;
	if (launch_config_needs_confirmation(key))
	{
		Pending *pending;
		AdwDialog *confirm;
		g_autofree gchar *body = g_strdup_printf("Changing %s changes which plugins run or what they may do.", key);

		pending = g_new0(Pending, 1);
		pending->prefs = prefs;
		pending->key = g_strdup(key);
		pending->value = g_strdup(value);
		pending->row = g_object_ref(row);
		confirm = adw_alert_dialog_new("Change a security setting?", body);
		adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(confirm), "cancel", "Cancel", "change", "Change", NULL);
		adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(confirm), "change", ADW_RESPONSE_DESTRUCTIVE);
		g_signal_connect(confirm, "response", G_CALLBACK(on_confirm_response), pending);
		adw_dialog_present(confirm, GTK_WIDGET(prefs->dialog));
		return;
	}
	if (!launch_config_set_from_text(prefs->config, key, value, &error))
	{
		report(prefs, error);
		revert_row(prefs, row, key);
		return;
	}
	restart_notice(prefs, key);
}

/* -- rows -------------------------------------------------------------------- */

static void
on_switch(
	GObject    *row,
	GParamSpec *pspec,
	gpointer    user_data
){
	(void)pspec;
	apply(user_data, GTK_WIDGET(row), g_object_get_data(row, "key"),
	      adw_switch_row_get_active(ADW_SWITCH_ROW(row)) ? "true" : "false");
}

static void
on_spin(
	GObject    *row,
	GParamSpec *pspec,
	gpointer    user_data
){
	g_autofree gchar *text = NULL;

	(void)pspec;
	text = g_strdup_printf("%d", (gint)adw_spin_row_get_value(ADW_SPIN_ROW(row)));
	apply(user_data, GTK_WIDGET(row), g_object_get_data(row, "key"), text);
}

static void
on_combo(
	GObject    *row,
	GParamSpec *pspec,
	gpointer    user_data
){
	GtkStringObject *selected;

	(void)pspec;
	selected = adw_combo_row_get_selected_item(ADW_COMBO_ROW(row));
	if (selected != NULL)
		apply(user_data, GTK_WIDGET(row), g_object_get_data(row, "key"), gtk_string_object_get_string(selected));
}

static void
on_entry_apply(
	AdwEntryRow *row,
	gpointer     user_data
){
	apply(user_data, GTK_WIDGET(row), g_object_get_data(G_OBJECT(row), "key"), gtk_editable_get_text(GTK_EDITABLE(row)));
}

/* a choice row over @choices, selecting @current */
static GtkWidget *
combo_row(
	const gchar * const *choices,
	const gchar         *current
){
	GtkStringList *model;
	GtkWidget *row;
	guint i;
	guint selected;

	model = gtk_string_list_new(choices);
	row = adw_combo_row_new();
	adw_combo_row_set_model(ADW_COMBO_ROW(row), G_LIST_MODEL(model));
	selected = 0;
	for (i = 0; choices[i] != NULL; i++)
	{
		if (g_strcmp0(choices[i], current) == 0)
			selected = i;
	}
	adw_combo_row_set_selected(ADW_COMBO_ROW(row), selected);
	g_object_unref(model);
	return row;
}

/* one option's row */
static GtkWidget *
option_row(
	Prefs                    *prefs,
	const LaunchConfigOption *opt
){
	g_autofree gchar *title = humanize(opt->key);
	g_autofree gchar *subtitle = doc_line(opt->doc);
	g_autofree gchar *text = launch_config_get_value_text(prefs->config, opt->key);
	GtkWidget *row;

	switch (opt->type)
	{
	case LAUNCH_CONFIG_TYPE_BOOLEAN:
		row = adw_switch_row_new();
		adw_switch_row_set_active(ADW_SWITCH_ROW(row), g_strcmp0(text, "true") == 0);
		g_signal_connect(row, "notify::active", G_CALLBACK(on_switch), prefs);
		break;
	case LAUNCH_CONFIG_TYPE_INT:
		row = adw_spin_row_new_with_range(opt->min, MIN(opt->max, 1000000000), 1);
		adw_spin_row_set_value(ADW_SPIN_ROW(row), g_ascii_strtod(text, NULL));
		g_signal_connect(row, "notify::value", G_CALLBACK(on_spin), prefs);
		break;
	case LAUNCH_CONFIG_TYPE_ENUM:
		{
			g_auto(GStrv) choices = g_strsplit(opt->choices, "|", -1);

			row = combo_row((const gchar * const *)choices, text);
			g_signal_connect(row, "notify::selected", G_CALLBACK(on_combo), prefs);
		}
		break;
	default:
		if (g_strcmp0(opt->key, "ui.theme") == 0)
		{
			g_auto(GStrv) themes = launch_theme_list();

			row = combo_row((const gchar * const *)themes, text);
			g_signal_connect(row, "notify::selected", G_CALLBACK(on_combo), prefs);
			break;
		}
		row = adw_entry_row_new();
		gtk_editable_set_text(GTK_EDITABLE(row), text);
		adw_entry_row_set_show_apply_button(ADW_ENTRY_ROW(row), TRUE);
		g_signal_connect(row, "apply", G_CALLBACK(on_entry_apply), prefs);
		break;
	}
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
	if (ADW_IS_ACTION_ROW(row))
		adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle);
	else
		gtk_widget_set_tooltip_text(row, opt->doc);
	g_object_set_data_full(G_OBJECT(row), "key", g_strdup(opt->key), g_free);
	return row;
}

/* which page a section's options go on */
static const gchar *
page_of(
	const gchar *key
){
	if (g_str_has_prefix(key, "ui"))
		return "appearance";
	if (g_str_has_prefix(key, "keys") || g_str_has_prefix(key, "gamepad"))
		return "keyboard";
	if (g_str_has_prefix(key, "saves"))
		return "saves";
	if (g_str_has_prefix(key, "gowl"))
		return "desktop";
	if (g_str_has_prefix(key, "media"))
		return "media";
	if (g_str_has_prefix(key, "library") || g_str_has_prefix(key, "providers"))
		return "library";
	if (g_str_has_prefix(key, "launch"))
		return "launching";
	if (g_str_has_prefix(key, "plugins"))
		return "plugins";
	return "advanced";
}

/* the Media page's button: the servers dialog, over the window */
static void
on_manage_servers(
	AdwButtonRow *row,
	gpointer      user_data
){
	Prefs *prefs = user_data;
	LaunchGtkWindow *window = prefs->window;

	(void)row;
	adw_dialog_close(prefs->dialog);
	launch_gtk_media_servers_present(window);
}

void
launch_gtk_prefs_present(
	LaunchGtkWindow *window
){
	static const struct { const gchar *id; const gchar *title; const gchar *icon; } pages[] = {
		{ "appearance", "Appearance", "applications-graphics-symbolic" },
		{ "keyboard", "Keys and controllers", "input-keyboard-symbolic" },
		{ "library", "Library", "view-grid-symbolic" },
		{ "launching", "Launching", "media-playback-start-symbolic" },
		{ "saves", "Save games", "document-save-symbolic" },
		{ "desktop", "Desktop", "video-display-symbolic" },
		{ "media", "Media servers", "video-x-generic-symbolic" },
		{ "plugins", "Plugins", "application-x-addon-symbolic" },
		{ "advanced", "Advanced", "preferences-other-symbolic" },
	};
	const LaunchConfigOption *options;
	GHashTable *page_widgets;
	AdwPreferencesGroup *group;
	Prefs *prefs;
	guint n;
	guint i;

	prefs = g_new0(Prefs, 1);
	prefs->window = window;
	prefs->config = launch_app_get_config(launch_gtk_window_get_app(window));
	prefs->dialog = adw_preferences_dialog_new();
	adw_dialog_set_title(prefs->dialog, "Preferences");
	adw_preferences_dialog_set_search_enabled(ADW_PREFERENCES_DIALOG(prefs->dialog), TRUE);
	g_object_set_data_full(G_OBJECT(prefs->dialog), "prefs", prefs, g_free);

	page_widgets = g_hash_table_new(g_str_hash, g_str_equal);
	for (i = 0; i < G_N_ELEMENTS(pages); i++)
	{
		GtkWidget *page = adw_preferences_page_new();

		adw_preferences_page_set_title(ADW_PREFERENCES_PAGE(page), pages[i].title);
		adw_preferences_page_set_icon_name(ADW_PREFERENCES_PAGE(page), pages[i].icon);
		adw_preferences_dialog_add(ADW_PREFERENCES_DIALOG(prefs->dialog), ADW_PREFERENCES_PAGE(page));
		g_hash_table_insert(page_widgets, (gpointer)pages[i].id, page);
	}

	/* a group per section, a row per option, in schema order */
	group = NULL;
	options = launch_config_schema_get_options(&n);
	for (i = 0; i < n; i++)
	{
		const LaunchConfigOption *opt = &options[i];

		if (opt->type == LAUNCH_CONFIG_TYPE_SECTION)
		{
			g_autofree gchar *title = humanize(opt->key);
			g_autofree gchar *description = doc_line(opt->doc);

			/* "providers" itself is only a parent of the provider groups */
			if (g_strcmp0(opt->key, "providers") == 0)
				continue;
			group = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
			adw_preferences_group_set_title(group, title);
			adw_preferences_group_set_description(group, description);
			adw_preferences_page_add(g_hash_table_lookup(page_widgets, page_of(opt->key)), group);
			continue;
		}
		if (group != NULL)
			adw_preferences_group_add(group, option_row(prefs, opt));
	}

	/* the servers themselves live in the library, not the configuration */
	{
		GtkWidget *servers = adw_preferences_group_new();
		GtkWidget *row = adw_button_row_new();

		adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(servers), "Servers");
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), "Add, sync and remove servers…");
		adw_button_row_set_end_icon_name(ADW_BUTTON_ROW(row), "go-next-symbolic");
		g_signal_connect(row, "activated", G_CALLBACK(on_manage_servers), prefs);
		adw_preferences_group_add(ADW_PREFERENCES_GROUP(servers), row);
		adw_preferences_page_add(g_hash_table_lookup(page_widgets, "media"), ADW_PREFERENCES_GROUP(servers));
	}
	g_hash_table_unref(page_widgets);
	adw_dialog_present(prefs->dialog, GTK_WIDGET(window));
}
