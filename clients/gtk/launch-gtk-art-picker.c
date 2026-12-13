/* launch-gtk-art-picker.c - choose an item's cover (or hero, logo, icon)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A dialog that asks the metadata sources for every image of one kind
 * (launch_metadata_fetcher_list_artwork_async(): SteamGridDB's community
 * art for any game, Steam's library art for Steam games) and shows their
 * thumbnails.  A click downloads the full image into the artwork cache
 * and records it as your choice ("user"), so no fetch replaces it.
 *
 * The search entry looks a different title up (a game a source knows by
 * another name), the kind picker switches between cover, hero, logo and
 * icon, and "From a file…" takes a local image instead.  Without a
 * SteamGridDB key the dialog says so and takes one: it is stored with
 * launch_secret_store() (the keyring, else the 0600 secrets file) and
 * the search runs again.
 *
 * Every download runs on a worker thread and belongs to the dialog's
 * GCancellable, cancelled when it closes.
 */

#include "launch-gtk-private.h"

/* the kinds offered, in the picker's order */
static const LaunchArtworkKind picker_kinds[] = {
	LAUNCH_ARTWORK_COVER, LAUNCH_ARTWORK_HERO, LAUNCH_ARTWORK_LOGO, LAUNCH_ARTWORK_ICON
};

typedef struct
{
	LaunchGtkWindow       *window;      /* weak */
	LaunchLibrary         *library;
	LaunchMetadataFetcher *fetcher;
	LaunchItem            *item;
	AdwDialog             *dialog;
	GCancellable          *cancellable; /* every request of this dialog */
	GtkWidget             *search;
	GtkWidget             *kind;
	GtkStack              *stack;
	GtkWidget             *flow;
	AdwStatusPage         *empty;
	GtkWidget             *key_box;
	GtkWidget             *key;
	gboolean               busy;        /* a choice is downloading */
} Picker;

static void search_now(Picker *picker);

static void
picker_free(
	gpointer data
){
	Picker *picker = data;

	g_cancellable_cancel(picker->cancellable);
	g_object_unref(picker->cancellable);
	if (picker->window != NULL)
		g_object_remove_weak_pointer(G_OBJECT(picker->window), (gpointer *)&picker->window);
	g_object_unref(picker->item);
	g_free(picker);
}

static LaunchArtworkKind
current_kind(
	Picker *picker
){
	guint selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(picker->kind));

	return picker_kinds[MIN(selected, G_N_ELEMENTS(picker_kinds) - 1)];
}

/* a picture's box for @kind: covers are portrait, heroes wide */
static void
thumb_size(
	LaunchArtworkKind  kind,
	gint              *width,
	gint              *height
){
	switch (kind)
	{
	case LAUNCH_ARTWORK_HERO:
	case LAUNCH_ARTWORK_BACKGROUND:
		*width = 320;
		*height = 104;
		break;
	case LAUNCH_ARTWORK_LOGO:
		*width = 240;
		*height = 120;
		break;
	case LAUNCH_ARTWORK_ICON:
		*width = 96;
		*height = 96;
		break;
	case LAUNCH_ARTWORK_COVER:
	case LAUNCH_ARTWORK_SCREENSHOT:
	default:
		*width = 150;
		*height = 225;
		break;
	}
}

/* -- choosing ----------------------------------------------------------------------- */

