/* launch-gtk-welcome.c - the welcome screen: getting a library going
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Shown once, at the first start of an empty library (`ui.welcome`), and
 * any time from M-x welcome.  One page of what to set up first:
 *
 *  - where your games and apps are: every scanning provider with a
 *    switch (`providers.ID.enabled`) and whether it is available on this
 *    computer (launch_provider_is_available(): Steam installed, flatpak
 *    present...), so the ones found can be kept and the rest turned off;
 *  - your media servers (the Media servers dialog), your own items (the
 *    Add item dialog), the key profile (doom, emacs, vim);
 *  - a SteamGridDB key for covers, stored with launch_secret_store().
 *
 * "Scan and start" saves the configuration, scans what is switched on
 * and turns `ui.welcome` off; closing the dialog also turns it off (the
 * screen never comes back by itself).
 */

#include "launch-gtk-private.h"

typedef struct
{
	LaunchGtkWindow *window;   /* weak */
	LaunchConfig    *config;
	LaunchService   *service;
	AdwDialog       *dialog;
	GtkWidget       *key;
	gboolean         scan;     /* "Scan and start" was pressed */
} Welcome;

static void
welcome_free(
	gpointer data
){
	Welcome *welcome = data;

	if (welcome->window != NULL)
		g_object_remove_weak_pointer(G_OBJECT(welcome->window), (gpointer *)&welcome->window);
	g_free(welcome);
}

static void
on_saved(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GError) error = NULL;

	(void)user_data;
	if (!launch_config_save_finish(LAUNCH_CONFIG(source), result, &error))
		g_warning("welcome: could not save the configuration: %s", error->message);
}

/* closing, by any means: never again by itself; scan when asked */
static void
on_closed(
	AdwDialog *dialog,
	gpointer   user_data
){
	Welcome *welcome = user_data;

	(void)dialog;
	launch_config_set_boolean(welcome->config, "ui.welcome", FALSE, NULL);
	launch_config_save_async(welcome->config, NULL, on_saved, NULL);
	if (welcome->scan && welcome->window != NULL)
		launch_gtk_window_run_command(welcome->window, "scan-library");
}

/* a provider switch: its providers.ID.enabled */
static void
on_provider_toggled(
	GObject    *row,
	GParamSpec *pspec,
	gpointer    user_data
){
	Welcome *welcome = user_data;
	g_autofree gchar *key = g_strdup_printf("providers.%s.enabled",
	                                        (const gchar *)g_object_get_data(row, "provider-id"));

	(void)pspec;
	launch_config_set_boolean(welcome->config, key, adw_switch_row_get_active(ADW_SWITCH_ROW(row)), NULL);
}

static void
on_keys_changed(
	GObject    *row,
	GParamSpec *pspec,
	gpointer    user_data
){
	Welcome *welcome = user_data;
	static const gchar * const profiles[] = { "doom", "emacs", "vim" };
	guint selected = adw_combo_row_get_selected(ADW_COMBO_ROW(row));

	(void)pspec;
	if (selected < G_N_ELEMENTS(profiles))
		launch_config_set_string(welcome->config, "keys.profile", profiles[selected], NULL);
}

/* a row that runs a window command, the dialog staying open behind it */
static void
on_command_row(
	AdwActionRow *row,
	gpointer      user_data
){
	Welcome *welcome = user_data;

	if (welcome->window != NULL)
		launch_gtk_window_run_command(welcome->window, g_object_get_data(G_OBJECT(row), "command"));
}

static GtkWidget *
command_row(
	Welcome     *welcome,
	GtkWidget   *group,
	const gchar *icon,
	const gchar *title,
	const gchar *subtitle,
	const gchar *command
){
	GtkWidget *row = adw_action_row_new();

	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle);
	adw_action_row_add_prefix(ADW_ACTION_ROW(row), gtk_image_new_from_icon_name(icon));
	adw_action_row_add_suffix(ADW_ACTION_ROW(row), gtk_image_new_from_icon_name("go-next-symbolic"));
	gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), TRUE);
	g_object_set_data_full(G_OBJECT(row), "command", g_strdup(command), g_free);
	g_signal_connect(row, "activated", G_CALLBACK(on_command_row), welcome);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), row);
	return row;
}

static void
on_key_save(
	GtkButton *button,
	gpointer   user_data
){
	Welcome *welcome = user_data;
	g_autofree gchar *key = g_strstrip(g_strdup(gtk_editable_get_text(GTK_EDITABLE(welcome->key))));
	g_autoptr(GError) error = NULL;

	(void)button;
	if (*key == '\0' || welcome->window == NULL)
		return;
	if (!launch_secret_store("steamgriddb", key, NULL, &error))
		launch_gtk_window_toast(welcome->window, error->message);
	else
	{
		gtk_editable_set_text(GTK_EDITABLE(welcome->key), "");
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(welcome->key), "SteamGridDB API key (saved)");
		launch_gtk_window_toast(welcome->window, "SteamGridDB key saved");
	}
}

static void
on_start(
	GtkButton *button,
	gpointer   user_data
){
	Welcome *welcome = user_data;

	(void)button;
	welcome->scan = TRUE;
	adw_dialog_close(welcome->dialog);
}

