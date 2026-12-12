/* launch-gtk-media.c - media servers in the GTK client
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Three things:
 *
 * - the media section of an item's page: where it was left, Resume / From
 *   the start / Mark watched, and for a show its seasons (expanders whose
 *   episodes load when opened) or for an album its tracks;
 * - the Media servers dialog: the servers with Sync, an on/off switch and
 *   Remove, and the Add flow (backend, address, then a password, a token,
 *   a Quick Connect code or the plex.tv link; for Plex, the account's
 *   server to add);
 * - the helpers the window's commands use (play, toggle watched, choose an
 *   episode).
 *
 * Everything that talks to a server runs on a worker thread or through
 * LaunchMediaManager's async calls; results come back on the main context
 * and are dropped when the widget asking for them is gone (each holds a
 * GCancellable cancelled on destroy).
 */

#include <string.h>
#include "launch-gtk-private.h"

#define CHILDREN_TTL_US (120 * G_USEC_PER_SEC)

/* -- small helpers --------------------------------------------------------------- */

/* "1:02:03" or "2:03" for milliseconds */
static gchar *
clock_text(
	gint64 ms
){
	gint64 s = ms / 1000;

	if (s >= 3600)
		return g_strdup_printf("%" G_GINT64_FORMAT ":%02" G_GINT64_FORMAT ":%02" G_GINT64_FORMAT, s / 3600,
		                       (s / 60) % 60, s % 60);
	return g_strdup_printf("%" G_GINT64_FORMAT ":%02" G_GINT64_FORMAT, s / 60, s % 60);
}

static LaunchMediaManager *
media_of(
	LaunchGtkWindow *window
){
	return launch_app_get_media(launch_gtk_window_get_app(window));
}

/* a cancellable cancelled when @widget is destroyed */
static GCancellable *
widget_cancellable(
	GtkWidget *widget
){
	GCancellable *cancellable = g_object_get_data(G_OBJECT(widget), "launch-media-cancellable");

	if (cancellable == NULL)
	{
		cancellable = g_cancellable_new();
		g_object_set_data_full(G_OBJECT(widget), "launch-media-cancellable", cancellable, g_object_unref);
		g_signal_connect_swapped(widget, "destroy", G_CALLBACK(g_cancellable_cancel), cancellable);
	}
	return cancellable;
}

/* -- the children cache ---------------------------------------------------------- */

/*
 * An item's page is rebuilt on every change to the item (a sync touches
 * many), so what the server said about its seasons and episodes is kept a
 * little while instead of asked again each time.  The cache hangs off the
 * manager and is emptied whenever continue watching changes (playback,
 * watched state, a sync).
 */
typedef struct
{
	GPtrArray *entries;
	gint64     time;
} Cached;

static void
cached_free(
	gpointer data
){
	Cached *cached = data;

	g_ptr_array_unref(cached->entries);
	g_free(cached);
}

static void
on_cache_stale(
	LaunchMediaManager *media,
	gpointer            user_data
){
	(void)user_data;
	g_hash_table_remove_all(g_object_get_data(G_OBJECT(media), "launch-gtk-children"));
}

static GHashTable *
children_cache(
	LaunchMediaManager *media
){
	GHashTable *cache = g_object_get_data(G_OBJECT(media), "launch-gtk-children");

	if (cache == NULL)
	{
		cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, cached_free);
		g_object_set_data_full(G_OBJECT(media), "launch-gtk-children", cache, (GDestroyNotify)g_hash_table_unref);
		g_signal_connect(media, "continue-changed", G_CALLBACK(on_cache_stale), NULL);
	}
	return cache;
}

static gchar *
cache_key(
	LaunchItem  *item,
	const gchar *ref
){
	return g_strdup_printf("%s\x1f%s", launch_item_get_id(item), ref != NULL ? ref : "");
}

/* a fresh copy of what is cached, or NULL */
static GPtrArray *
cache_lookup(
	LaunchMediaManager *media,
	LaunchItem         *item,
	const gchar        *ref
){
	g_autofree gchar *key = cache_key(item, ref);
	Cached *cached = g_hash_table_lookup(children_cache(media), key);
	GPtrArray *copy;
	guint i;

	if (cached == NULL || g_get_monotonic_time() - cached->time > CHILDREN_TTL_US)
		return NULL;
	copy = g_ptr_array_new_with_free_func((GDestroyNotify)launch_media_entry_free);
	for (i = 0; i < cached->entries->len; i++)
		g_ptr_array_add(copy, launch_media_entry_copy(g_ptr_array_index(cached->entries, i)));
	return copy;
}

static void
cache_store(
	LaunchMediaManager *media,
	LaunchItem         *item,
	const gchar        *ref,
	GPtrArray          *entries
){
	Cached *cached = g_new0(Cached, 1);

	cached->entries = g_ptr_array_ref(entries);
	cached->time = g_get_monotonic_time();
	g_hash_table_replace(children_cache(media), cache_key(item, ref), cached);
}

/* -- actions --------------------------------------------------------------------- */

/**
 * launch_gtk_media_play:
 * @window: the main window
 * @item: a media item
 * @entry_ref: (nullable): one episode or track
 * @start: where to start, ms (-1 resumes)
 * @error: return location for a #GError
 *
 * Returns: %TRUE when the player started
 */
gboolean
launch_gtk_media_play(
	LaunchGtkWindow  *window,
	LaunchItem       *item,
	const gchar      *entry_ref,
	gint64            start,
	GError          **error
){
	g_autofree gchar *text = NULL;

	if (launch_media_manager_play(media_of(window), item, entry_ref, start, error) == NULL)
		return FALSE;
	text = g_strdup_printf("Playing %s", launch_item_get_title(item));
	launch_gtk_window_toast(window, text);
	return TRUE;
}

typedef struct
{
	LaunchGtkWindow *window;
	gboolean         played;
} WatchedJob;

static void
on_watched(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	WatchedJob *job = user_data;
	g_autoptr(GError) error = NULL;

	if (!launch_media_manager_set_played_finish(LAUNCH_MEDIA_MANAGER(source), result, &error))
		launch_gtk_window_toast(job->window, error->message);
	else
		launch_gtk_window_toast(job->window, job->played ? "Marked watched" : "Marked unwatched");
	g_object_unref(job->window);
	g_free(job);
}

/* marks @entry_ref (or the item) watched or not, in the background */
static void
set_watched(
	LaunchGtkWindow *window,
	LaunchItem      *item,
	const gchar     *entry_ref,
	gboolean         played
){
	WatchedJob *job = g_new0(WatchedJob, 1);

	job->window = g_object_ref(window);
	job->played = played;
	launch_media_manager_set_played_async(media_of(window), item, entry_ref, played, NULL, on_watched, job);
}

/**
 * launch_gtk_media_toggle_watched:
 * @window: the main window
 * @item: a media item
 */
void
launch_gtk_media_toggle_watched(
	LaunchGtkWindow *window,
	LaunchItem      *item
){
	LaunchLibrary *library = launch_app_get_library(launch_gtk_window_get_app(window));
	g_autofree gchar *played = launch_library_get_metadata(library, launch_item_get_id(item), "media_played");

	set_watched(window, item, NULL, g_strcmp0(played, "true") != 0);
}

/* -- choosing an episode --------------------------------------------------------- */

typedef struct
{
	LaunchGtkWindow *window;
	LaunchItem      *item;
	GPtrArray       *seasons;   /* in order */
	GHashTable      *episodes;  /* season ref -> GPtrArray */
	guint            pending;
} Chooser;

static void
chooser_free(
	Chooser *c
){
	g_object_unref(c->window);
	g_object_unref(c->item);
	g_clear_pointer(&c->seasons, g_ptr_array_unref);
	g_clear_pointer(&c->episodes, g_hash_table_unref);
	g_free(c);
}

