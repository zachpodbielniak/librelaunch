/* launch-gtk-detail.c - an item's page
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A full-bleed hero (the art blurred and darkened) with the cover, title,
 * stats and the Play button (its menu launches other profiles), then the
 * item's profiles (each editable, plus a new one), media (screenshots and
 * the other artwork, opened large on click), notes, links, metadata and
 * recent sessions (with their output logs).  The page rebuilds its body
 * when the item or its records change.
 */

#include <string.h>

#include "launch-gtk-private.h"

typedef struct
{
	LaunchGtkWindow *window;   /* weak: the page dies with the window */
	LaunchItem      *item;     /* strong */
	LaunchLibrary   *library;
	LaunchService   *service;
	GtkWidget       *root;
	GtkWidget       *hero_info;
	GtkWidget       *body;
	GtkWidget       *note_entry;
} DetailPage;

static void rebuild(DetailPage *page);

static void
detail_page_free(
	gpointer data
){
	DetailPage *page;

	page = data;
	if (page->window != NULL)
		g_object_remove_weak_pointer(G_OBJECT(page->window), (gpointer *)&page->window);
	g_signal_handlers_disconnect_by_data(page->library, page);
	g_signal_handlers_disconnect_by_data(page->service, page);
	g_clear_object(&page->item);
	g_free(page);
}

/* "12h 30m", "45m", "—" */
static gchar *
duration_text(
	gint64 seconds
){
	if (seconds >= 3600)
		return g_strdup_printf("%" G_GINT64_FORMAT "h %" G_GINT64_FORMAT "m", seconds / 3600, (seconds % 3600) / 60);
	if (seconds >= 60)
		return g_strdup_printf("%" G_GINT64_FORMAT "m", seconds / 60);
	return g_strdup(seconds > 0 ? "< 1m" : "—");
}

static gchar *
when_text(
	gint64 seconds
){
	g_autoptr(GDateTime) when = NULL;

	if (seconds <= 0)
		return g_strdup("never");
	when = g_date_time_new_from_unix_local(seconds);
	return g_date_time_format(when, "%b %e, %Y");
}

static GtkWidget *
chip(
	const gchar *text,
	gboolean     accent
){
	GtkWidget *label;

	label = gtk_label_new(text);
	gtk_widget_add_css_class(label, "launch-chip");
	if (accent)
		gtk_widget_add_css_class(label, "accent");
	return label;
}

/* the order device verdicts are shown in; newer devices after */
static gint
device_rank(
	const gchar *key
){
	static const gchar * const order[] = { "deck_compat", "steamos_compat", "machine_compat", "frame_compat", NULL };
	guint i;

	for (i = 0; order[i] != NULL; i++)
	{
		if (g_strcmp0(key, order[i]) == 0)
			return (gint)i;
	}
	return 100;
}

static gint
compare_device(
	gconstpointer a,
	gconstpointer b
){
	const LaunchMetadataEntry *x = *(const LaunchMetadataEntry * const *)a;
	const LaunchMetadataEntry *y = *(const LaunchMetadataEntry * const *)b;
	gint rx = device_rank(x->key);
	gint ry = device_rank(y->key);

	return rx != ry ? rx - ry : g_strcmp0(x->key, y->key);
}

/*
 * compat_chips:
 *
 * "ProtonDB platinum", then one chip per Steam device verdict ("✓ Steam
 * Deck", "◐ SteamOS", "✓ Steam Frame"), the checks behind each as its
 * tooltip.  NULL when the item has none (only Steam items do, after a
 * metadata fetch).
 */