/* every scanning provider, with its switch and whether it is here */
static void
add_providers(
	Welcome   *welcome,
	GtkWidget *group
){
	GListModel *providers = launch_provider_registry_list(launch_service_get_providers(welcome->service));
	guint i;

	for (i = 0; i < g_list_model_get_n_items(providers); i++)
	{
		g_autoptr(LaunchProvider) provider = g_list_model_get_item(providers, i);
		g_autoptr(GError) why = NULL;
		g_autofree gchar *key = g_strdup_printf("providers.%s.enabled", launch_provider_get_id(provider));
		gboolean available;
		GtkWidget *row;

		/* only what scans and has a switch (not media servers, not plugins' own) */
		if (!LAUNCH_IS_IMPORTER(provider) || launch_config_schema_lookup(key) == NULL)
			continue;
		available = launch_provider_is_available(provider, &why);
		row = adw_switch_row_new();
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), launch_provider_get_name(provider));
		adw_action_row_set_subtitle(ADW_ACTION_ROW(row), available ? "Found on this computer"
		                                                           : why != NULL ? why->message : "Not found");
		adw_switch_row_set_active(ADW_SWITCH_ROW(row), launch_config_get_boolean(welcome->config, key));
		if (!available)
			gtk_widget_add_css_class(row, "dim-label");
		g_object_set_data_full(G_OBJECT(row), "provider-id", g_strdup(launch_provider_get_id(provider)), g_free);
		g_signal_connect(row, "notify::active", G_CALLBACK(on_provider_toggled), welcome);
		adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), row);
	}
}

/**
 * launch_gtk_welcome_present:
 * @window: the main window
 *
 * Opens the welcome screen over @window.
 */
void
launch_gtk_welcome_present(
	LaunchGtkWindow *window
){
	LaunchApp *app = launch_gtk_window_get_app(window);
	Welcome *welcome = g_new0(Welcome, 1);
	static const gchar * const profiles[] = { "Doom (Space leader, vim keys)", "Emacs (C-x, C-c chords)", "Vim", NULL };
	GtkWidget *toolbar;
	GtkWidget *header;
	GtkWidget *page;
	GtkWidget *group;
	GtkWidget *row;
	GtkWidget *start;
	GtkWidget *save;
	GtkWidget *content;
	const gchar *profile;

	welcome->window = window;
	g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&welcome->window);
	welcome->config = launch_app_get_config(app);
	welcome->service = launch_app_get_service(app);

	welcome->dialog = adw_dialog_new();
	adw_dialog_set_title(welcome->dialog, "Welcome to librelaunch");
	adw_dialog_set_content_width(welcome->dialog, 680);
	adw_dialog_set_content_height(welcome->dialog, 780);
	g_object_set_data_full(G_OBJECT(welcome->dialog), "welcome", welcome, welcome_free);

	page = adw_preferences_page_new();
	adw_preferences_page_set_description(ADW_PREFERENCES_PAGE(page),
	                                     "Your games, apps and media in one place. Choose where to look, then scan; "
	                                     "everything here is also in Preferences later.");

	/* where your games and apps are */
	group = adw_preferences_group_new();
	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(group), "Where your games and apps are");
	adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(group),
	                                      "Each is scanned when switched on. Turn off what you do not use.");
	add_providers(welcome, group);
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(group));

	/* more to add */
	group = adw_preferences_group_new();
	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(group), "More to add");
	command_row(welcome, group, "network-server-symbolic", "Media servers",
	            "Movies, shows and music from Jellyfin or Plex", "media-servers");
	command_row(welcome, group, "list-add-symbolic", "Your own items",
	            "A program, script or game the scans do not find, or a link", "add-item");
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(group));

	/* how it looks and feels */
	group = adw_preferences_group_new();
	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(group), "Keys and covers");
	row = adw_combo_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), "Keyboard");
	{
		g_autoptr(GtkStringList) model = gtk_string_list_new(profiles);

		adw_combo_row_set_model(ADW_COMBO_ROW(row), G_LIST_MODEL(model));
	}
	profile = welcome->config->keys.profile;
	adw_combo_row_set_selected(ADW_COMBO_ROW(row), g_strcmp0(profile, "emacs") == 0 ? 1
	                                               : g_strcmp0(profile, "vim") == 0 ? 2 : 0);
	g_signal_connect(row, "notify::selected", G_CALLBACK(on_keys_changed), welcome);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), row);
	welcome->key = adw_password_entry_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(welcome->key),
	                              "SteamGridDB API key, for covers (optional; steamgriddb.com, Preferences, API)");
	save = gtk_button_new_with_label("Save");
	gtk_widget_set_valign(save, GTK_ALIGN_CENTER);
	gtk_widget_add_css_class(save, "flat");
	g_signal_connect(save, "clicked", G_CALLBACK(on_key_save), welcome);
	g_signal_connect_swapped(welcome->key, "entry-activated", G_CALLBACK(on_key_save), welcome);
	adw_entry_row_add_suffix(ADW_ENTRY_ROW(welcome->key), save);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), welcome->key);
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(group));

	start = gtk_button_new_with_label("Scan and start");
	gtk_widget_add_css_class(start, "suggested-action");
	gtk_widget_add_css_class(start, "pill");
	gtk_widget_set_halign(start, GTK_ALIGN_CENTER);
	gtk_widget_set_margin_top(start, 6);
	gtk_widget_set_margin_bottom(start, 18);
	g_signal_connect(start, "clicked", G_CALLBACK(on_start), welcome);

	content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_set_vexpand(page, TRUE);
	gtk_box_append(GTK_BOX(content), page);
	gtk_box_append(GTK_BOX(content), start);
	header = adw_header_bar_new();
	toolbar = adw_toolbar_view_new();
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), header);
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), content);
	adw_dialog_set_child(welcome->dialog, toolbar);
	adw_dialog_set_default_widget(welcome->dialog, start);
	g_signal_connect(welcome->dialog, "closed", G_CALLBACK(on_closed), welcome);
	adw_dialog_present(welcome->dialog, GTK_WIDGET(window));
}