/* every episode (or track) as a minibuffer choice */
static void
chooser_offer(
	Chooser *c
){
	g_autofree gchar *prompt = g_strdup_printf("Play %s: ", launch_item_get_title(c->item));
	GPtrArray *candidates = g_ptr_array_new_with_free_func((GDestroyNotify)launch_candidate_free);
	guint i;

	for (i = 0; i < c->seasons->len; i++)
	{
		LaunchMediaEntry *s = g_ptr_array_index(c->seasons, i);
		GPtrArray *list = s->kind == LAUNCH_MEDIA_ENTRY_SEASON ? g_hash_table_lookup(c->episodes, s->ref) : NULL;
		guint e;

		if (s->kind != LAUNCH_MEDIA_ENTRY_SEASON)
		{
			g_autofree gchar *label = launch_media_entry_get_label(s);

			g_ptr_array_add(candidates, launch_candidate_new(s->ref, label, s->played ? "watched" : NULL));
			continue;
		}
		for (e = 0; list != NULL && e < list->len; e++)
		{
			LaunchMediaEntry *ep = g_ptr_array_index(list, e);
			g_autofree gchar *label = launch_media_entry_get_label(ep);

			g_ptr_array_add(candidates, launch_candidate_new(ep->ref, label,
			                                                 ep->played ? "watched"
			                                                 : (ep->position > 0 ? "in progress" : NULL)));
		}
	}
	launch_gtk_window_read_minibuffer(c->window, "play-episode", prompt, candidates);
}

static void
on_chooser_season(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	Chooser *c = user_data;
	g_autoptr(GError) error = NULL;
	GPtrArray *episodes;

	episodes = launch_media_manager_list_children_finish(LAUNCH_MEDIA_MANAGER(source), result, &error);
	if (episodes != NULL && episodes->len > 0)
	{
		LaunchMediaEntry *first = g_ptr_array_index(episodes, 0);

		if (first->parent_ref != NULL)
			g_hash_table_replace(c->episodes, g_strdup(first->parent_ref), episodes);
		else
			g_ptr_array_unref(episodes);
	}
	else if (episodes != NULL)
		g_ptr_array_unref(episodes);
	if (--c->pending > 0)
		return;
	chooser_offer(c);
	chooser_free(c);
}

static void
on_chooser_children(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	Chooser *c = user_data;
	g_autoptr(GError) error = NULL;
	guint i;

	c->seasons = launch_media_manager_list_children_finish(LAUNCH_MEDIA_MANAGER(source), result, &error);
	if (c->seasons == NULL)
	{
		launch_gtk_window_toast(c->window, error->message);
		chooser_free(c);
		return;
	}
	for (i = 0; i < c->seasons->len; i++)
	{
		LaunchMediaEntry *s = g_ptr_array_index(c->seasons, i);

		if (s->kind != LAUNCH_MEDIA_ENTRY_SEASON)
			continue;
		c->pending++;
		launch_media_manager_list_children_async(LAUNCH_MEDIA_MANAGER(source), c->item, s->ref, NULL,
		                                         on_chooser_season, c);
	}
	if (c->pending == 0)
	{
		chooser_offer(c);
		chooser_free(c);
	}
}

/**
 * launch_gtk_media_choose_episode:
 * @window: the main window
 * @item: a show or album
 *
 * Reads the episodes (or tracks) and offers them in the minibuffer.
 */
void
launch_gtk_media_choose_episode(
	LaunchGtkWindow *window,
	LaunchItem      *item
){
	Chooser *c = g_new0(Chooser, 1);

	c->window = g_object_ref(window);
	c->item = g_object_ref(item);
	c->episodes = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_ptr_array_unref);
	launch_gtk_window_toast(window, "Reading episodes…");
	launch_media_manager_list_children_async(media_of(window), item, NULL, NULL, on_chooser_children, c);
}

/* -- the item's section ---------------------------------------------------------- */

typedef struct
{
	LaunchGtkWindow *window;
	LaunchItem      *item;
	GtkWidget       *list;      /* seasons or tracks */
} Section;

static void
section_free(
	gpointer data
){
	Section *s = data;

	g_object_unref(s->window);
	g_object_unref(s->item);
	g_free(s);
}

/* the buttons of entry rows carry what they act on */
static void
on_entry_play(
	GtkButton *button,
	gpointer   user_data
){
	Section *s = user_data;
	g_autoptr(GError) error = NULL;

	if (!launch_gtk_media_play(s->window, s->item, g_object_get_data(G_OBJECT(button), "ref"), -1, &error))
		launch_gtk_window_toast(s->window, error->message);
}

static void
on_entry_watched(
	GtkButton *button,
	gpointer   user_data
){
	Section *s = user_data;

	set_watched(s->window, s->item, g_object_get_data(G_OBJECT(button), "ref"),
	            GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "played")) == 0);
}

/* one episode or track: number, title, state; Play and watched buttons */
static GtkWidget *
entry_row(
	Section          *s,
	LaunchMediaEntry *e
){
	g_autofree gchar *title = NULL;
	g_autofree gchar *escaped = NULL;
	g_autofree gchar *length = clock_text(e->duration);
	g_autofree gchar *where = clock_text(e->position);
	g_autofree gchar *subtitle = NULL;
	GtkWidget *row = adw_action_row_new();
	GtkWidget *play = gtk_button_new_from_icon_name("media-playback-start-symbolic");
	GtkWidget *watched = gtk_button_new_from_icon_name(e->played ? "edit-undo-symbolic" : "object-select-symbolic");

	title = e->index > 0 ? g_strdup_printf("%d. %s", e->index, e->title) : g_strdup(e->title);
	escaped = g_markup_escape_text(title, -1);
	if (e->played)
		subtitle = g_strdup_printf("%s · watched", length);
	else if (e->position > 0)
		subtitle = g_strdup_printf("%s of %s", where, length);
	else
		subtitle = g_strdup(e->duration > 0 ? length : "");
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), escaped);
	adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle);
	adw_action_row_add_prefix(ADW_ACTION_ROW(row),
	                          gtk_image_new_from_icon_name(e->played ? "emblem-ok-symbolic"
	                                                       : (e->position > 0 ? "media-playback-pause-symbolic"
	                                                                          : "media-record-symbolic")));
	if (e->played)
		gtk_widget_add_css_class(row, "dim-label");
	gtk_widget_set_valign(play, GTK_ALIGN_CENTER);
	gtk_widget_set_valign(watched, GTK_ALIGN_CENTER);
	gtk_widget_add_css_class(play, "flat");
	gtk_widget_add_css_class(watched, "flat");
	gtk_widget_set_tooltip_text(play, "Play");
	gtk_widget_set_tooltip_text(watched, e->played ? "Mark unwatched" : "Mark watched");
	g_object_set_data_full(G_OBJECT(play), "ref", g_strdup(e->ref), g_free);
	g_object_set_data_full(G_OBJECT(watched), "ref", g_strdup(e->ref), g_free);
	g_object_set_data(G_OBJECT(watched), "played", GINT_TO_POINTER(e->played));
	g_signal_connect(play, "clicked", G_CALLBACK(on_entry_play), s);
	g_signal_connect(watched, "clicked", G_CALLBACK(on_entry_watched), s);
	adw_action_row_add_suffix(ADW_ACTION_ROW(row), watched);
	adw_action_row_add_suffix(ADW_ACTION_ROW(row), play);
	return row;
}

/* a season's episodes arrived: into its expander */
static void
fill_season(
	Section   *s,
	GtkWidget *expander,
	GPtrArray *episodes
){
	guint i;

	for (i = 0; i < episodes->len; i++)
		adw_expander_row_add_row(ADW_EXPANDER_ROW(expander), entry_row(s, g_ptr_array_index(episodes, i)));
	g_object_set_data(G_OBJECT(expander), "launch-filled", GINT_TO_POINTER(1));
}