static GtkWidget *
compat_chips(
	DetailPage *page
){
	g_autoptr(GPtrArray) meta = launch_library_list_metadata(page->library, launch_item_get_id(page->item));
	g_autoptr(GPtrArray) devices = g_ptr_array_new();
	GtkWidget *box = NULL;
	guint i;

	for (i = 0; i < meta->len; i++)
	{
		LaunchMetadataEntry *entry = g_ptr_array_index(meta, i);

		if (g_strcmp0(entry->key, "protondb_tier") == 0)
		{
			g_autofree gchar *text = g_strdup_printf("ProtonDB %s", entry->value);
			GtkWidget *c = chip(text, FALSE);

			gtk_widget_add_css_class(c, "launch-tier");
			gtk_widget_add_css_class(c, entry->value);
			if (box == NULL)
				box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
			gtk_box_prepend(GTK_BOX(box), c);
		}
		else if (g_str_has_suffix(entry->key, "_compat"))
			g_ptr_array_add(devices, entry);
	}
	g_ptr_array_sort(devices, compare_device);
	for (i = 0; i < devices->len; i++)
	{
		LaunchMetadataEntry *entry = g_ptr_array_index(devices, i);
		g_autofree gchar *device = g_strndup(entry->key, strlen(entry->key) - strlen("_compat"));
		g_autofree gchar *name = launch_compat_device_name(device);
		g_autofree gchar *notes_key = g_strdup_printf("%s_notes", entry->key);
		const gchar *mark = g_strcmp0(entry->value, "verified") == 0 ? "✓"
		                    : g_strcmp0(entry->value, "playable") == 0 ? "◐"
		                    : g_strcmp0(entry->value, "unsupported") == 0 ? "✗" : "?";
		g_autofree gchar *text = g_strdup_printf("%s %s", mark, name);
		GtkWidget *c = chip(text, FALSE);
		guint n;

		gtk_widget_add_css_class(c, "launch-compat");
		gtk_widget_add_css_class(c, entry->value);
		for (n = 0; n < meta->len; n++)
		{
			LaunchMetadataEntry *notes = g_ptr_array_index(meta, n);

			if (g_strcmp0(notes->key, notes_key) == 0)
			{
				g_autofree gchar *tip = g_strdup_printf("%s: %s\n%s", name, entry->value, notes->value);

				gtk_widget_set_tooltip_text(c, tip);
			}
		}
		if (box == NULL)
			box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
		gtk_box_append(GTK_BOX(box), c);
	}
	return box;
}

/* -- actions ---------------------------------------------------------------- */

static void
launch_profile_id(
	DetailPage  *page,
	const gchar *profile
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *text = NULL;

	if (launch_service_launch(page->service, page->item, profile, &error) == NULL)
		text = g_strdup(error->message);
	else
		text = g_strdup_printf("Launched %s", launch_item_get_title(page->item));
	if (page->window != NULL)
		launch_gtk_window_toast(page->window, text);
}

static void
on_play(
	AdwSplitButton *button,
	gpointer        user_data
){
	(void)button;
	launch_profile_id(user_data, NULL);
}

static void
on_profile_launch(
	GtkButton *button,
	gpointer   user_data
){
	GtkWidget *popover;

	launch_profile_id(user_data, g_object_get_data(G_OBJECT(button), "profile"));
	popover = gtk_widget_get_ancestor(GTK_WIDGET(button), GTK_TYPE_POPOVER);
	if (popover != NULL)
		gtk_popover_popdown(GTK_POPOVER(popover));
}

/* the editor for one profile, or a new one */
static void
on_edit_profile(
	GtkButton *button,
	gpointer   user_data
){
	DetailPage *page = user_data;
	const gchar *id = g_object_get_data(G_OBJECT(button), "profile");
	g_autoptr(LaunchProfile) profile = NULL;

	if (page->window == NULL)
		return;
	if (id != NULL)
	{
		profile = launch_library_get_profile(page->library, id);
		if (profile == NULL)
			return;
	}
	launch_gtk_profile_editor_present(page->window, page->item, profile);
}

static void
on_show_log(
	GtkButton *button,
	gpointer   user_data
){
	DetailPage *page = user_data;
	g_autofree gchar *title = g_strdup_printf("%s — %s", launch_item_get_title(page->item),
	                                          (const gchar *)g_object_get_data(G_OBJECT(button), "when"));

	if (page->window != NULL)
		launch_gtk_log_viewer_present(page->window, title, g_object_get_data(G_OBJECT(button), "log"));
}

static void
on_media_clicked(
	GtkGestureClick *gesture,
	gint             n_press,
	gdouble          x,
	gdouble          y,
	gpointer         user_data
){
	DetailPage *page = user_data;
	GtkWidget *widget = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture));

	(void)n_press;
	(void)x;
	(void)y;
	if (page->window != NULL)
		launch_gtk_image_viewer_present(page->window, launch_item_get_title(page->item),
		                                g_object_get_data(G_OBJECT(widget), "path"));
}

static void
on_edit_profile_row(
	DetailPage *page
){
	if (page->window != NULL)
		launch_gtk_profile_editor_present(page->window, page->item, NULL);
}

static void
on_stop(
	GtkButton *button,
	gpointer   user_data
){
	DetailPage *page;
	LaunchSession *session;
	g_autoptr(GError) error = NULL;

	(void)button;
	page = user_data;
	session = launch_service_find_session(page->service, launch_item_get_id(page->item));
	if (session != NULL && !launch_service_stop(page->service, session, FALSE, &error) && page->window != NULL)
		launch_gtk_window_toast(page->window, error->message);
}

static void
on_favorite(
	GtkButton *button,
	gpointer   user_data
){
	DetailPage *page;
	g_autoptr(GError) error = NULL;

	(void)button;
	page = user_data;
	launch_item_set_favorite(page->item, !launch_item_get_favorite(page->item));
	if (!launch_library_save_item(page->library, page->item, &error) && page->window != NULL)
		launch_gtk_window_toast(page->window, error->message);
}