/* the full image is in the cache: record it as your choice */
static void
on_choice_downloaded(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GtkWidget *button = user_data;
	Picker *picker = g_object_get_data(G_OBJECT(button), "picker");
	g_autoptr(GError) error = NULL;
	g_autofree gchar *path = launch_metadata_fetcher_download_finish(LAUNCH_METADATA_FETCHER(source), result, &error);

	if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED) || picker == NULL)
	{
		g_object_unref(button);
		return;
	}
	picker->busy = FALSE;
	if (path == NULL ||
	    !launch_library_set_artwork(picker->library, launch_item_get_id(picker->item), current_kind(picker), path,
	                                g_object_get_data(G_OBJECT(button), "url"), "user", &error))
	{
		if (picker->window != NULL)
			launch_gtk_window_toast(picker->window, error != NULL ? error->message : "Could not set the image");
		gtk_widget_set_sensitive(button, TRUE);
		g_object_unref(button);
		return;
	}
	if (picker->window != NULL)
	{
		g_autofree gchar *text = g_strdup_printf("New %s for %s",
		                                         launch_enum_to_nick(LAUNCH_TYPE_ARTWORK_KIND, current_kind(picker)),
		                                         launch_item_get_title(picker->item));

		launch_gtk_window_toast(picker->window, text);
	}
	g_object_unref(button);
	adw_dialog_close(picker->dialog);
}

static void
on_choice_clicked(
	GtkButton *button,
	gpointer   user_data
){
	Picker *picker = user_data;

	if (picker->busy)
		return;
	picker->busy = TRUE;
	gtk_widget_set_sensitive(GTK_WIDGET(button), FALSE);
	launch_metadata_fetcher_download_async(picker->fetcher, g_object_get_data(G_OBJECT(button), "url"),
	                                       picker->cancellable, on_choice_downloaded, g_object_ref(button));
}

/* a thumbnail is in the cache: show it */
static void
on_thumb_downloaded(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GtkPicture *picture = user_data;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *path = launch_metadata_fetcher_download_finish(LAUNCH_METADATA_FETCHER(source), result, &error);

	if (path != NULL)
		gtk_picture_set_filename(picture, path);
	else if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		gtk_widget_add_css_class(GTK_WIDGET(picture), "dim-label");
	g_object_unref(picture);
}

/* one choice: its thumbnail (loading), where it is from and its size */
static GtkWidget *
choice_button(
	Picker              *picker,
	LaunchArtworkChoice *choice,
	LaunchArtworkKind    kind
){
	GtkWidget *button = gtk_button_new();
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	GtkWidget *picture = gtk_picture_new();
	GtkWidget *caption;
	g_autofree gchar *size = choice->width > 0 ? g_strdup_printf(" · %d×%d", choice->width, choice->height)
	                                           : g_strdup("");
	g_autofree gchar *text = g_strdup_printf("%s%s", choice->source, size);
	gint width;
	gint height;

	thumb_size(kind, &width, &height);
	gtk_widget_set_size_request(picture, width, height);
	gtk_picture_set_content_fit(GTK_PICTURE(picture), GTK_CONTENT_FIT_CONTAIN);
	gtk_widget_add_css_class(picture, "launch-art-thumb");
	caption = gtk_label_new(text);
	gtk_widget_add_css_class(caption, "launch-card-subtitle");
	gtk_label_set_ellipsize(GTK_LABEL(caption), PANGO_ELLIPSIZE_END);
	gtk_label_set_max_width_chars(GTK_LABEL(caption), 1);
	gtk_box_append(GTK_BOX(box), picture);
	gtk_box_append(GTK_BOX(box), caption);
	gtk_button_set_child(GTK_BUTTON(button), box);
	gtk_widget_add_css_class(button, "flat");
	gtk_widget_add_css_class(button, "launch-art-choice");
	if (choice->label != NULL)
		gtk_widget_set_tooltip_text(button, choice->label);
	g_object_set_data_full(G_OBJECT(button), "url", g_strdup(choice->url), g_free);
	g_object_set_data(G_OBJECT(button), "picker", picker);
	g_signal_connect(button, "clicked", G_CALLBACK(on_choice_clicked), picker);
	launch_metadata_fetcher_download_async(picker->fetcher, choice->thumb != NULL ? choice->thumb : choice->url,
	                                       picker->cancellable, on_thumb_downloaded, g_object_ref(picture));
	return button;
}

/* -- searching ---------------------------------------------------------------------- */