static void
on_season_loaded(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GtkWidget) expander = user_data;
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) episodes = NULL;
	Section *s;

	episodes = launch_media_manager_list_children_finish(LAUNCH_MEDIA_MANAGER(source), result, &error);
	if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		return;
	s = g_object_get_data(G_OBJECT(expander), "launch-section");
	if (s == NULL)
		return;
	if (episodes == NULL)
	{
		adw_expander_row_set_subtitle(ADW_EXPANDER_ROW(expander), error->message);
		return;
	}
	cache_store(media_of(s->window), s->item, g_object_get_data(G_OBJECT(expander), "ref"), episodes);
	fill_season(s, expander, episodes);
}

/* a season opened: its episodes, from the cache or the server */
static void
on_season_expanded(
	GObject    *object,
	GParamSpec *pspec,
	gpointer    user_data
){
	GtkWidget *expander = GTK_WIDGET(object);
	Section *s = user_data;
	const gchar *ref = g_object_get_data(object, "ref");
	g_autoptr(GPtrArray) cached = NULL;

	(void)pspec;
	if (!adw_expander_row_get_expanded(ADW_EXPANDER_ROW(expander)) ||
	    g_object_get_data(object, "launch-filled") != NULL || g_object_get_data(object, "launch-loading") != NULL)
		return;
	cached = cache_lookup(media_of(s->window), s->item, ref);
	if (cached != NULL)
	{
		fill_season(s, expander, cached);
		return;
	}
	g_object_set_data(object, "launch-loading", GINT_TO_POINTER(1));
	launch_media_manager_list_children_async(media_of(s->window), s->item, ref, widget_cancellable(expander),
	                                         on_season_loaded, g_object_ref(expander));
}

/* the item's children: seasons as expanders (the first unwatched one open), or tracks */
static void
show_children(
	Section   *s,
	GPtrArray *children
){
	gboolean opened = FALSE;
	GtkWidget *child;
	guint i;

	while ((child = gtk_widget_get_first_child(s->list)) != NULL)
		gtk_list_box_remove(GTK_LIST_BOX(s->list), child);
	if (children->len == 0)
	{
		GtkWidget *row = adw_action_row_new();

		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), "Nothing on the server");
		gtk_list_box_append(GTK_LIST_BOX(s->list), row);
	}
	for (i = 0; i < children->len; i++)
	{
		LaunchMediaEntry *e = g_ptr_array_index(children, i);
		GtkWidget *expander;
		g_autofree gchar *subtitle = NULL;
		g_autofree gchar *escaped = NULL;

		if (e->kind != LAUNCH_MEDIA_ENTRY_SEASON)
		{
			gtk_list_box_append(GTK_LIST_BOX(s->list), entry_row(s, e));
			continue;
		}
		expander = adw_expander_row_new();
		escaped = g_markup_escape_text(e->title, -1);
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(expander), escaped);
		subtitle = e->unplayed > 0 ? g_strdup_printf("%d unwatched", e->unplayed) : g_strdup("watched");
		adw_expander_row_set_subtitle(ADW_EXPANDER_ROW(expander), subtitle);
		g_object_set_data_full(G_OBJECT(expander), "ref", g_strdup(e->ref), g_free);
		g_object_set_data(G_OBJECT(expander), "launch-section", s);
		g_signal_connect(expander, "notify::expanded", G_CALLBACK(on_season_expanded), s);
		gtk_list_box_append(GTK_LIST_BOX(s->list), expander);
		/* open the season to watch next */
		if (!opened && e->unplayed > 0)
		{
			adw_expander_row_set_expanded(ADW_EXPANDER_ROW(expander), TRUE);
			opened = TRUE;
		}
	}
}

static void
on_children_loaded(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GtkWidget) list = user_data;
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) children = NULL;
	Section *s;

	children = launch_media_manager_list_children_finish(LAUNCH_MEDIA_MANAGER(source), result, &error);
	if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		return;
	s = g_object_get_data(G_OBJECT(list), "launch-section");
	if (s == NULL)
		return;
	if (children == NULL)
	{
		GtkWidget *child;
		GtkWidget *row = adw_action_row_new();
		g_autofree gchar *escaped = g_markup_escape_text(error->message, -1);

		while ((child = gtk_widget_get_first_child(s->list)) != NULL)
			gtk_list_box_remove(GTK_LIST_BOX(s->list), child);
		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), "The server did not answer");
		adw_action_row_set_subtitle(ADW_ACTION_ROW(row), escaped);
		gtk_list_box_append(GTK_LIST_BOX(s->list), row);
		return;
	}
	cache_store(media_of(s->window), s->item, NULL, children);
	show_children(s, children);
}

static void
on_resume(
	GtkButton *button,
	gpointer   user_data
){
	Section *s = user_data;
	g_autoptr(GError) error = NULL;
	LaunchMediaEntry *next = launch_gtk_window_get_continue_entry(s->window, s->item);
	gint64 start = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "from-start")) ? 0 : -1;

	/* a show resumes the episode continue watching named, if read */
	if (!launch_gtk_media_play(s->window, s->item,
	                           next != NULL && next->kind != LAUNCH_MEDIA_ENTRY_MOVIE && start < 0 ? next->ref : NULL,
	                           start, &error))
		launch_gtk_window_toast(s->window, error->message);
}

static void
on_item_watched(
	GtkButton *button,
	gpointer   user_data
){
	Section *s = user_data;

	(void)button;
	launch_gtk_media_toggle_watched(s->window, s->item);
}

/**
 * launch_gtk_media_section:
 * @window: the main window
 * @item: an item
 *
 * Returns: (transfer floating) (nullable): the media section, or %NULL
 *   when @item is not on a media server
 */