static void
on_add_note(
	GtkEntry *entry,
	gpointer  user_data
){
	DetailPage *page;
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchNote) note = NULL;
	const gchar *text;

	page = user_data;
	text = gtk_editable_get_text(GTK_EDITABLE(entry));
	if (text == NULL || *text == '\0')
		return;
	note = launch_library_add_note(page->library, launch_item_get_id(page->item), text, &error);
	if (note == NULL && page->window != NULL)
		launch_gtk_window_toast(page->window, error->message);
	gtk_editable_set_text(GTK_EDITABLE(entry), "");
}

static void
on_remove_note(
	GtkButton *button,
	gpointer   user_data
){
	DetailPage *page;
	g_autoptr(GError) error = NULL;
	gint64 id;

	page = user_data;
	id = *(gint64 *)g_object_get_data(G_OBJECT(button), "note");
	if (!launch_library_remove_note(page->library, id, &error) && page->window != NULL)
		launch_gtk_window_toast(page->window, error->message);
}

static void
on_open_link(
	GtkButton *button,
	gpointer   user_data
){
	g_autoptr(GtkUriLauncher) launcher = NULL;

	(void)user_data;
	launcher = gtk_uri_launcher_new(g_object_get_data(G_OBJECT(button), "url"));
	gtk_uri_launcher_launch(launcher, GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(button))), NULL, NULL, NULL);
}

/* -- building ------------------------------------------------------------------ */

/*
 * Shortens every "$HOME/" inside @text to "~/" for display: command
 * lines are long, and the home prefix carries no information.
 */
static gchar *
abbreviate_home(
	const gchar *text
){
	g_autofree gchar *prefix = NULL;
	g_auto(GStrv) parts = NULL;

	prefix = g_strconcat(g_get_home_dir(), "/", NULL);
	if (strlen(prefix) < 3)
		return g_strdup(text);
	parts = g_strsplit(text, prefix, -1);
	return g_strjoinv("~/", parts);
}

static GtkWidget *
section(
	const gchar *title
){
	GtkWidget *label;

	label = gtk_label_new(title);
	gtk_widget_add_css_class(label, "launch-section-title");
	gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
	return label;
}

static GtkWidget *
boxed_list(
	void
){
	GtkWidget *list;

	list = gtk_list_box_new();
	gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
	gtk_widget_add_css_class(list, "boxed-list");
	return list;
}