static void
on_choices(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	Picker *picker = user_data;
	g_autoptr(GPtrArray) choices = NULL;
	g_autoptr(GError) error = NULL;
	g_auto(GStrv) warnings = NULL;
	gboolean needs_key = FALSE;
	LaunchArtworkKind kind;
	GtkWidget *child;
	guint i;

	choices = launch_metadata_fetcher_list_artwork_finish(LAUNCH_METADATA_FETCHER(source), result, &warnings, &error);
	if (choices == NULL)
		return;   /* cancelled: the dialog is gone */
	kind = current_kind(picker);
	for (i = 0; warnings != NULL && warnings[i] != NULL; i++)
	{
		g_autofree gchar *lower = g_ascii_strdown(warnings[i], -1);

		if (strstr(lower, "steamgriddb") != NULL &&
		    (strstr(lower, "key") != NULL || strstr(lower, "secret") != NULL))
			needs_key = TRUE;
	}
	gtk_widget_set_visible(picker->key_box, needs_key);

	while ((child = gtk_widget_get_first_child(picker->flow)) != NULL)
		gtk_flow_box_remove(GTK_FLOW_BOX(picker->flow), child);
	for (i = 0; i < choices->len; i++)
		gtk_flow_box_append(GTK_FLOW_BOX(picker->flow), choice_button(picker, g_ptr_array_index(choices, i), kind));
	if (choices->len > 0)
	{
		gtk_stack_set_visible_child_name(picker->stack, "choices");
		return;
	}

	/* nothing: say why, with what would help */
	adw_status_page_set_title(picker->empty, "Nothing found");
	if (needs_key)
		adw_status_page_set_description(picker->empty,
		                                "SteamGridDB has community art for almost any game. Paste a free API key "
		                                "from steamgriddb.com (Preferences, API) above to search it, or take an "
		                                "image from a file.");
	else if (warnings != NULL && warnings[0] != NULL)
	{
		g_autofree gchar *joined = g_strjoinv("\n", warnings);

		adw_status_page_set_description(picker->empty, joined);
	}
	else
		adw_status_page_set_description(picker->empty,
		                                "No source has this image for that title. Try another title above, or "
		                                "take one from a file.");
	gtk_stack_set_visible_child_name(picker->stack, "empty");
}

static void
search_now(
	Picker *picker
){
	const gchar *text = gtk_editable_get_text(GTK_EDITABLE(picker->search));
	gboolean renamed = *text != '\0' && g_strcmp0(text, launch_item_get_title(picker->item)) != 0;

	/* a new search drops the previous one's requests */
	g_cancellable_cancel(picker->cancellable);
	g_object_unref(picker->cancellable);
	picker->cancellable = g_cancellable_new();
	picker->busy = FALSE;
	gtk_stack_set_visible_child_name(picker->stack, "loading");
	launch_metadata_fetcher_list_artwork_async(picker->fetcher, picker->item, current_kind(picker),
	                                           renamed ? text : NULL, picker->cancellable, on_choices, picker);
}

static void
on_search_activate(
	GtkSearchEntry *entry,
	gpointer        user_data
){
	(void)entry;
	search_now(user_data);
}

static void
on_kind_changed(
	GObject    *object,
	GParamSpec *pspec,
	gpointer    user_data
){
	Picker *picker = user_data;
	g_autofree gchar *title = g_strdup_printf("Choose a %s", launch_enum_to_nick(LAUNCH_TYPE_ARTWORK_KIND,
	                                                                           current_kind(picker)));

	(void)object; (void)pspec;
	adw_dialog_set_title(picker->dialog, title);
	search_now(picker);
}