GtkWidget *
launch_gtk_media_section(
	LaunchGtkWindow *window,
	LaunchItem      *item
){
	LaunchMediaManager *media = media_of(window);
	LaunchLibrary *library = launch_app_get_library(launch_gtk_window_get_app(window));
	const gchar *id = launch_item_get_id(item);
	g_autofree gchar *server = NULL;
	g_autofree gchar *played = NULL;
	g_autofree gchar *position = NULL;
	g_autofree gchar *duration = NULL;
	g_autofree gchar *subtitle = NULL;
	g_autoptr(GPtrArray) cached = NULL;
	LaunchItemKind kind = launch_item_get_kind(item);
	gboolean watched;
	gint64 pos;
	gint64 len;
	GtkWidget *box;
	GtkWidget *title;
	GtkWidget *list;
	GtkWidget *row;
	GtkWidget *resume;
	GtkWidget *restart;
	GtkWidget *mark;
	Section *s;

	if (media == NULL || !launch_media_manager_owns_item(media, item))
		return NULL;
	server = launch_library_get_metadata(library, id, "server");
	played = launch_library_get_metadata(library, id, "media_played");
	position = launch_library_get_metadata(library, id, "media_position");
	duration = launch_library_get_metadata(library, id, "media_duration");
	watched = g_strcmp0(played, "true") == 0;
	pos = position != NULL ? g_ascii_strtoll(position, NULL, 10) : 0;
	len = duration != NULL ? g_ascii_strtoll(duration, NULL, 10) : 0;

	s = g_new0(Section, 1);
	s->window = g_object_ref(window);
	s->item = g_object_ref(item);
	box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_add_css_class(box, "launch-media");
	g_object_set_data_full(G_OBJECT(box), "launch-media-section", s, section_free);

	/* where it was left, and what to do */
	title = gtk_label_new("Playback");
	gtk_widget_add_css_class(title, "launch-section-title");
	gtk_label_set_xalign(GTK_LABEL(title), 0.0f);
	gtk_box_append(GTK_BOX(box), title);
	list = gtk_list_box_new();
	gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
	gtk_widget_add_css_class(list, "boxed-list");
	row = adw_action_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), server != NULL ? server : launch_item_get_provider(item));
	if (kind == LAUNCH_ITEM_KIND_MOVIE && pos > 0 && len > 0)
	{
		g_autofree gchar *where = clock_text(pos);
		g_autofree gchar *length = clock_text(len);

		subtitle = g_strdup_printf("%s of %s", where, length);
	}
	else if (watched)
		subtitle = g_strdup("watched");
	else if (kind == LAUNCH_ITEM_KIND_MOVIE && len > 0)
		subtitle = clock_text(len);
	else
		subtitle = g_strdup(kind == LAUNCH_ITEM_KIND_ALBUM ? "plays every track" : "plays the next episode");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle);
	adw_action_row_add_prefix(ADW_ACTION_ROW(row), gtk_image_new_from_icon_name("network-server-symbolic"));

	resume = gtk_button_new_with_label(pos > 0 && !watched ? "Resume" : "Play");
	gtk_widget_add_css_class(resume, "suggested-action");
	restart = gtk_button_new_from_icon_name("media-skip-backward-symbolic");
	gtk_widget_set_tooltip_text(restart, "Play from the start");
	g_object_set_data(G_OBJECT(restart), "from-start", GINT_TO_POINTER(1));
	mark = gtk_button_new_from_icon_name(watched ? "edit-undo-symbolic" : "object-select-symbolic");
	gtk_widget_set_tooltip_text(mark, watched ? "Mark unwatched" : "Mark watched");
	gtk_widget_add_css_class(restart, "flat");
	gtk_widget_add_css_class(mark, "flat");
	gtk_widget_set_valign(resume, GTK_ALIGN_CENTER);
	gtk_widget_set_valign(restart, GTK_ALIGN_CENTER);
	gtk_widget_set_valign(mark, GTK_ALIGN_CENTER);
	g_signal_connect(resume, "clicked", G_CALLBACK(on_resume), s);
	g_signal_connect(restart, "clicked", G_CALLBACK(on_resume), s);
	g_signal_connect(mark, "clicked", G_CALLBACK(on_item_watched), s);
	adw_action_row_add_suffix(ADW_ACTION_ROW(row), mark);
	adw_action_row_add_suffix(ADW_ACTION_ROW(row), restart);
	adw_action_row_add_suffix(ADW_ACTION_ROW(row), resume);
	gtk_list_box_append(GTK_LIST_BOX(list), row);
	gtk_box_append(GTK_BOX(box), list);
	if (kind == LAUNCH_ITEM_KIND_MOVIE && pos > 0 && len > 0 && !watched)
	{
		GtkWidget *bar = gtk_progress_bar_new();

		gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(bar), CLAMP((gdouble)pos / (gdouble)len, 0.0, 1.0));
		gtk_widget_set_margin_top(bar, 6);
		gtk_widget_add_css_class(bar, "launch-media-progress");
		gtk_box_append(GTK_BOX(box), bar);
	}

	/* a show's seasons, an album's tracks */
	if (kind == LAUNCH_ITEM_KIND_SHOW || kind == LAUNCH_ITEM_KIND_ALBUM)
	{
		GtkWidget *loading = adw_action_row_new();

		title = gtk_label_new(kind == LAUNCH_ITEM_KIND_SHOW ? "Episodes" : "Tracks");
		gtk_widget_add_css_class(title, "launch-section-title");
		gtk_label_set_xalign(GTK_LABEL(title), 0.0f);
		gtk_box_append(GTK_BOX(box), title);
		s->list = gtk_list_box_new();
		gtk_list_box_set_selection_mode(GTK_LIST_BOX(s->list), GTK_SELECTION_NONE);
		gtk_widget_add_css_class(s->list, "boxed-list");
		g_object_set_data(G_OBJECT(s->list), "launch-section", s);
		gtk_box_append(GTK_BOX(box), s->list);
		cached = cache_lookup(media, item, NULL);
		if (cached != NULL)
			show_children(s, cached);
		else
		{
			adw_preferences_row_set_title(ADW_PREFERENCES_ROW(loading), "Asking the server…");
			gtk_list_box_append(GTK_LIST_BOX(s->list), loading);
			launch_media_manager_list_children_async(media, item, NULL, widget_cancellable(s->list), on_children_loaded,
			                                         g_object_ref(s->list));
		}
	}
	return box;
}

/* -- the servers dialog ---------------------------------------------------------- */

typedef struct
{
	LaunchGtkWindow    *window;
	LaunchMediaManager *media;
	AdwDialog          *dialog;
	GtkStack           *stack;
	GtkWidget          *servers;    /* the list page's group */
	GPtrArray          *rows;       /* the server rows, for refreshing */
	GtkWidget          *empty;
	/* the add page */
	GtkWidget          *backend;    /* AdwComboRow */
	GtkWidget          *url;
	GtkWidget          *name;
	GtkWidget          *verify;
	GtkWidget          *method;     /* AdwComboRow */
	GtkWidget          *user;
	GtkWidget          *secret;
	GtkWidget          *status;
	GtkWidget          *code;
	GtkWidget          *link;
	GtkWidget          *choices;    /* the discovered servers */
	GtkWidget          *sign_in;
	GCancellable       *cancellable;
	/* a sign-in in progress */
	LaunchMediaServer  *server;
	LaunchMediaLogin   *login;
	gchar              *account;    /* a PIN's account token */
	GPtrArray          *discovered;
	guint               poll;
	GPtrArray          *methods;    /* the method combo's LaunchMediaLoginMethod values */
} ServersDialog;

static void refresh_servers(ServersDialog *d);
static void show_list(ServersDialog *d);

static void
reset_sign_in(
	ServersDialog *d
){
	g_clear_handle_id(&d->poll, g_source_remove);
	g_clear_pointer(&d->server, launch_media_server_free);
	g_clear_pointer(&d->login, launch_media_login_free);
	g_clear_pointer(&d->account, g_free);
	g_clear_pointer(&d->discovered, g_ptr_array_unref);
}

static void
servers_dialog_free(
	gpointer data
){
	ServersDialog *d = data;

	g_cancellable_cancel(d->cancellable);
	g_object_unref(d->cancellable);
	reset_sign_in(d);
	g_signal_handlers_disconnect_by_data(d->media, d);
	g_object_unref(d->media);
	g_object_unref(d->window);
	g_clear_pointer(&d->rows, g_ptr_array_unref);
	g_clear_pointer(&d->methods, g_ptr_array_unref);
	g_free(d);
}

static void
set_status(
	ServersDialog *d,
	const gchar   *text,
	gboolean       error
){
	gtk_label_set_text(GTK_LABEL(d->status), text != NULL ? text : "");
	if (error)
		gtk_widget_add_css_class(d->status, "error");
	else
		gtk_widget_remove_css_class(d->status, "error");
}

/* the backend chosen on the add page */
static LaunchMediaBackend *
chosen_backend(
	ServersDialog *d
){
	g_autoptr(GPtrArray) backends = launch_media_manager_list_backends(d->media);
	guint index = adw_combo_row_get_selected(ADW_COMBO_ROW(d->backend));

	return index < backends->len ? g_ptr_array_index(backends, index) : NULL;
}

/* the sign-in methods of the chosen backend, into the method combo */
static void
fill_methods(
	ServersDialog *d
){
	LaunchMediaBackend *backend = chosen_backend(d);
	LaunchMediaCapabilities caps = backend != NULL ? launch_media_backend_get_capabilities(backend) : 0;
	GtkStringList *labels = gtk_string_list_new(NULL);

	g_ptr_array_set_size(d->methods, 0);
	if (caps & LAUNCH_MEDIA_CAN_PIN)
	{
		gtk_string_list_append(labels, "Sign in with plex.tv");
		g_ptr_array_add(d->methods, GINT_TO_POINTER(LAUNCH_MEDIA_LOGIN_PIN));
	}
	if (caps & LAUNCH_MEDIA_CAN_PASSWORD)
	{
		gtk_string_list_append(labels, "User name and password");
		g_ptr_array_add(d->methods, GINT_TO_POINTER(LAUNCH_MEDIA_LOGIN_PASSWORD));
	}
	if (caps & LAUNCH_MEDIA_CAN_QUICK_CONNECT)
	{
		gtk_string_list_append(labels, "Quick Connect (a code)");
		g_ptr_array_add(d->methods, GINT_TO_POINTER(LAUNCH_MEDIA_LOGIN_QUICK_CONNECT));
	}
	if (caps & LAUNCH_MEDIA_CAN_TOKEN)
	{
		gtk_string_list_append(labels, "A token or API key");
		g_ptr_array_add(d->methods, GINT_TO_POINTER(LAUNCH_MEDIA_LOGIN_TOKEN));
	}
	adw_combo_row_set_model(ADW_COMBO_ROW(d->method), G_LIST_MODEL(labels));
	g_object_unref(labels);
}