/* the text over the hero: chips, title, description, stats, buttons */
static void
build_hero_info(
	DetailPage *page
){
	GtkWidget *child;
	GtkWidget *kinds;
	GtkWidget *title;
	GtkWidget *description;
	GtkWidget *stats;
	GtkWidget *buttons;
	GtkWidget *play;
	GtkWidget *popover_box;
	GtkWidget *popover;
	GtkWidget *favorite;
	g_autoptr(GListModel) profiles = NULL;
	g_autofree gchar *played = NULL;
	g_autofree gchar *last = NULL;
	g_autofree gchar *sessions = NULL;
	g_autofree gchar *rating = NULL;
	LaunchSession *running;
	const gchar * const *tags;
	guint i;

	while ((child = gtk_widget_get_first_child(page->hero_info)) != NULL)
		gtk_box_remove(GTK_BOX(page->hero_info), child);

	/* kind, provider, tags */
	kinds = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	gtk_box_append(GTK_BOX(kinds), chip(launch_enum_to_nick(LAUNCH_TYPE_ITEM_KIND, launch_item_get_kind(page->item)), TRUE));
	gtk_box_append(GTK_BOX(kinds), chip(launch_item_get_provider(page->item), FALSE));
	tags = launch_item_get_tags(page->item);
	for (i = 0; tags[i] != NULL; i++)
	{
		g_autofree gchar *text = g_strdup_printf("#%s", tags[i]);

		gtk_box_append(GTK_BOX(kinds), chip(text, FALSE));
	}
	gtk_box_append(GTK_BOX(page->hero_info), kinds);

	title = gtk_label_new(launch_item_get_title(page->item));
	gtk_widget_add_css_class(title, "launch-detail-title");
	gtk_label_set_xalign(GTK_LABEL(title), 0.0f);
	gtk_label_set_wrap(GTK_LABEL(title), TRUE);
	gtk_box_append(GTK_BOX(page->hero_info), title);

	if (*launch_item_get_description(page->item) != '\0')
	{
		description = gtk_label_new(launch_item_get_description(page->item));
		gtk_widget_add_css_class(description, "launch-detail-meta");
		gtk_label_set_xalign(GTK_LABEL(description), 0.0f);
		gtk_label_set_wrap(GTK_LABEL(description), TRUE);
		gtk_label_set_max_width_chars(GTK_LABEL(description), 80);
		gtk_label_set_lines(GTK_LABEL(description), 3);
		gtk_label_set_ellipsize(GTK_LABEL(description), PANGO_ELLIPSIZE_END);
		gtk_box_append(GTK_BOX(page->hero_info), description);
	}

	/* stats */
	stats = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	played = duration_text(launch_item_get_playtime(page->item));
	{
		g_autofree gchar *text = g_strdup_printf("⏱ %s played", played);

		gtk_box_append(GTK_BOX(stats), chip(text, FALSE));
	}
	last = when_text(launch_item_get_last_played(page->item));
	{
		g_autofree gchar *text = g_strdup_printf("last %s", last);

		gtk_box_append(GTK_BOX(stats), chip(text, FALSE));
	}
	sessions = g_strdup_printf("%u %s", launch_item_get_launch_count(page->item),
	                           launch_item_get_launch_count(page->item) == 1 ? "session" : "sessions");
	gtk_box_append(GTK_BOX(stats), chip(sessions, FALSE));
	if (launch_item_get_rating(page->item) > 0)
	{
		rating = g_strdup_printf("★ %.1f", launch_item_get_rating(page->item) / 2.0);
		gtk_box_append(GTK_BOX(stats), chip(rating, FALSE));
	}
	if (launch_item_get_status(page->item) != LAUNCH_ITEM_STATUS_NONE)
		gtk_box_append(GTK_BOX(stats),
		               chip(launch_enum_to_nick(LAUNCH_TYPE_ITEM_STATUS, launch_item_get_status(page->item)), FALSE));
	gtk_widget_set_margin_top(stats, 6);
	gtk_box_append(GTK_BOX(page->hero_info), stats);

	/* compatibility: ProtonDB, then each Steam device's verdict */
	{
		GtkWidget *compat = compat_chips(page);

		if (compat != NULL)
		{
			gtk_widget_set_margin_top(compat, 6);
			gtk_box_append(GTK_BOX(page->hero_info), compat);
		}
	}

	/* Play (other profiles in its menu), favourite, stop */
	buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	gtk_widget_set_margin_top(buttons, 14);
	play = adw_split_button_new();
	adw_split_button_set_label(ADW_SPLIT_BUTTON(play), "▶  Play");
	gtk_widget_add_css_class(play, "suggested-action");
	gtk_widget_add_css_class(play, "launch-play");
	g_signal_connect(play, "clicked", G_CALLBACK(on_play), page);
	popover_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	profiles = launch_library_list_profiles(page->library, launch_item_get_id(page->item));
	for (i = 0; i < g_list_model_get_n_items(profiles); i++)
	{
		g_autoptr(LaunchProfile) profile = g_list_model_get_item(profiles, i);
		g_autofree gchar *label = g_strdup_printf("%s%s", launch_profile_get_name(profile),
		                                          launch_profile_get_is_default(profile) ? "  (default)" : "");
		GtkWidget *button = gtk_button_new_with_label(label);

		gtk_widget_add_css_class(button, "flat");
		g_object_set_data_full(G_OBJECT(button), "profile", g_strdup(launch_profile_get_id(profile)), g_free);
		g_signal_connect(button, "clicked", G_CALLBACK(on_profile_launch), page);
		gtk_box_append(GTK_BOX(popover_box), button);
	}
	popover = gtk_popover_new();
	gtk_popover_set_child(GTK_POPOVER(popover), popover_box);
	adw_split_button_set_popover(ADW_SPLIT_BUTTON(play), GTK_POPOVER(popover));
	gtk_box_append(GTK_BOX(buttons), play);

	favorite = gtk_button_new_from_icon_name(launch_item_get_favorite(page->item) ? "starred-symbolic"
	                                                                                : "non-starred-symbolic");
	gtk_widget_add_css_class(favorite, "circular");
	gtk_widget_set_tooltip_text(favorite, "Favourite");
	g_signal_connect(favorite, "clicked", G_CALLBACK(on_favorite), page);
	gtk_box_append(GTK_BOX(buttons), favorite);

	running = launch_service_find_session(page->service, launch_item_get_id(page->item));
	if (running != NULL)
	{
		GtkWidget *stop = gtk_button_new_with_label("■  Stop");

		gtk_widget_add_css_class(stop, "destructive-action");
		gtk_widget_add_css_class(stop, "launch-play");
		g_signal_connect(stop, "clicked", G_CALLBACK(on_stop), page);
		gtk_box_append(GTK_BOX(buttons), stop);
	}
	gtk_box_append(GTK_BOX(page->hero_info), buttons);
}