/* the SteamGridDB key typed in: stored, then the search again */
static void
on_key_save(
	GtkButton *button,
	gpointer   user_data
){
	Picker *picker = user_data;
	g_autofree gchar *key = g_strstrip(g_strdup(gtk_editable_get_text(GTK_EDITABLE(picker->key))));
	g_autoptr(GError) error = NULL;

	(void)button;
	if (*key == '\0')
		return;
	if (!launch_secret_store("steamgriddb", key, NULL, &error))
	{
		if (picker->window != NULL)
			launch_gtk_window_toast(picker->window, error->message);
		return;
	}
	gtk_editable_set_text(GTK_EDITABLE(picker->key), "");
	if (picker->window != NULL)
		launch_gtk_window_toast(picker->window, "SteamGridDB key saved");
	search_now(picker);
}

/* -- from a file ------------------------------------------------------------------ */

static void
on_file_chosen(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	Picker *picker = user_data;
	g_autoptr(GFile) file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, NULL);
	g_autofree gchar *path = file != NULL ? g_file_get_path(file) : NULL;
	g_autoptr(GError) error = NULL;

	if (path == NULL)
		return;
	if (!launch_library_set_artwork(picker->library, launch_item_get_id(picker->item), current_kind(picker), path, NULL,
	                                "user", &error))
	{
		if (picker->window != NULL)
			launch_gtk_window_toast(picker->window, error->message);
		return;
	}
	adw_dialog_close(picker->dialog);
}

static void
on_from_file(
	GtkButton *button,
	gpointer   user_data
){
	Picker *picker = user_data;
	g_autoptr(GtkFileDialog) chooser = gtk_file_dialog_new();
	g_autoptr(GtkFileFilter) images = gtk_file_filter_new();
	g_autoptr(GListStore) filters = g_list_store_new(GTK_TYPE_FILE_FILTER);

	gtk_file_filter_set_name(images, "Images");
	gtk_file_filter_add_mime_type(images, "image/*");
	g_list_store_append(filters, images);
	gtk_file_dialog_set_filters(chooser, G_LIST_MODEL(filters));
	gtk_file_dialog_set_title(chooser, "Choose an image");
	gtk_file_dialog_open(chooser, GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(button))), picker->cancellable,
	                     on_file_chosen, picker);
}

/**
 * launch_gtk_art_picker_present:
 * @window: the main window
 * @item: the item
 * @kind: the artwork to start with (cover, hero, logo or icon)
 *
 * Opens the artwork picker over @window and searches at once.
 */