static LaunchMediaLoginMethod
chosen_method(
	ServersDialog *d
){
	guint index = adw_combo_row_get_selected(ADW_COMBO_ROW(d->method));

	return index < d->methods->len ? (LaunchMediaLoginMethod)GPOINTER_TO_INT(g_ptr_array_index(d->methods, index))
	                               : LAUNCH_MEDIA_LOGIN_TOKEN;
}

/* which fields the method needs */
static void
update_fields(
	ServersDialog *d
){
	LaunchMediaLoginMethod method = chosen_method(d);
	LaunchMediaBackend *backend = chosen_backend(d);
	gboolean discovers = backend != NULL && (launch_media_backend_get_capabilities(backend) & LAUNCH_MEDIA_CAN_DISCOVER);

	gtk_widget_set_visible(d->user, method == LAUNCH_MEDIA_LOGIN_PASSWORD);
	gtk_widget_set_visible(d->secret, method == LAUNCH_MEDIA_LOGIN_PASSWORD || method == LAUNCH_MEDIA_LOGIN_TOKEN);
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(d->secret),
	                              method == LAUNCH_MEDIA_LOGIN_PASSWORD ? "Password" : "Token or API key");
	/* plex.tv finds the address itself */
	gtk_widget_set_visible(d->url, !(discovers && method == LAUNCH_MEDIA_LOGIN_PIN));
}

static void
on_backend_changed(
	GObject    *object,
	GParamSpec *pspec,
	gpointer    user_data
){
	(void)object;
	(void)pspec;
	fill_methods(user_data);
	update_fields(user_data);
}

static void
on_method_changed(
	GObject    *object,
	GParamSpec *pspec,
	gpointer    user_data
){
	(void)object;
	(void)pspec;
	update_fields(user_data);
}

/* the work of a sign-in step, on a worker thread */
typedef enum
{
	STEP_BEGIN,
	STEP_FINISH,
	STEP_CHOOSE
} Step;

typedef struct
{
	ServersDialog          *d;
	Step                    step;
	LaunchMediaManager     *media;
	LaunchMediaServer      *server;      /* worked on, then handed back */
	LaunchMediaLogin       *login;
	LaunchMediaDiscovered  *chosen;
	LaunchMediaLoginStatus  status;
	gchar                  *token;
	GPtrArray              *discovered;
	GError                 *error;
} StepJob;

static void
step_job_free(
	gpointer data
){
	StepJob *job = data;

	g_object_unref(job->media);
	launch_media_server_free(job->server);
	launch_media_login_free(job->login);
	if (job->chosen != NULL)
		launch_media_discovered_free(job->chosen);
	g_free(job->token);
	g_clear_pointer(&job->discovered, g_ptr_array_unref);
	g_clear_error(&job->error);
	g_free(job);
}

static void
step_thread(
	GTask        *task,
	gpointer      source,
	gpointer      task_data,
	GCancellable *cancellable
){
	StepJob *job = task_data;

	(void)source;
	switch (job->step)
	{
	case STEP_BEGIN:
		job->status = launch_media_manager_login_begin(job->media, job->server, job->login, cancellable, &job->error)
		              ? LAUNCH_MEDIA_LOGIN_PENDING : LAUNCH_MEDIA_LOGIN_FAILED;
		break;
	case STEP_FINISH:
		job->status = launch_media_manager_login_finish(job->media, job->server, job->login, &job->token, cancellable,
		                                                &job->error);
		/* a plex.tv account: its servers */
		if (job->status == LAUNCH_MEDIA_LOGIN_DONE &&
		    (job->login->method == LAUNCH_MEDIA_LOGIN_PIN ||
		     (job->server->url == NULL || *job->server->url == '\0')))
		{
			job->discovered = launch_media_manager_discover(job->media, job->server, job->token, cancellable,
			                                                &job->error);
			if (job->discovered == NULL)
				job->status = LAUNCH_MEDIA_LOGIN_FAILED;
		}
		break;
	case STEP_CHOOSE:
		job->status = launch_media_manager_choose_address(job->media, job->server, job->chosen, cancellable,
		                                                  &job->error)
		              ? LAUNCH_MEDIA_LOGIN_DONE : LAUNCH_MEDIA_LOGIN_FAILED;
		if (job->status == LAUNCH_MEDIA_LOGIN_DONE)
			job->token = g_strdup(job->chosen->token);
		break;
	}
	g_task_return_boolean(task, TRUE);
}

static void on_step_done(GObject *source, GAsyncResult *result, gpointer user_data);

/* runs one step on a worker with copies of the sign-in */
static void
run_step(
	ServersDialog         *d,
	Step                   step,
	LaunchMediaDiscovered *chosen
){
	g_autoptr(GTask) task = NULL;
	StepJob *job = g_new0(StepJob, 1);

	job->d = d;
	job->step = step;
	job->media = g_object_ref(d->media);
	job->server = launch_media_server_copy(d->server);
	job->login = launch_media_login_copy(d->login);
	job->chosen = chosen != NULL ? launch_media_discovered_copy(chosen) : NULL;
	gtk_widget_set_sensitive(d->sign_in, FALSE);
	task = g_task_new(NULL, d->cancellable, on_step_done, NULL);
	g_task_set_task_data(task, job, step_job_free);
	g_task_run_in_thread(task, step_thread);
}

static gboolean
on_poll(
	gpointer user_data
){
	ServersDialog *d = user_data;

	d->poll = 0;
	run_step(d, STEP_FINISH, NULL);
	return G_SOURCE_REMOVE;
}

static void
on_added_synced(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(LaunchGtkWindow) window = user_data;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *text = NULL;
	guint added;

	if (!launch_media_manager_sync_finish(LAUNCH_MEDIA_MANAGER(source), result, &added, NULL, NULL, &error))
		text = g_strdup_printf("Sync: %s", error->message);
	else
		text = g_strdup_printf("%u item%s added from the server", added, added == 1 ? "" : "s");
	launch_gtk_window_toast(window, text);
}

/* signed in: store the server and its token, sync it, back to the list */
static void
add_signed_in(
	ServersDialog *d,
	const gchar   *token
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *name = NULL;

	name = g_strdup(gtk_editable_get_text(GTK_EDITABLE(d->name)));
	if (*name != '\0')
	{
		g_free(d->server->name);
		d->server->name = g_steal_pointer(&name);
	}
	if (!launch_media_manager_add_server(d->media, d->server, token, &error))
	{
		set_status(d, error->message, TRUE);
		return;
	}
	launch_media_manager_sync_async(d->media, d->server->id, TRUE, NULL, on_added_synced, g_object_ref(d->window));
	reset_sign_in(d);
	show_list(d);
}

static void
on_choose(
	GtkButton *button,
	gpointer   user_data
){
	ServersDialog *d = user_data;
	guint index = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(button), "index"));

	if (d->discovered == NULL || index >= d->discovered->len)
		return;
	set_status(d, "Finding the address that answers…", FALSE);
	run_step(d, STEP_CHOOSE, g_ptr_array_index(d->discovered, index));
}