static void
on_edit_item(
	GtkButton *button,
	gpointer   user_data
){
	DetailPage *page = user_data;

	(void)button;
	if (page->window != NULL)
		launch_gtk_item_editor_present(page->window, page->item, NULL);
}

static void
on_remove_item(
	GtkButton *button,
	gpointer   user_data
){
	DetailPage *page = user_data;

	(void)button;
	if (page->window != NULL)
		launch_gtk_item_remove_confirm(page->window, NULL, page->item);
}

/* profiles, notes, links, metadata, sessions */
static void
build_body(
	DetailPage *page
){
	g_autoptr(GListModel) profiles = NULL;
	g_autoptr(GPtrArray) notes = NULL;
	g_autoptr(GPtrArray) links = NULL;
	g_autoptr(GPtrArray) meta = NULL;
	g_autoptr(GPtrArray) sessions = NULL;
	g_autoptr(GPtrArray) artwork = NULL;
	GtkWidget *media;
	GtkWidget *child;
	GtkWidget *list;
	GtkWidget *columns;
	GtkWidget *left;
	GtkWidget *right;
	guint i;

	while ((child = gtk_widget_get_first_child(page->body)) != NULL)
		gtk_box_remove(GTK_BOX(page->body), child);
	columns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 36);
	left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_set_hexpand(left, TRUE);
	gtk_widget_set_hexpand(right, TRUE);
	gtk_box_append(GTK_BOX(columns), left);
	gtk_box_append(GTK_BOX(columns), right);
	media = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_box_append(GTK_BOX(page->body), media);
	gtk_box_append(GTK_BOX(page->body), columns);

	/* a movie, show or album: playback, its seasons and episodes or tracks */
	if (page->window != NULL)
	{
		GtkWidget *playback = launch_gtk_media_section(page->window, page->item);

		if (playback != NULL)
			gtk_box_append(GTK_BOX(left), playback);
	}

	/* profiles, with the exact command each runs */
	gtk_box_append(GTK_BOX(left), section("Launch profiles"));
	list = boxed_list();
	profiles = launch_library_list_profiles(page->library, launch_item_get_id(page->item));
	for (i = 0; i < g_list_model_get_n_items(profiles); i++)
	{
		g_autoptr(LaunchProfile) profile = g_list_model_get_item(profiles, i);
		g_autoptr(LaunchCommand) command = launch_service_build_command(page->service, page->item, profile, NULL);
		g_autofree gchar *full = command != NULL ? launch_command_to_string(command) : g_strdup("(cannot be built)");
		g_autofree gchar *line = abbreviate_home(full);
		g_autofree gchar *escaped = g_markup_escape_text(line, -1);
		GtkWidget *row = adw_action_row_new();
		GtkWidget *go = gtk_button_new_from_icon_name("media-playback-start-symbolic");

		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), launch_profile_get_name(profile));
		adw_action_row_set_subtitle(ADW_ACTION_ROW(row), escaped);
		adw_action_row_set_subtitle_lines(ADW_ACTION_ROW(row), 2);
		if (launch_profile_get_is_default(profile))
			adw_action_row_add_prefix(ADW_ACTION_ROW(row), gtk_image_new_from_icon_name("emblem-default-symbolic"));
		gtk_widget_set_valign(go, GTK_ALIGN_CENTER);
		gtk_widget_add_css_class(go, "flat");
		g_object_set_data_full(G_OBJECT(go), "profile", g_strdup(launch_profile_get_id(profile)), g_free);
		g_signal_connect(go, "clicked", G_CALLBACK(on_profile_launch), page);
		{
			GtkWidget *edit = gtk_button_new_from_icon_name("document-edit-symbolic");

			gtk_widget_set_valign(edit, GTK_ALIGN_CENTER);
			gtk_widget_add_css_class(edit, "flat");
			gtk_widget_set_tooltip_text(edit, "Edit this profile");
			g_object_set_data_full(G_OBJECT(edit), "profile", g_strdup(launch_profile_get_id(profile)), g_free);
			g_signal_connect(edit, "clicked", G_CALLBACK(on_edit_profile), page);
			adw_action_row_add_suffix(ADW_ACTION_ROW(row), edit);
		}
		adw_action_row_add_suffix(ADW_ACTION_ROW(row), go);
		gtk_list_box_append(GTK_LIST_BOX(list), row);
	}
	{
		GtkWidget *add = adw_button_row_new();

		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(add), "New profile");
		adw_button_row_set_start_icon_name(ADW_BUTTON_ROW(add), "list-add-symbolic");
		g_signal_connect_swapped(add, "activated", G_CALLBACK(on_edit_profile_row), page);
		gtk_list_box_append(GTK_LIST_BOX(list), add);
	}
	gtk_box_append(GTK_BOX(left), list);

	/* media: screenshots and the other artwork */
	artwork = launch_library_list_artwork(page->library, launch_item_get_id(page->item));
	{
		GtkWidget *strip = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
		GtkWidget *strip_scroller = gtk_scrolled_window_new();
		guint shown = 0;

		gtk_widget_add_css_class(strip, "launch-media-strip");
		for (i = 0; i < artwork->len; i++)
		{
			LaunchArtwork *art = g_ptr_array_index(artwork, i);
			GtkWidget *picture;
			GtkGesture *click;

			if (art->path == NULL || *art->path == '\0' || !g_file_test(art->path, G_FILE_TEST_IS_REGULAR) ||
			    art->kind == LAUNCH_ARTWORK_ICON || art->kind == LAUNCH_ARTWORK_COVER)
				continue;
			picture = gtk_picture_new_for_filename(art->path);
			gtk_picture_set_content_fit(GTK_PICTURE(picture), GTK_CONTENT_FIT_COVER);
			gtk_widget_set_size_request(picture, art->kind == LAUNCH_ARTWORK_LOGO ? 200 : 284, 160);
			gtk_widget_add_css_class(picture, "launch-media");
			gtk_widget_set_cursor_from_name(picture, "pointer");
			gtk_widget_set_tooltip_text(picture, launch_enum_to_nick(LAUNCH_TYPE_ARTWORK_KIND, art->kind));
			g_object_set_data_full(G_OBJECT(picture), "path", g_strdup(art->path), g_free);
			click = gtk_gesture_click_new();
			g_signal_connect(click, "released", G_CALLBACK(on_media_clicked), page);
			gtk_widget_add_controller(picture, GTK_EVENT_CONTROLLER(click));
			gtk_box_append(GTK_BOX(strip), picture);
			shown++;
		}
		if (shown > 0)
		{
			gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(strip_scroller), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
			gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(strip_scroller), strip);
			gtk_box_append(GTK_BOX(media), section("Media"));
			gtk_box_append(GTK_BOX(media), strip_scroller);
		}
		else
		{
			/* never parented: drop the floating references */
			g_object_ref_sink(strip_scroller);
			g_object_unref(strip_scroller);
			g_object_ref_sink(strip);
			g_object_unref(strip);
		}
	}

	/* notes */
	gtk_box_append(GTK_BOX(left), section("Notes"));
	list = boxed_list();
	notes = launch_library_list_notes(page->library, launch_item_get_id(page->item));
	for (i = 0; i < notes->len; i++)
	{
		LaunchNote *note = g_ptr_array_index(notes, i);
		g_autofree gchar *when = when_text(note->created);
		g_autofree gchar *escaped = g_markup_escape_text(note->text, -1);
		GtkWidget *row = adw_action_row_new();
		GtkWidget *remove = gtk_button_new_from_icon_name("user-trash-symbolic");
		gint64 *id = g_new(gint64, 1);

		*id = note->id;
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), escaped);
		adw_action_row_set_subtitle(ADW_ACTION_ROW(row), when);
		gtk_widget_set_valign(remove, GTK_ALIGN_CENTER);
		gtk_widget_add_css_class(remove, "flat");
		g_object_set_data_full(G_OBJECT(remove), "note", id, g_free);
		g_signal_connect(remove, "clicked", G_CALLBACK(on_remove_note), page);
		adw_action_row_add_suffix(ADW_ACTION_ROW(row), remove);
		gtk_list_box_append(GTK_LIST_BOX(list), row);
	}
	page->note_entry = adw_entry_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(page->note_entry), "Add a note…");
	g_signal_connect(page->note_entry, "entry-activated", G_CALLBACK(on_add_note), page);
	gtk_list_box_append(GTK_LIST_BOX(list), page->note_entry);
	gtk_box_append(GTK_BOX(left), list);

	/* links */
	links = launch_library_list_links(page->library, launch_item_get_id(page->item));
	if (links->len > 0)
	{
		gtk_box_append(GTK_BOX(right), section("Links"));
		list = boxed_list();
		for (i = 0; i < links->len; i++)
		{
			LaunchLink *link = g_ptr_array_index(links, i);
			g_autofree gchar *escaped = g_markup_escape_text(link->url, -1);
			g_autofree gchar *title = g_markup_escape_text(*link->label != '\0' ? link->label : link->kind, -1);
			GtkWidget *row = adw_action_row_new();
			GtkWidget *open = gtk_button_new_from_icon_name("adw-external-link-symbolic");

			adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
			adw_action_row_set_subtitle(ADW_ACTION_ROW(row), escaped);
			gtk_widget_set_valign(open, GTK_ALIGN_CENTER);
			gtk_widget_add_css_class(open, "flat");
			g_object_set_data_full(G_OBJECT(open), "url", g_strdup(link->url), g_free);
			g_signal_connect(open, "clicked", G_CALLBACK(on_open_link), page);
			adw_action_row_add_suffix(ADW_ACTION_ROW(row), open);
			gtk_list_box_append(GTK_LIST_BOX(list), row);
		}
		gtk_box_append(GTK_BOX(right), list);
	}

	/* save games: where they are and their backups (not for media) */
	if (page->window != NULL &&
	    !launch_media_manager_owns_item(launch_app_get_media(launch_gtk_window_get_app(page->window)), page->item))
		gtk_box_append(GTK_BOX(right), launch_gtk_saves_section(page->window, page->item));

	/* where its windows go, when gowl is running */
	if (page->window != NULL)
	{
		GtkWidget *placement = launch_gtk_gowl_section(page->window, page->item);

		if (placement != NULL)
			gtk_box_append(GTK_BOX(right), placement);
	}

	/* metadata (compatibility is in the hero's chips, save paths in Save games) */
	meta = launch_library_list_metadata(page->library, launch_item_get_id(page->item));
	list = NULL;
	for (i = 0; i < meta->len; i++)
	{
		LaunchMetadataEntry *entry = g_ptr_array_index(meta, i);
		g_autofree gchar *key = NULL;
		GtkWidget *row;
		GtkWidget *label;

		if (g_str_has_prefix(entry->key, "protondb_") || g_str_has_suffix(entry->key, "_compat") ||
		    g_str_has_suffix(entry->key, "_compat_notes") || g_strcmp0(entry->key, "save_paths") == 0 ||
		    g_str_has_prefix(entry->key, "media_"))
			continue;
		if (list == NULL)
		{
			gtk_box_append(GTK_BOX(right), section("Details"));
			list = boxed_list();
			gtk_box_append(GTK_BOX(right), list);
		}
		key = g_strdelimit(g_strdup(entry->key), "_.", ' ');
		row = adw_action_row_new();
		label = gtk_label_new(entry->value);
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), key);
		gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
		gtk_widget_add_css_class(label, "dim-label");
		adw_action_row_add_suffix(ADW_ACTION_ROW(row), label);
		gtk_list_box_append(GTK_LIST_BOX(list), row);
	}

	/* recent sessions */
	sessions = launch_library_list_sessions(page->library, launch_item_get_id(page->item), 6);
	gtk_box_append(GTK_BOX(right), section("Recent sessions"));
	list = boxed_list();
	for (i = 0; i < sessions->len; i++)
	{
		LaunchSessionRecord *record = g_ptr_array_index(sessions, i);
		g_autoptr(GDateTime) when = g_date_time_new_from_unix_local(record->started);
		g_autofree gchar *title = g_date_time_format(when, "%a %b %e, %H:%M");
		g_autofree gchar *length = duration_text(record->ended > 0 ? record->ended - record->started : 0);
		g_autofree gchar *subtitle = record->ended > 0 ? g_strdup_printf("%s · exit %d", length, record->exit_status)
		                                               : g_strdup("running");
		GtkWidget *row = adw_action_row_new();

		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
		adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle);
		if (record->log_path != NULL && g_file_test(record->log_path, G_FILE_TEST_IS_REGULAR))
		{
			GtkWidget *log = gtk_button_new_from_icon_name("utilities-terminal-symbolic");

			gtk_widget_set_valign(log, GTK_ALIGN_CENTER);
			gtk_widget_add_css_class(log, "flat");
			gtk_widget_set_tooltip_text(log, "Show the output");
			g_object_set_data_full(G_OBJECT(log), "log", g_strdup(record->log_path), g_free);
			g_object_set_data_full(G_OBJECT(log), "when", g_strdup(title), g_free);
			g_signal_connect(log, "clicked", G_CALLBACK(on_show_log), page);
			adw_action_row_add_suffix(ADW_ACTION_ROW(row), log);
		}
		gtk_list_box_append(GTK_LIST_BOX(list), row);
	}
	if (sessions->len == 0)
	{
		GtkWidget *row = adw_action_row_new();

		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), "Never launched");
		gtk_list_box_append(GTK_LIST_BOX(list), row);
	}
	gtk_box_append(GTK_BOX(right), list);
}