void
launch_gtk_art_picker_present(
	LaunchGtkWindow   *window,
	LaunchItem        *item,
	LaunchArtworkKind  kind
){
	LaunchApp *app = launch_gtk_window_get_app(window);
	Picker *picker = g_new0(Picker, 1);
	static const gchar * const kind_names[] = { "Cover", "Hero", "Logo", "Icon", NULL };
	GtkWidget *toolbar;
	GtkWidget *header;
	GtkWidget *content;
	GtkWidget *bar;
	GtkWidget *scroller;
	GtkWidget *spinner;
	GtkWidget *from_file;
	GtkWidget *save_key;
	guint i;

	picker->window = window;
	g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&picker->window);
	picker->library = launch_app_get_library(app);
	picker->fetcher = launch_service_get_metadata(launch_app_get_service(app));
	picker->item = g_object_ref(item);
	picker->cancellable = g_cancellable_new();

	picker->dialog = adw_dialog_new();
	adw_dialog_set_content_width(picker->dialog, 900);
	adw_dialog_set_content_height(picker->dialog, 720);
	g_object_set_data_full(G_OBJECT(picker->dialog), "picker", picker, picker_free);

	/* the search bar: another title, the kind */
	picker->search = gtk_search_entry_new();
	gtk_editable_set_text(GTK_EDITABLE(picker->search), launch_item_get_title(item));
	gtk_widget_set_hexpand(picker->search, TRUE);
	gtk_widget_set_tooltip_text(picker->search, "Search another title (Enter)");
	g_signal_connect(picker->search, "activate", G_CALLBACK(on_search_activate), picker);
	picker->kind = gtk_drop_down_new_from_strings(kind_names);
	for (i = 0; i < G_N_ELEMENTS(picker_kinds); i++)
		if (picker_kinds[i] == kind)
			gtk_drop_down_set_selected(GTK_DROP_DOWN(picker->kind), i);
	bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_widget_set_margin_start(bar, 18);
	gtk_widget_set_margin_end(bar, 18);
	gtk_widget_set_margin_top(bar, 6);
	gtk_widget_set_margin_bottom(bar, 6);
	gtk_box_append(GTK_BOX(bar), picker->search);
	gtk_box_append(GTK_BOX(bar), picker->kind);

	/* the key row, shown when SteamGridDB has none */
	picker->key_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	picker->key = gtk_password_entry_new();
	gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(picker->key), TRUE);
	g_object_set(picker->key, "placeholder-text", "SteamGridDB API key (steamgriddb.com → Preferences → API)", NULL);
	gtk_widget_set_hexpand(picker->key, TRUE);
	save_key = gtk_button_new_with_label("Save key");
	gtk_widget_add_css_class(save_key, "suggested-action");
	g_signal_connect(save_key, "clicked", G_CALLBACK(on_key_save), picker);
	g_signal_connect_swapped(picker->key, "activate", G_CALLBACK(on_key_save), picker);
	gtk_box_append(GTK_BOX(picker->key_box), picker->key);
	gtk_box_append(GTK_BOX(picker->key_box), save_key);
	gtk_widget_set_margin_start(picker->key_box, 18);
	gtk_widget_set_margin_end(picker->key_box, 18);
	gtk_widget_set_margin_bottom(picker->key_box, 6);
	gtk_widget_set_visible(picker->key_box, FALSE);

	/* the body: loading, choices, or why there are none */
	picker->flow = gtk_flow_box_new();
	gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(picker->flow), GTK_SELECTION_NONE);
	gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(picker->flow), FALSE);
	gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(picker->flow), 12);
	gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(picker->flow), 6);
	gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(picker->flow), 6);
	gtk_widget_set_valign(picker->flow, GTK_ALIGN_START);
	gtk_widget_set_margin_start(picker->flow, 12);
	gtk_widget_set_margin_end(picker->flow, 12);
	scroller = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), picker->flow);
	spinner = adw_spinner_new();
	gtk_widget_set_size_request(spinner, 48, 48);
	gtk_widget_set_halign(spinner, GTK_ALIGN_CENTER);
	gtk_widget_set_valign(spinner, GTK_ALIGN_CENTER);
	picker->empty = ADW_STATUS_PAGE(adw_status_page_new());
	adw_status_page_set_icon_name(picker->empty, "image-missing-symbolic");
	picker->stack = GTK_STACK(gtk_stack_new());
	gtk_stack_add_named(picker->stack, spinner, "loading");
	gtk_stack_add_named(picker->stack, scroller, "choices");
	gtk_stack_add_named(picker->stack, GTK_WIDGET(picker->empty), "empty");
	gtk_widget_set_vexpand(GTK_WIDGET(picker->stack), TRUE);

	content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_box_append(GTK_BOX(content), bar);
	gtk_box_append(GTK_BOX(content), picker->key_box);
	gtk_box_append(GTK_BOX(content), GTK_WIDGET(picker->stack));

	header = adw_header_bar_new();
	from_file = gtk_button_new_with_label("From a file…");
	gtk_widget_set_tooltip_text(from_file, "Use an image on this computer");
	g_signal_connect(from_file, "clicked", G_CALLBACK(on_from_file), picker);
	adw_header_bar_pack_start(ADW_HEADER_BAR(header), from_file);
	toolbar = adw_toolbar_view_new();
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), header);
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), content);
	adw_dialog_set_child(picker->dialog, toolbar);

	g_signal_connect(picker->kind, "notify::selected", G_CALLBACK(on_kind_changed), picker);
	on_kind_changed(NULL, NULL, picker);
	adw_dialog_present(picker->dialog, GTK_WIDGET(window));
}