/* the account's servers to pick from */
static void
offer_discovered(
	ServersDialog *d
){
	GtkWidget *child;
	guint i;

	while ((child = gtk_widget_get_first_child(d->choices)) != NULL)
		gtk_list_box_remove(GTK_LIST_BOX(d->choices), child);
	for (i = 0; i < d->discovered->len; i++)
	{
		LaunchMediaDiscovered *found = g_ptr_array_index(d->discovered, i);
		g_autofree gchar *escaped = g_markup_escape_text(found->name != NULL ? found->name : "", -1);
		GtkWidget *row = adw_action_row_new();
		GtkWidget *add = gtk_button_new_with_label("Add");

		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), escaped);
		adw_action_row_set_subtitle(ADW_ACTION_ROW(row), found->owned ? "yours" : "shared with you");
		gtk_widget_set_valign(add, GTK_ALIGN_CENTER);
		g_object_set_data(G_OBJECT(add), "index", GUINT_TO_POINTER(i));
		g_signal_connect(add, "clicked", G_CALLBACK(on_choose), d);
		adw_action_row_add_suffix(ADW_ACTION_ROW(row), add);
		gtk_list_box_append(GTK_LIST_BOX(d->choices), row);
	}
	gtk_widget_set_visible(d->choices, TRUE);
	set_status(d, d->discovered->len > 0 ? "Choose the server to add" : "The account reaches no server",
	           d->discovered->len == 0);
}

static void
on_step_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	StepJob *job = g_task_get_task_data(G_TASK(result));
	ServersDialog *d;

	(void)source;
	(void)user_data;
	/* the dialog is gone (its cancellable, held by the task, was cancelled) */
	if (g_cancellable_is_cancelled(g_task_get_cancellable(G_TASK(result))))
		return;
	d = job->d;
	gtk_widget_set_sensitive(d->sign_in, TRUE);
	if (job->status == LAUNCH_MEDIA_LOGIN_FAILED)
	{
		g_clear_handle_id(&d->poll, g_source_remove);
		set_status(d, job->error != NULL ? job->error->message : "the sign-in failed", TRUE);
		gtk_widget_set_visible(d->code, FALSE);
		gtk_widget_set_visible(d->link, FALSE);
		return;
	}
	/* the worker may have filled the server (user, name, machine id) */
	launch_media_server_free(d->server);
	d->server = g_steal_pointer(&job->server);
	launch_media_login_free(d->login);
	d->login = g_steal_pointer(&job->login);

	if (job->step == STEP_BEGIN)
	{
		/* a code to show, then poll */
		if (d->login->method == LAUNCH_MEDIA_LOGIN_QUICK_CONNECT)
		{
			g_autofree gchar *markup = g_strdup_printf("<span size='xx-large' weight='bold'>%s</span>", d->login->code);

			gtk_label_set_markup(GTK_LABEL(d->code), markup);
			gtk_widget_set_visible(d->code, TRUE);
			set_status(d, "Approve this code in a signed-in Jellyfin client (Quick Connect)", FALSE);
		}
		else
		{
			gtk_link_button_set_uri(GTK_LINK_BUTTON(d->link), d->login->link);
			gtk_widget_set_visible(d->link, TRUE);
			set_status(d, "Open the link, sign in to plex.tv and approve librelaunch", FALSE);
		}
		d->poll = g_timeout_add_seconds((guint)MAX(d->login->interval, 1), on_poll, d);
		return;
	}
	if (job->step == STEP_FINISH && job->status == LAUNCH_MEDIA_LOGIN_PENDING)
	{
		d->poll = g_timeout_add_seconds((guint)MAX(d->login->interval, 1), on_poll, d);
		return;
	}
	if (job->discovered != NULL)
	{
		d->account = g_steal_pointer(&job->token);
		d->discovered = g_steal_pointer(&job->discovered);
		gtk_widget_set_visible(d->link, FALSE);
		offer_discovered(d);
		return;
	}
	add_signed_in(d, job->token);
}

static void
on_sign_in(
	GtkButton *button,
	gpointer   user_data
){
	ServersDialog *d = user_data;
	g_autoptr(GError) error = NULL;
	LaunchMediaBackend *backend = chosen_backend(d);
	LaunchMediaLoginMethod method = chosen_method(d);
	const gchar *url = gtk_editable_get_text(GTK_EDITABLE(d->url));

	(void)button;
	reset_sign_in(d);
	gtk_widget_set_visible(d->choices, FALSE);
	if (backend == NULL)
		return;
	d->server = launch_media_manager_new_server(d->media, launch_media_backend_get_id(backend), NULL,
	                                            gtk_widget_get_visible(d->url) ? url : NULL, &error);
	if (d->server == NULL)
	{
		set_status(d, error->message, TRUE);
		return;
	}
	if (gtk_widget_get_visible(d->url) && *url == '\0' && method != LAUNCH_MEDIA_LOGIN_TOKEN)
	{
		set_status(d, "Give the server's address", TRUE);
		return;
	}
	d->server->verify_tls = adw_switch_row_get_active(ADW_SWITCH_ROW(d->verify));
	d->login = launch_media_login_new(method, gtk_editable_get_text(GTK_EDITABLE(d->user)),
	                                  gtk_editable_get_text(GTK_EDITABLE(d->secret)));
	set_status(d, "Signing in…", FALSE);
	run_step(d, method == LAUNCH_MEDIA_LOGIN_QUICK_CONNECT || method == LAUNCH_MEDIA_LOGIN_PIN ? STEP_BEGIN : STEP_FINISH,
	         NULL);
}

/* -- the list page ---------------------------------------------------------------- */

static void
on_sync_one(
	GtkButton *button,
	gpointer   user_data
){
	ServersDialog *d = user_data;

	launch_gtk_window_toast(d->window, "Syncing…");
	launch_media_manager_sync_async(d->media, g_object_get_data(G_OBJECT(button), "id"), FALSE, NULL, on_added_synced,
	                                g_object_ref(d->window));
}

static void
on_enabled(
	GObject    *object,
	GParamSpec *pspec,
	gpointer    user_data
){
	ServersDialog *d = user_data;
	g_autoptr(LaunchMediaServer) server = launch_media_manager_get_server(d->media, g_object_get_data(object, "id"));
	g_autoptr(GError) error = NULL;

	(void)pspec;
	if (server == NULL)
		return;
	server->enabled = gtk_switch_get_active(GTK_SWITCH(object));
	if (!launch_media_manager_update_server(d->media, server, &error))
		launch_gtk_window_toast(d->window, error->message);
}

static void
on_remove_answered(
	AdwAlertDialog *alert,
	const gchar    *response,
	gpointer        user_data
){
	ServersDialog *d = user_data;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *text = NULL;
	guint removed = 0;

	if (g_strcmp0(response, "remove") != 0)
		return;
	if (!launch_media_manager_remove_server(d->media, g_object_get_data(G_OBJECT(alert), "id"), &removed, &error))
		text = g_strdup(error->message);
	else
		text = g_strdup_printf("Removed the server and %u item%s", removed, removed == 1 ? "" : "s");
	launch_gtk_window_toast(d->window, text);
}

static void
on_remove(
	GtkButton *button,
	gpointer   user_data
){
	ServersDialog *d = user_data;
	g_autoptr(LaunchMediaServer) server = launch_media_manager_get_server(d->media,
	                                                                      g_object_get_data(G_OBJECT(button), "id"));
	g_autofree gchar *heading = NULL;
	AdwDialog *alert;

	if (server == NULL)
		return;
	heading = g_strdup_printf("Remove %s?", server->name);
	alert = adw_alert_dialog_new(heading, "Its items leave the library with their notes and history, and its sign-in "
	                                      "is forgotten. The server itself is not touched.");
	adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(alert), "cancel", "Cancel", "remove", "Remove", NULL);
	adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(alert), "remove", ADW_RESPONSE_DESTRUCTIVE);
	adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(alert), "cancel");
	g_object_set_data_full(G_OBJECT(alert), "id", g_strdup(server->id), g_free);
	g_signal_connect(alert, "response", G_CALLBACK(on_remove_answered), d);
	adw_dialog_present(alert, GTK_WIDGET(d->window));
}