static void
rebuild(
	DetailPage *page
){
	build_hero_info(page);
	build_body(page);
}

static void
on_records_changed(
	LaunchLibrary *library,
	const gchar   *item_id,
	const gchar   *what,
	gpointer       user_data
){
	DetailPage *page;

	(void)library;
	(void)what;
	page = user_data;
	if (g_strcmp0(item_id, launch_item_get_id(page->item)) == 0)
		rebuild(page);
}

static void
on_item_changed(
	LaunchLibrary *library,
	LaunchItem    *item,
	gpointer       user_data
){
	DetailPage *page;

	(void)library;
	page = user_data;
	if (item == page->item)
		rebuild(page);
}

static void
on_session(
	LaunchService *service,
	LaunchSession *session,
	gpointer       user_data
){
	DetailPage *page;

	(void)service;
	page = user_data;
	if (launch_session_get_item(session) == page->item)
		rebuild(page);
}

GtkWidget *
launch_gtk_detail_new(
	LaunchGtkWindow *window,
	LaunchItem      *item
){
	DetailPage *page;
	LaunchApp *app;
	GtkWidget *scroller;
	GtkWidget *content;
	GtkWidget *hero;
	GtkWidget *hero_overlay;
	GtkWidget *hero_row;
	GtkWidget *cover;
	GtkWidget *cover_frame;
	GtkWidget *toolbar;
	GtkWidget *header;

	app = launch_gtk_window_get_app(window);
	page = g_new0(DetailPage, 1);
	page->window = window;
	g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&page->window);
	page->item = g_object_ref(item);
	page->library = launch_app_get_library(app);
	page->service = launch_app_get_service(app);

	/* the hero: blurred art behind cover + info */
	hero_overlay = gtk_overlay_new();
	hero = launch_gtk_cover_new(page->library, TRUE);
	launch_gtk_cover_set_item(LAUNCH_GTK_COVER(hero), item);
	launch_gtk_cover_set_size(LAUNCH_GTK_COVER(hero), 800, 440);
	gtk_widget_set_hexpand(hero, TRUE);
	gtk_overlay_set_child(GTK_OVERLAY(hero_overlay), hero);
	hero_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 36);
	gtk_widget_add_css_class(hero_row, "launch-hero-box");
	gtk_widget_set_valign(hero_row, GTK_ALIGN_END);
	cover_frame = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_add_css_class(cover_frame, "launch-detail-cover");
	cover = launch_gtk_cover_new(page->library, FALSE);
	launch_gtk_cover_set_item(LAUNCH_GTK_COVER(cover), item);
	launch_gtk_cover_set_size(LAUNCH_GTK_COVER(cover), 220, 330);
	gtk_box_append(GTK_BOX(cover_frame), cover);
	page->hero_info = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_widget_set_valign(page->hero_info, GTK_ALIGN_END);
	gtk_widget_set_hexpand(page->hero_info, TRUE);
	gtk_box_append(GTK_BOX(hero_row), cover_frame);
	gtk_box_append(GTK_BOX(hero_row), page->hero_info);
	gtk_overlay_add_overlay(GTK_OVERLAY(hero_overlay), hero_row);

	page->body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_add_css_class(page->body, "launch-body");

	content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_box_append(GTK_BOX(content), hero_overlay);
	gtk_box_append(GTK_BOX(content), page->body);
	scroller = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), content);
	gtk_widget_set_vexpand(scroller, TRUE);

	header = adw_header_bar_new();
	gtk_widget_add_css_class(header, "flat");
	{
		/* edit its title, kind, tags and artwork; remove it */
		GtkWidget *edit = gtk_button_new_from_icon_name("document-edit-symbolic");
		GtkWidget *remove = gtk_button_new_from_icon_name("user-trash-symbolic");

		gtk_widget_set_tooltip_text(edit, "Edit title, kind, tags and artwork");
		gtk_widget_set_tooltip_text(remove, "Remove from the library");
		g_signal_connect(edit, "clicked", G_CALLBACK(on_edit_item), page);
		g_signal_connect(remove, "clicked", G_CALLBACK(on_remove_item), page);
		adw_header_bar_pack_end(ADW_HEADER_BAR(header), remove);
		adw_header_bar_pack_end(ADW_HEADER_BAR(header), edit);
	}
	toolbar = adw_toolbar_view_new();
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), header);
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), scroller);
	adw_toolbar_view_set_extend_content_to_top_edge(ADW_TOOLBAR_VIEW(toolbar), TRUE);
	page->root = toolbar;
	g_object_set_data_full(G_OBJECT(toolbar), "detail-page", page, detail_page_free);

	g_signal_connect(page->library, "records-changed", G_CALLBACK(on_records_changed), page);
	g_signal_connect(page->library, "item-changed", G_CALLBACK(on_item_changed), page);
	g_signal_connect(page->service, "session-started", G_CALLBACK(on_session), page);
	g_signal_connect(page->service, "session-ended", G_CALLBACK(on_session), page);
	rebuild(page);
	return toolbar;
}