/* "Jellyfin · https://… · zach · synced 3 min ago" */
static gchar *
server_subtitle(
	LaunchMediaManager *media,
	LaunchMediaServer  *server
){
	LaunchMediaBackend *backend = launch_media_manager_get_backend(media, server->backend);
	gint64 now = g_get_real_time() / G_USEC_PER_SEC;
	g_autofree gchar *when = NULL;
	gint64 ago = now - server->last_sync;

	if (server->last_sync <= 0)
		when = g_strdup("never synced");
	else if (ago < 120)
		when = g_strdup("synced just now");
	else if (ago < 7200)
		when = g_strdup_printf("synced %" G_GINT64_FORMAT " min ago", ago / 60);
	else if (ago < 172800)
		when = g_strdup_printf("synced %" G_GINT64_FORMAT " h ago", ago / 3600);
	else
		when = g_strdup_printf("synced %" G_GINT64_FORMAT " days ago", ago / 86400);
	return g_strdup_printf("%s · %s%s%s · %s%s", backend != NULL ? launch_media_backend_get_name(backend) : server->backend,
	                       server->url, server->user_name != NULL && *server->user_name != '\0' ? " · " : "",
	                       server->user_name != NULL ? server->user_name : "", when,
	                       server->verify_tls ? "" : " · TLS not verified");
}

/* a library's "show in All items" switch */
static void
on_library_switch(
	GObject    *row,
	GParamSpec *pspec,
	gpointer    user_data
){
	ServersDialog *d = user_data;
	g_autoptr(GError) error = NULL;

	(void)pspec;
	if (!launch_media_manager_set_library_in_all_items(d->media, g_object_get_data(row, "server-id"),
	                                                   g_object_get_data(row, "library-id"),
	                                                   adw_switch_row_get_active(ADW_SWITCH_ROW(row)), &error))
		set_status(d, error->message, TRUE);
}

static void
refresh_servers(
	ServersDialog *d
){
	g_autoptr(GPtrArray) servers = launch_media_manager_list_servers(d->media, NULL);
	guint i;

	for (i = 0; i < d->rows->len; i++)
		adw_preferences_group_remove(ADW_PREFERENCES_GROUP(d->servers), g_ptr_array_index(d->rows, i));
	g_ptr_array_set_size(d->rows, 0);
	for (i = 0; i < servers->len; i++)
	{
		LaunchMediaServer *server = g_ptr_array_index(servers, i);
		g_autofree gchar *subtitle = server_subtitle(d->media, server);
		g_autofree gchar *title = g_markup_escape_text(server->name, -1);
		g_autofree gchar *escaped = g_markup_escape_text(subtitle, -1);
		g_autoptr(GPtrArray) libraries = launch_media_manager_list_libraries(d->media, server->id);
		/* a server with libraries opens into one switch per library */
		GtkWidget *row = libraries->len > 0 ? adw_expander_row_new() : adw_action_row_new();
		GtkWidget *sync = gtk_button_new_from_icon_name("view-refresh-symbolic");
		GtkWidget *remove = gtk_button_new_from_icon_name("user-trash-symbolic");
		GtkWidget *enabled = gtk_switch_new();
		GtkWidget *sign = gtk_image_new_from_icon_name(server->verify_tls ? "network-server-symbolic"
		                                                                  : "dialog-warning-symbolic");
		guint l;

		adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
		if (ADW_IS_EXPANDER_ROW(row))
		{
			adw_expander_row_set_subtitle(ADW_EXPANDER_ROW(row), escaped);
			adw_expander_row_add_prefix(ADW_EXPANDER_ROW(row), sign);
		}
		else
		{
			adw_action_row_set_subtitle(ADW_ACTION_ROW(row), escaped);
			adw_action_row_add_prefix(ADW_ACTION_ROW(row), sign);
		}
		for (l = 0; l < libraries->len; l++)
		{
			LaunchMediaLibrary *library = g_ptr_array_index(libraries, l);
			g_autofree gchar *name = g_markup_escape_text(library->name, -1);
			g_autofree gchar *about = g_strdup_printf("%s \xc2\xb7 %u items \xc2\xb7 show in All items",
			                                          launch_enum_to_nick(LAUNCH_TYPE_MEDIA_LIBRARY_KIND, library->kind),
			                                          library->items);
			GtkWidget *library_row = adw_switch_row_new();

			adw_preferences_row_set_title(ADW_PREFERENCES_ROW(library_row), name);
			adw_action_row_set_subtitle(ADW_ACTION_ROW(library_row), about);
			adw_switch_row_set_active(ADW_SWITCH_ROW(library_row), library->in_all_items);
			g_object_set_data_full(G_OBJECT(library_row), "server-id", g_strdup(server->id), g_free);
			g_object_set_data_full(G_OBJECT(library_row), "library-id", g_strdup(library->id), g_free);
			g_signal_connect(library_row, "notify::active", G_CALLBACK(on_library_switch), d);
			adw_expander_row_add_row(ADW_EXPANDER_ROW(row), library_row);
		}
		gtk_widget_set_tooltip_text(sync, "Sync now");
		gtk_widget_set_tooltip_text(remove, "Remove");
		gtk_widget_set_tooltip_text(enabled, "Sync this server");
		gtk_switch_set_active(GTK_SWITCH(enabled), server->enabled);
		gtk_widget_add_css_class(sync, "flat");
		gtk_widget_add_css_class(remove, "flat");
		gtk_widget_set_valign(sync, GTK_ALIGN_CENTER);
		gtk_widget_set_valign(remove, GTK_ALIGN_CENTER);
		gtk_widget_set_valign(enabled, GTK_ALIGN_CENTER);
		g_object_set_data_full(G_OBJECT(sync), "id", g_strdup(server->id), g_free);
		g_object_set_data_full(G_OBJECT(remove), "id", g_strdup(server->id), g_free);
		g_object_set_data_full(G_OBJECT(enabled), "id", g_strdup(server->id), g_free);
		g_signal_connect(sync, "clicked", G_CALLBACK(on_sync_one), d);
		g_signal_connect(remove, "clicked", G_CALLBACK(on_remove), d);
		g_signal_connect(enabled, "notify::active", G_CALLBACK(on_enabled), d);
		if (ADW_IS_EXPANDER_ROW(row))
		{
			adw_expander_row_add_suffix(ADW_EXPANDER_ROW(row), enabled);
			adw_expander_row_add_suffix(ADW_EXPANDER_ROW(row), sync);
			adw_expander_row_add_suffix(ADW_EXPANDER_ROW(row), remove);
		}
		else
		{
			adw_action_row_add_suffix(ADW_ACTION_ROW(row), enabled);
			adw_action_row_add_suffix(ADW_ACTION_ROW(row), sync);
			adw_action_row_add_suffix(ADW_ACTION_ROW(row), remove);
		}
		adw_preferences_group_add(ADW_PREFERENCES_GROUP(d->servers), row);
		g_ptr_array_add(d->rows, row);
	}
	gtk_widget_set_visible(d->empty, servers->len == 0);
	gtk_widget_set_visible(d->servers, servers->len > 0);
}

static void
on_servers_changed(
	LaunchMediaManager *media,
	gpointer            user_data
){
	(void)media;
	refresh_servers(user_data);
}

static void
on_synced_any(
	LaunchMediaManager *media,
	const gchar        *server_id,
	guint               added,
	guint               updated,
	guint               removed,
	gpointer            user_data
){
	(void)media;
	(void)server_id;
	(void)added;
	(void)updated;
	(void)removed;
	refresh_servers(user_data);
}

static void
show_list(
	ServersDialog *d
){
	refresh_servers(d);
	gtk_stack_set_visible_child_name(d->stack, "list");
}

static void
on_add_clicked(
	GtkButton *button,
	gpointer   user_data
){
	ServersDialog *d = user_data;

	(void)button;
	reset_sign_in(d);
	set_status(d, NULL, FALSE);
	gtk_widget_set_visible(d->code, FALSE);
	gtk_widget_set_visible(d->link, FALSE);
	gtk_widget_set_visible(d->choices, FALSE);
	gtk_stack_set_visible_child_name(d->stack, "add");
}

static void
on_back_clicked(
	GtkButton *button,
	gpointer   user_data
){
	(void)button;
	reset_sign_in(user_data);
	show_list(user_data);
}

/* the add page: backend, address, how to sign in */
static GtkWidget *
build_add_page(
	ServersDialog *d
){
	g_autoptr(GPtrArray) backends = launch_media_manager_list_backends(d->media);
	GtkStringList *names = gtk_string_list_new(NULL);
	GtkWidget *page = adw_preferences_page_new();
	GtkWidget *where = adw_preferences_group_new();
	GtkWidget *how = adw_preferences_group_new();
	GtkWidget *outcome = adw_preferences_group_new();
	GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	GtkWidget *back = gtk_button_new_with_label("Back");
	guint i;

	for (i = 0; i < backends->len; i++)
		gtk_string_list_append(names, launch_media_backend_get_name(g_ptr_array_index(backends, i)));
	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(where), "Server");
	d->backend = adw_combo_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(d->backend), "Kind");
	adw_combo_row_set_model(ADW_COMBO_ROW(d->backend), G_LIST_MODEL(names));
	g_object_unref(names);
	d->url = adw_entry_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(d->url), "Address (https://media.example.org:8920)");
	d->name = adw_entry_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(d->name), "Name (empty: the server's own)");
	d->verify = adw_switch_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(d->verify), "Verify its TLS certificate");
	adw_action_row_set_subtitle(ADW_ACTION_ROW(d->verify), "Turn off only for a self-signed server you trust");
	adw_switch_row_set_active(ADW_SWITCH_ROW(d->verify), TRUE);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(where), d->backend);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(where), d->url);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(where), d->name);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(where), d->verify);

	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(how), "Sign in");
	adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(how),
	                                      "The token is kept in your keyring (or a 0600 file), never in the "
	                                      "configuration or the library.");
	d->method = adw_combo_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(d->method), "With");
	d->user = adw_entry_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(d->user), "User name");
	d->secret = adw_password_entry_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(d->secret), "Password");
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(how), d->method);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(how), d->user);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(how), d->secret);

	d->status = gtk_label_new(NULL);
	gtk_label_set_wrap(GTK_LABEL(d->status), TRUE);
	gtk_label_set_xalign(GTK_LABEL(d->status), 0.0f);
	d->code = gtk_label_new(NULL);
	gtk_widget_set_visible(d->code, FALSE);
	gtk_widget_set_margin_top(d->code, 12);
	d->link = gtk_link_button_new_with_label("https://app.plex.tv", "Open plex.tv to approve");
	gtk_widget_set_visible(d->link, FALSE);
	d->choices = gtk_list_box_new();
	gtk_list_box_set_selection_mode(GTK_LIST_BOX(d->choices), GTK_SELECTION_NONE);
	gtk_widget_add_css_class(d->choices, "boxed-list");
	gtk_widget_set_visible(d->choices, FALSE);
	gtk_widget_set_margin_top(d->choices, 12);
	d->sign_in = gtk_button_new_with_label("Sign in");
	gtk_widget_add_css_class(d->sign_in, "suggested-action");
	gtk_widget_add_css_class(d->sign_in, "pill");
	gtk_widget_add_css_class(back, "pill");
	gtk_widget_set_halign(buttons, GTK_ALIGN_CENTER);
	gtk_widget_set_margin_top(buttons, 12);
	gtk_box_append(GTK_BOX(buttons), back);
	gtk_box_append(GTK_BOX(buttons), d->sign_in);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(outcome), d->status);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(outcome), d->code);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(outcome), d->link);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(outcome), d->choices);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(outcome), buttons);

	adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(where));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(how));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(outcome));
	g_signal_connect(d->backend, "notify::selected", G_CALLBACK(on_backend_changed), d);
	g_signal_connect(d->method, "notify::selected", G_CALLBACK(on_method_changed), d);
	g_signal_connect(d->sign_in, "clicked", G_CALLBACK(on_sign_in), d);
	g_signal_connect(back, "clicked", G_CALLBACK(on_back_clicked), d);
	fill_methods(d);
	update_fields(d);
	return page;
}

/* the list page: the servers, or a status page to add the first */
static GtkWidget *
build_list_page(
	ServersDialog *d
){
	GtkWidget *page = adw_preferences_page_new();
	GtkWidget *group = adw_preferences_group_new();
	GtkWidget *add = gtk_button_new_with_label("Add a server");

	d->servers = adw_preferences_group_new();
	adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(d->servers), "Servers");
	adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(d->servers),
	                                      "Movies, shows and albums of each server appear in the library; mpv plays "
	                                      "them and reports progress back.");
	d->empty = adw_status_page_new();
	adw_status_page_set_icon_name(ADW_STATUS_PAGE(d->empty), "network-server-symbolic");
	adw_status_page_set_title(ADW_STATUS_PAGE(d->empty), "No media servers");
	adw_status_page_set_description(ADW_STATUS_PAGE(d->empty),
	                                "Add a Jellyfin or Plex server (as many of each as you like).");
	gtk_widget_add_css_class(add, "suggested-action");
	gtk_widget_add_css_class(add, "pill");
	gtk_widget_set_halign(add, GTK_ALIGN_CENTER);
	g_signal_connect(add, "clicked", G_CALLBACK(on_add_clicked), d);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), d->empty);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), add);
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(d->servers));
	adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(group));
	return page;
}

/**
 * launch_gtk_media_servers_present:
 * @window: the main window
 *
 * Opens the Media servers dialog.
 */
void
launch_gtk_media_servers_present(
	LaunchGtkWindow *window
){
	ServersDialog *d = g_new0(ServersDialog, 1);
	GtkWidget *toolbar = adw_toolbar_view_new();
	GtkWidget *header = adw_header_bar_new();
	GtkWidget *add = gtk_button_new_from_icon_name("list-add-symbolic");

	d->window = g_object_ref(window);
	d->media = g_object_ref(media_of(window));
	d->rows = g_ptr_array_new();
	d->methods = g_ptr_array_new();
	d->cancellable = g_cancellable_new();
	d->stack = GTK_STACK(gtk_stack_new());
	gtk_stack_set_transition_type(d->stack, GTK_STACK_TRANSITION_TYPE_SLIDE_LEFT_RIGHT);
	gtk_stack_add_named(d->stack, build_list_page(d), "list");
	gtk_stack_add_named(d->stack, build_add_page(d), "add");
	gtk_widget_set_tooltip_text(add, "Add a server");
	g_signal_connect(add, "clicked", G_CALLBACK(on_add_clicked), d);
	adw_header_bar_pack_start(ADW_HEADER_BAR(header), add);
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), header);
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), GTK_WIDGET(d->stack));

	d->dialog = adw_dialog_new();
	adw_dialog_set_title(d->dialog, "Media servers");
	adw_dialog_set_content_width(d->dialog, 760);
	adw_dialog_set_content_height(d->dialog, 700);
	adw_dialog_set_child(d->dialog, toolbar);
	g_object_set_data_full(G_OBJECT(d->dialog), "launch-media-servers", d, servers_dialog_free);
	g_signal_connect(d->media, "servers-changed", G_CALLBACK(on_servers_changed), d);
	g_signal_connect(d->media, "synced", G_CALLBACK(on_synced_any), d);
	show_list(d);
	adw_dialog_present(d->dialog, GTK_WIDGET(window));
}
