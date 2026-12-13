/* launch-gtk-window.c - the main window
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Sidebar (views, collections, tags) | header with search | a grid of
 * covers or a list, pushed detail pages, a bar of running sessions, and
 * an Emacs-style minibuffer with which-key over the bottom.  Every action
 * is a named command in a LaunchCommands registry; keys (doom, emacs or
 * vim profile), buttons and M-x all run those commands.
 */

#include <string.h>
#include "launch-gtk-private.h"

typedef enum
{
	VIEW_LIBRARY,
	VIEW_FAVORITES,
	VIEW_RECENT,
	VIEW_RUNNING,
	VIEW_COLLECTION,
	VIEW_TAG,
	VIEW_QUERY,
	VIEW_PROVIDER,
	VIEW_CONTINUE,
	VIEW_SERVER,
	VIEW_MEDIA_LIBRARY, /* view_arg: "SERVER-ID:LIBRARY-ID" */
	VIEW_HEALTH         /* items launch_service_check_health() reports */
} ViewKind;

struct _LaunchGtkWindow
{
	AdwApplicationWindow  parent_instance;

	LaunchApp            *app;
	LaunchConfig         *config;
	LaunchLibrary        *library;
	GtkWidget            *item_menu;     /* weak: the open item menu */
	GtkWidget            *jump_back;     /* the "Jump back in" row */
	GtkWidget            *jump_tiles;    /* its tiles */
	gchar                *jump_ids;      /* the ids it shows, to skip rebuilds */
	GHashTable           *health;        /* item id -> what is wrong; NULL until checked */
	guint                 health_counts[3]; /* issues by LaunchHealthKind */
	guint                 health_timer;  /* the debounced check */
	LaunchService        *service;
	LaunchKeymap         *keymap;
	LaunchCommands       *commands;
	LaunchMinibuffer     *minibuffer;

	AdwToastOverlay      *toasts;
	AdwOverlaySplitView  *split;
	AdwNavigationView    *nav;
	GtkListBox           *sidebar;
	GtkSearchEntry       *search;
	GtkStack             *views;
	GtkGridView          *grid;
	GtkListView          *list;
	GtkSingleSelection   *selection;
	GtkCustomFilter      *filter;
	GtkCustomSorter      *sorter;
	GtkLabel             *heading;
	GtkLabel             *subheading;
	GtkButton            *view_button;
	guint                 library_idle;     /* coalesced item signals: heading and sidebar */
	gboolean              library_refilter; /* ...and the views, at that idle (All items rules changed) */
	GHashTable           *collapsed_servers; /* media server ids whose library tree is folded */

	ViewKind              view;
	gchar                *view_arg;      /* collection id, tag, or query */
	gchar                *view_title;
	GHashTable           *view_ids;      /* ids of a collection or query */
	GHashTable           *search_ids;    /* ids an LQL search ("| ...") returned */
	gchar                *search_error;  /* why the LQL search did not run */
	GHashTable           *continue_order;   /* item id -> position + 1 in continue watching */
	GHashTable           *continue_entries; /* item id -> LaunchMediaEntry to resume */
	GCancellable         *media_cancellable;
	gint                  card_size;

	GtkRevealer          *sessions_revealer;
	GtkBox               *sessions_box;
	guint                 session_timer;

	GtkWidget            *minibuffer_box;
	GtkLabel             *mb_prompt;
	GtkLabel             *mb_input;
	GtkLabel             *mb_count;
	GtkBox               *mb_rows;
	GtkWidget            *whichkey_box;
	GtkLabel             *whichkey_title;
	GtkGrid              *whichkey_grid;
	GtkLabel             *echo;
	guint                 echo_timeout;

	LaunchGamepad        *gamepad;       /* gamepad.enabled */
	gboolean              couch;         /* couch mode */
	GtkRevealer          *legend_revealer;
	GtkBox               *legend_box;
};

G_DEFINE_FINAL_TYPE(LaunchGtkWindow, launch_gtk_window, ADW_TYPE_APPLICATION_WINDOW)

static void refresh_sidebar(LaunchGtkWindow *self);
static void refresh_sessions(LaunchGtkWindow *self);
static void update_heading(LaunchGtkWindow *self);

/* -- filtering and sorting -------------------------------------------------- */

static gboolean
item_is_running(
	LaunchGtkWindow *self,
	LaunchItem      *item
){
	return launch_service_find_session(self->service, launch_item_get_id(item)) != NULL;
}

/* what the current view and the search show */
static gboolean
filter_item(
	gpointer object,
	gpointer user_data
){
	LaunchGtkWindow *self;
	LaunchItem *item;
	const gchar *text;
	g_autofree gchar *haystack = NULL;
	g_autofree gchar *tags = NULL;

	self = user_data;
	item = object;
	if (launch_item_get_hidden(item) && !self->config->ui.show_hidden)
		return FALSE;
	switch (self->view)
	{
	case VIEW_FAVORITES:
		if (!launch_item_get_favorite(item))
			return FALSE;
		break;
	case VIEW_RECENT:
		if (launch_item_get_last_played(item) == 0)
			return FALSE;
		break;
	case VIEW_RUNNING:
		if (!item_is_running(self, item))
			return FALSE;
		break;
	case VIEW_HEALTH:
		if (self->health == NULL || !g_hash_table_contains(self->health, launch_item_get_id(item)))
			return FALSE;
		break;
	case VIEW_TAG:
		if (!launch_item_has_tag(item, self->view_arg))
			return FALSE;
		break;
	case VIEW_PROVIDER:
		if (g_strcmp0(launch_item_get_provider(item), self->view_arg) != 0)
			return FALSE;
		break;
	case VIEW_COLLECTION:
	case VIEW_QUERY:
		if (self->view_ids == NULL || !g_hash_table_contains(self->view_ids, launch_item_get_id(item)))
			return FALSE;
		break;
	case VIEW_CONTINUE:
		if (self->continue_order == NULL || !g_hash_table_contains(self->continue_order, launch_item_get_id(item)))
			return FALSE;
		break;
	case VIEW_SERVER:
	{
		/* a server's items: their reference starts with its id */
		g_autofree gchar *prefix = g_strdup_printf("%s:", self->view_arg);

		if (!launch_media_manager_owns_item(launch_app_get_media(self->app), item) ||
		    !g_str_has_prefix(launch_item_get_provider_ref(item), prefix))
			return FALSE;
		break;
	}
	case VIEW_MEDIA_LIBRARY:
	{
		/* one library of one server: "SERVER:LIBRARY" */
		const gchar *colon = strchr(self->view_arg, ':');
		g_autofree gchar *prefix = colon != NULL ? g_strndup(self->view_arg, (gsize)(colon - self->view_arg + 1)) : NULL;
		g_autofree gchar *library = NULL;

		if (prefix == NULL || !launch_media_manager_owns_item(launch_app_get_media(self->app), item) ||
		    !g_str_has_prefix(launch_item_get_provider_ref(item), prefix))
			return FALSE;
		library = launch_media_manager_get_item_library(launch_app_get_media(self->app), item);
		if (g_strcmp0(library, colon + 1) != 0)
			return FALSE;
		break;
	}
	case VIEW_LIBRARY:
		/* All items: what the all_items rules and library switches allow */
		if (!launch_app_item_in_all_items(self->app, item))
			return FALSE;
		break;
	default:
		break;
	}
	/* the model is filtered once before the search entry exists */
	text = self->search != NULL ? gtk_editable_get_text(GTK_EDITABLE(self->search)) : NULL;
	if (text == NULL || *text == '\0')
		return TRUE;
	/* "| filter ..." is an LQL search: what the query returned */
	if (*text == '|')
		return self->search_ids == NULL || g_hash_table_contains(self->search_ids, launch_item_get_id(item));
	tags = g_strjoinv(" ", (gchar **)launch_item_get_tags(item));
	haystack = g_strdup_printf("%s %s %s %s", launch_item_get_title(item), tags, launch_item_get_provider(item),
	                           launch_enum_to_nick(LAUNCH_TYPE_ITEM_KIND, launch_item_get_kind(item)));
	return launch_fuzzy_match(text, haystack);
}

/* an item's sort title as a collation key, kept on the item until its
 * sort title changes (g_utf8_collate() would build both keys on every
 * comparison: a library of thousands sorts many times faster) */
typedef struct
{
	gchar *title;
	gchar *key;
} CollateKey;

static void
collate_key_free(
	gpointer data
){
	CollateKey *ck = data;

	g_free(ck->title);
	g_free(ck->key);
	g_free(ck);
}

static const gchar *
collate_key(
	LaunchItem *item
){
	static GQuark quark;
	const gchar *title = launch_item_get_sort_title(item);
	CollateKey *ck;

	if (quark == 0)
		quark = g_quark_from_static_string("launch-gtk-collate-key");
	ck = g_object_get_qdata(G_OBJECT(item), quark);
	if (ck != NULL && g_strcmp0(ck->title, title) == 0)
		return ck->key;
	ck = g_new0(CollateKey, 1);
	ck->title = g_strdup(title);
	ck->key = g_utf8_collate_key(title != NULL ? title : "", -1);
	g_object_set_qdata_full(G_OBJECT(item), quark, ck, collate_key_free);
	return ck->key;
}

/* "library:SERVER:LIBRARY" into its two ids */
static gboolean
split_library_target(
	const gchar  *target,
	gchar       **server_id,
	gchar       **library_id
){
	const gchar *rest;
	const gchar *colon;

	if (target == NULL || strncmp(target, "library:", 8) != 0)
		return FALSE;
	rest = target + 8;
	colon = strchr(rest, ':');
	if (colon == NULL || colon == rest || colon[1] == '\0')
		return FALSE;
	*server_id = g_strndup(rest, (gsize)(colon - rest));
	*library_id = g_strdup(colon + 1);
	return TRUE;
}

static gint
desc64(
	gint64 a,
	gint64 b
){
	return a < b ? 1 : (a > b ? -1 : 0);
}

/* the configured order (recent: by last played) */
static gint
sort_items(
	gconstpointer a,
	gconstpointer b,
	gpointer      user_data
){
	LaunchGtkWindow *self;
	LaunchItem *x;
	LaunchItem *y;
	const gchar *sort;
	gint cmp;

	self = user_data;
	x = (LaunchItem *)a;
	y = (LaunchItem *)b;
	if (self->search_ids != NULL)
	{
		guint px = GPOINTER_TO_UINT(g_hash_table_lookup(self->search_ids, launch_item_get_id(x)));
		guint py = GPOINTER_TO_UINT(g_hash_table_lookup(self->search_ids, launch_item_get_id(y)));

		if (px != py)
			return px < py ? -1 : 1;
	}
	/* continue watching keeps the servers' order: most recent first */
	if (self->view == VIEW_CONTINUE && self->continue_order != NULL)
	{
		guint px = GPOINTER_TO_UINT(g_hash_table_lookup(self->continue_order, launch_item_get_id(x)));
		guint py = GPOINTER_TO_UINT(g_hash_table_lookup(self->continue_order, launch_item_get_id(y)));

		if (px != py)
			return px < py ? -1 : 1;
	}
	sort = self->view == VIEW_RECENT ? "last-played" : self->config->ui.sort;
	cmp = 0;
	if (g_strcmp0(sort, "last-played") == 0)
		cmp = desc64(launch_item_get_last_played(x), launch_item_get_last_played(y));
	else if (g_strcmp0(sort, "added") == 0)
		cmp = desc64(launch_item_get_added(x), launch_item_get_added(y));
	else if (g_strcmp0(sort, "playtime") == 0)
		cmp = desc64(launch_item_get_playtime(x), launch_item_get_playtime(y));
	else if (g_strcmp0(sort, "rating") == 0)
		cmp = desc64(launch_item_get_rating(x), launch_item_get_rating(y));
	if (cmp != 0)
		return cmp;
	return strcmp(collate_key(x), collate_key(y));
}

static gchar *item_subtitle(LaunchGtkWindow *self, LaunchItem *item);

/*
 * the subtitles of the cards and rows on screen, again: a view's
 * subtitles can differ (Continue watching, Library health) while the
 * widgets of items in both views are kept, not bound again
 */
static void
resubtitle_cells(
	LaunchGtkWindow *self,
	GtkWidget       *view
){
	GtkWidget *child;

	for (child = view != NULL ? gtk_widget_get_first_child(view) : NULL; child != NULL;
	     child = gtk_widget_get_next_sibling(child))
	{
		GtkWidget *cell = gtk_widget_get_first_child(child);
		GtkListItem *list_item = cell != NULL ? g_object_get_data(G_OBJECT(cell), "list-item") : NULL;
		GtkLabel *subtitle = cell != NULL ? g_object_get_data(G_OBJECT(cell), "subtitle") : NULL;
		LaunchItem *item = list_item != NULL ? gtk_list_item_get_item(list_item) : NULL;

		if (item != NULL && subtitle != NULL)
		{
			g_autofree gchar *text = item_subtitle(self, item);

			gtk_label_set_text(subtitle, text);
		}
	}
}

static void
refilter(
	LaunchGtkWindow *self
){
	gtk_filter_changed(GTK_FILTER(self->filter), GTK_FILTER_CHANGE_DIFFERENT);
	gtk_sorter_changed(GTK_SORTER(self->sorter), GTK_SORTER_CHANGE_DIFFERENT);
	resubtitle_cells(self, GTK_WIDGET(self->grid));
	resubtitle_cells(self, GTK_WIDGET(self->list));
	update_heading(self);
}

/* -- selection helpers ----------------------------------------------------------- */

LaunchItem *
launch_gtk_window_get_selected(
	LaunchGtkWindow *self
){
	g_return_val_if_fail(LAUNCH_IS_GTK_WINDOW(self), NULL);
	return gtk_single_selection_get_selected_item(self->selection);
}

static guint
n_visible(
	LaunchGtkWindow *self
){
	return g_list_model_get_n_items(G_LIST_MODEL(self->selection));
}

/* whether the list (not the grid) is on show: the view stack holds each
 * view's scrolled window, so ask it by name, never compare the child with
 * self->list */
static gboolean
showing_list(
	LaunchGtkWindow *self
){
	return g_strcmp0(gtk_stack_get_visible_child_name(self->views), "list") == 0;
}

/* selects @position and keeps it in view */
static void
select_position(
	LaunchGtkWindow *self,
	guint            position
){
	LaunchItem *item;

	if (n_visible(self) == 0)
		return;
	position = MIN(position, n_visible(self) - 1);
	gtk_single_selection_set_selected(self->selection, position);
	if (showing_list(self))
		gtk_list_view_scroll_to(self->list, position, GTK_LIST_SCROLL_FOCUS, NULL);
	else
		gtk_grid_view_scroll_to(self->grid, position, GTK_LIST_SCROLL_FOCUS, NULL);

	/* the dynamic accent follows the selection */
	item = launch_gtk_window_get_selected(self);
	if (item != NULL && self->config->ui.dynamic_accent)
	{
		g_autofree gchar *accent = launch_gtk_item_accent(self->library, item);

		launch_gtk_style_set_accent(accent);
	}
}

/**
 * launch_gtk_window_select_item:
 * @self: a #LaunchGtkWindow
 * @item: an item of the library
 *
 * Selects @item when the current view shows it.
 *
 * Returns: %TRUE when it was selected
 */
gboolean
launch_gtk_window_select_item(
	LaunchGtkWindow *self,
	LaunchItem      *item
){
	guint i;

	g_return_val_if_fail(LAUNCH_IS_GTK_WINDOW(self), FALSE);
	for (i = 0; i < n_visible(self); i++)
	{
		g_autoptr(LaunchItem) candidate = g_list_model_get_item(G_LIST_MODEL(self->selection), i);

		if (candidate == item)
		{
			select_position(self, i);
			return TRUE;
		}
	}
	return FALSE;
}

/**
 * launch_gtk_window_get_commands:
 * @self: a #LaunchGtkWindow
 *
 * Returns: (transfer none): the window's command registry
 */
LaunchCommands *
launch_gtk_window_get_commands(
	LaunchGtkWindow *self
){
	g_return_val_if_fail(LAUNCH_IS_GTK_WINDOW(self), NULL);
	return self->commands;
}

/* how many cards fit across the grid */
static guint
grid_columns(
	LaunchGtkWindow *self
){
	gint width;

	if (showing_list(self))
		return 1;
	width = gtk_widget_get_width(GTK_WIDGET(self->grid)) - 36;
	return (guint)MAX(1, width / (self->card_size + 20));
}

static void
move_selection(
	LaunchGtkWindow *self,
	gint             delta
){
	guint current;
	gint target;

	if (n_visible(self) == 0)
		return;
	current = gtk_single_selection_get_selected(self->selection);
	if (current == GTK_INVALID_LIST_POSITION)
		current = 0;
	target = (gint)current + delta;
	target = CLAMP(target, 0, (gint)n_visible(self) - 1);
	select_position(self, (guint)target);
}

/* -- echo area, toasts, which-key ----------------------------------------------- */

void
launch_gtk_window_toast(
	LaunchGtkWindow *self,
	const gchar     *text
){
	g_return_if_fail(LAUNCH_IS_GTK_WINDOW(self));
	adw_toast_overlay_add_toast(self->toasts, adw_toast_new(text));
}

static gboolean
on_echo_timeout(
	gpointer user_data
){
	LaunchGtkWindow *self = user_data;

	self->echo_timeout = 0;
	gtk_widget_set_visible(GTK_WIDGET(self->echo), FALSE);
	return G_SOURCE_REMOVE;
}

static void
echo(
	LaunchGtkWindow *self,
	const gchar     *text
){
	gtk_label_set_text(self->echo, text);
	gtk_widget_set_visible(GTK_WIDGET(self->echo), TRUE);
	g_clear_handle_id(&self->echo_timeout, g_source_remove);
	self->echo_timeout = g_timeout_add_seconds(3, on_echo_timeout, self);
}

/* shows the continuations of the pending key sequence */
static void
show_whichkey(
	LaunchGtkWindow   *self,
	LaunchKeymapState  state
){
	g_autoptr(GPtrArray) hints = NULL;
	GtkWidget *child;
	guint i;
	guint columns;

	while ((child = gtk_widget_get_first_child(GTK_WIDGET(self->whichkey_grid))) != NULL)
		gtk_grid_remove(self->whichkey_grid, child);
	if (!self->config->keys.which_key)
		return;
	hints = launch_keymap_get_continuations(self->keymap, state);
	gtk_label_set_text(self->whichkey_title, launch_keymap_get_pending(self->keymap));
	columns = MAX(1, MIN(4, (hints->len + 5) / 6));
	for (i = 0; i < hints->len; i++)
	{
		LaunchKeyHint *hint = g_ptr_array_index(hints, i);
		GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
		GtkWidget *key = gtk_label_new(hint->key);
		GtkWidget *label = gtk_label_new(hint->label);

		gtk_widget_add_css_class(key, "launch-whichkey-key");
		gtk_label_set_xalign(GTK_LABEL(key), 1.0f);
		gtk_widget_set_size_request(key, 44, -1);
		gtk_widget_add_css_class(label, hint->is_prefix ? "launch-whichkey-group" : "launch-whichkey-label");
		gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
		gtk_box_append(GTK_BOX(row), key);
		gtk_box_append(GTK_BOX(row), gtk_label_new("→"));
		gtk_box_append(GTK_BOX(row), label);
		gtk_widget_set_margin_end(row, 28);
		gtk_grid_attach(self->whichkey_grid, row, (gint)(i / ((hints->len + columns - 1) / columns)),
		                (gint)(i % ((hints->len + columns - 1) / columns)), 1, 1);
	}
	gtk_widget_set_visible(self->whichkey_box, hints->len > 0);
}

static void
hide_whichkey(
	LaunchGtkWindow *self
){
	gtk_widget_set_visible(self->whichkey_box, FALSE);
}

/* -- the minibuffer ---------------------------------------------------------------- */

/* redraws the minibuffer from its state */
static void
on_minibuffer_changed(
	LaunchMinibuffer *minibuffer,
	gpointer          user_data
){
	LaunchGtkWindow *self;
	GPtrArray *matches;
	GtkWidget *child;
	g_autofree gchar *count = NULL;
	guint selected;
	guint first;
	guint i;

	self = user_data;
	if (launch_minibuffer_get_message(minibuffer) != NULL && !launch_minibuffer_is_active(minibuffer))
		echo(self, launch_minibuffer_get_message(minibuffer));
	gtk_widget_set_visible(self->minibuffer_box, launch_minibuffer_is_active(minibuffer));
	if (!launch_minibuffer_is_active(minibuffer))
		return;
	hide_whichkey(self);
	gtk_label_set_text(self->mb_prompt, launch_minibuffer_get_prompt(minibuffer));
	gtk_label_set_text(self->mb_input, launch_minibuffer_get_input(minibuffer));

	while ((child = gtk_widget_get_first_child(GTK_WIDGET(self->mb_rows))) != NULL)
		gtk_box_remove(self->mb_rows, child);
	matches = launch_minibuffer_get_matches(minibuffer);
	selected = launch_minibuffer_get_selected(minibuffer);
	count = g_strdup_printf("%u/%u", matches->len > 0 ? selected + 1 : 0, matches->len);
	gtk_label_set_text(self->mb_count, count);

	/* a window of ten rows that keeps the selection visible */
	first = selected >= 10 ? selected - 9 : 0;
	for (i = first; i < matches->len && i < first + 10; i++)
	{
		LaunchCandidate *candidate = g_ptr_array_index(matches, i);
		GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
		GtkWidget *label = gtk_label_new(candidate->label);
		GtkWidget *detail = gtk_label_new(candidate->detail != NULL ? candidate->detail : "");

		gtk_widget_add_css_class(row, "launch-mb-row");
		if (i == selected)
			gtk_widget_add_css_class(row, "selected");
		gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
		gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
		gtk_widget_set_hexpand(label, TRUE);
		gtk_widget_add_css_class(detail, "launch-mb-detail");
		gtk_box_append(GTK_BOX(row), label);
		gtk_box_append(GTK_BOX(row), detail);
		gtk_box_append(self->mb_rows, row);
	}
}

static GPtrArray *
item_candidates(
	LaunchGtkWindow *self
){
	GPtrArray *candidates;
	guint i;

	candidates = g_ptr_array_new_with_free_func((GDestroyNotify)launch_candidate_free);
	for (i = 0; i < g_list_model_get_n_items(G_LIST_MODEL(self->library)); i++)
	{
		g_autoptr(LaunchItem) item = g_list_model_get_item(G_LIST_MODEL(self->library), i);
		g_autofree gchar *tags = g_strjoinv(" #", (gchar **)launch_item_get_tags(item));
		g_autofree gchar *detail = g_strdup_printf("%s%s%s", launch_item_get_provider(item), *tags != '\0' ? "  #" : "",
		                                           tags);

		if (launch_item_get_hidden(item) && !self->config->ui.show_hidden)
			continue;
		g_ptr_array_add(candidates, launch_candidate_new(launch_item_get_id(item), launch_item_get_title(item),
		                                                 detail));
	}
	return candidates;
}

/**
 * launch_gtk_window_open_minibuffer:
 *
 * Opens the minibuffer for one of the window's prompts.
 */
void
launch_gtk_window_open_minibuffer(
	LaunchGtkWindow *self,
	const gchar     *purpose
){
	GPtrArray *candidates;
	LaunchItem *item;
	guint i;

	g_return_if_fail(LAUNCH_IS_GTK_WINDOW(self));
	launch_keymap_reset(self->keymap);
	hide_whichkey(self);
	item = launch_gtk_window_get_selected(self);

	if (g_strcmp0(purpose, "find-item") == 0)
		launch_minibuffer_read(self->minibuffer, purpose, "Find: ", item_candidates(self), TRUE);
	else if (g_strcmp0(purpose, "launch-pick") == 0)
		launch_minibuffer_read(self->minibuffer, purpose, "Launch: ", item_candidates(self), TRUE);
	else if (g_strcmp0(purpose, "execute-command") == 0 || g_strcmp0(purpose, "describe-bindings") == 0)
	{
		g_auto(GStrv) names = launch_commands_list(self->commands);

		candidates = g_ptr_array_new_with_free_func((GDestroyNotify)launch_candidate_free);
		for (i = 0; names[i] != NULL; i++)
		{
			g_autofree gchar *keys = launch_keymap_where_is(self->keymap, LAUNCH_KEYMAP_NORMAL, names[i]);
			g_autofree gchar *detail = g_strdup_printf("%s%s%s", launch_commands_get_description(self->commands, names[i]),
			                                           keys != NULL ? "   " : "", keys != NULL ? keys : "");

			g_ptr_array_add(candidates, launch_candidate_new(names[i], names[i], detail));
		}
		launch_minibuffer_read(self->minibuffer, "execute-command", "M-x ", candidates, TRUE);
	}
	else if (g_strcmp0(purpose, "switch-collection") == 0)
	{
		GListModel *collections = launch_library_get_collections(self->library);
		g_auto(GStrv) tags = launch_library_list_tags(self->library);

		candidates = g_ptr_array_new_with_free_func((GDestroyNotify)launch_candidate_free);
		g_ptr_array_add(candidates, launch_candidate_new("view:library", "Library", "view"));
		g_ptr_array_add(candidates, launch_candidate_new("view:favorites", "Favorites", "view"));
		g_ptr_array_add(candidates, launch_candidate_new("view:recent", "Recently played", "view"));
		g_ptr_array_add(candidates, launch_candidate_new("view:running", "Running", "view"));
		g_ptr_array_add(candidates, launch_candidate_new("view:health", "Library health", "view"));
		g_ptr_array_add(candidates, launch_candidate_new("view:stats", "Stats", "view"));
		{
			g_autoptr(GPtrArray) servers = launch_media_manager_list_servers(launch_app_get_media(self->app), NULL);
			guint s_index;

			if (servers->len > 0)
				g_ptr_array_add(candidates, launch_candidate_new("view:continue", "Continue watching", "media"));
			for (s_index = 0; s_index < servers->len; s_index++)
			{
				LaunchMediaServer *server = g_ptr_array_index(servers, s_index);
				g_autofree gchar *id = g_strdup_printf("server:%s", server->id);

				g_autoptr(GPtrArray) libraries = launch_media_manager_list_libraries(launch_app_get_media(self->app),
				                                                                     server->id);
				guint l_index;

				g_ptr_array_add(candidates, launch_candidate_new(id, server->name, server->backend));
				for (l_index = 0; l_index < libraries->len; l_index++)
				{
					LaunchMediaLibrary *library = g_ptr_array_index(libraries, l_index);
					g_autofree gchar *target = g_strdup_printf("library:%s:%s", server->id, library->id);
					g_autofree gchar *label = g_strdup_printf("%s \xe2\x96\xb8 %s", server->name, library->name);

					g_ptr_array_add(candidates, launch_candidate_new(target, label, "library"));
				}
			}
		}
		for (i = 0; i < g_list_model_get_n_items(collections); i++)
		{
			g_autoptr(LaunchCollection) c = g_list_model_get_item(collections, i);
			g_autofree gchar *id = g_strdup_printf("collection:%s", launch_collection_get_id(c));

			g_ptr_array_add(candidates, launch_candidate_new(id, launch_collection_get_name(c),
			                                                 launch_collection_is_smart(c) ? "smart collection" : "collection"));
		}
		for (i = 0; tags[i] != NULL; i++)
		{
			g_autofree gchar *id = g_strdup_printf("tag:%s", tags[i]);
			g_autofree gchar *label = g_strdup_printf("#%s", tags[i]);

			g_ptr_array_add(candidates, launch_candidate_new(id, label, "tag"));
		}
		launch_minibuffer_read(self->minibuffer, purpose, "Switch to: ", candidates, TRUE);
	}
	else if (g_strcmp0(purpose, "tag-item") == 0 && item != NULL)
	{
		g_auto(GStrv) tags = launch_library_list_tags(self->library);
		g_autofree gchar *prompt = g_strdup_printf("Tag %s: ", launch_item_get_title(item));

		candidates = g_ptr_array_new_with_free_func((GDestroyNotify)launch_candidate_free);
		for (i = 0; tags[i] != NULL; i++)
			g_ptr_array_add(candidates, launch_candidate_new(tags[i], tags[i], launch_item_has_tag(item, tags[i]) ? "✓" : NULL));
		launch_minibuffer_read(self->minibuffer, purpose, prompt, candidates, FALSE);
	}
	else if (g_strcmp0(purpose, "launch-with-profile") == 0 && item != NULL)
	{
		g_autoptr(GListModel) profiles = launch_library_list_profiles(self->library, launch_item_get_id(item));
		g_autofree gchar *prompt = g_strdup_printf("Launch %s with: ", launch_item_get_title(item));

		candidates = g_ptr_array_new_with_free_func((GDestroyNotify)launch_candidate_free);
		for (i = 0; i < g_list_model_get_n_items(profiles); i++)
		{
			g_autoptr(LaunchProfile) p = g_list_model_get_item(profiles, i);

			g_ptr_array_add(candidates, launch_candidate_new(launch_profile_get_id(p), launch_profile_get_name(p),
			                                                 launch_profile_get_is_default(p) ? "default" : NULL));
		}
		launch_minibuffer_read(self->minibuffer, purpose, prompt, candidates, TRUE);
	}
	else if (g_strcmp0(purpose, "add-note") == 0 && item != NULL)
		launch_minibuffer_read(self->minibuffer, purpose, "Note: ", NULL, FALSE);
	else if (g_strcmp0(purpose, "add-link") == 0 && item != NULL)
		launch_minibuffer_read(self->minibuffer, purpose, "Link URL: ", NULL, FALSE);
	else if (g_strcmp0(purpose, "query") == 0)
		launch_minibuffer_read(self->minibuffer, purpose, "LQL: items | ", NULL, FALSE);
	else if (g_strcmp0(purpose, "new-collection") == 0)
		launch_minibuffer_read(self->minibuffer, purpose, "New collection: ", NULL, FALSE);
	else if (g_strcmp0(purpose, "add-to-collection") == 0 && item != NULL)
	{
		GListModel *collections = launch_library_get_collections(self->library);

		candidates = g_ptr_array_new_with_free_func((GDestroyNotify)launch_candidate_free);
		for (i = 0; i < g_list_model_get_n_items(collections); i++)
		{
			g_autoptr(LaunchCollection) c = g_list_model_get_item(collections, i);

			if (!launch_collection_is_smart(c))
				g_ptr_array_add(candidates, launch_candidate_new(launch_collection_get_id(c),
				                                                 launch_collection_get_name(c), NULL));
		}
		launch_minibuffer_read(self->minibuffer, purpose, "Add to collection: ", candidates, TRUE);
	}
	else if (item == NULL)
		echo(self, "Nothing selected");
}

static void load_continue(LaunchGtkWindow *self);

/**
 * launch_gtk_window_read_minibuffer:
 * @self: the window
 * @purpose: what the answer is for (see on_minibuffer_accepted())
 * @prompt: the prompt
 * @candidates: (transfer full): #LaunchCandidate choices
 *
 * Opens the minibuffer on choices built elsewhere (an item's episodes).
 */
void
launch_gtk_window_read_minibuffer(
	LaunchGtkWindow *self,
	const gchar     *purpose,
	const gchar     *prompt,
	GPtrArray       *candidates
){
	g_return_if_fail(LAUNCH_IS_GTK_WINDOW(self));
	launch_keymap_reset(self->keymap);
	hide_whichkey(self);
	launch_minibuffer_read(self->minibuffer, purpose, prompt, candidates, TRUE);
}

/* switches the main view */
static void
set_view(
	LaunchGtkWindow *self,
	ViewKind         view,
	const gchar     *arg,
	const gchar     *title
){
	g_autoptr(GError) error = NULL;

	self->view = view;
	g_free(self->view_arg);
	self->view_arg = g_strdup(arg);
	g_free(self->view_title);
	self->view_title = g_strdup(title);
	g_clear_pointer(&self->view_ids, g_hash_table_unref);
	if (view == VIEW_COLLECTION || view == VIEW_QUERY)
	{
		g_autoptr(GListModel) items = view == VIEW_COLLECTION
		                              ? launch_library_list_collection_items(self->library, arg, &error)
		                              : launch_query_items(self->library, arg, &error);
		guint i;

		self->view_ids = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
		for (i = 0; items != NULL && i < g_list_model_get_n_items(items); i++)
		{
			g_autoptr(LaunchItem) item = g_list_model_get_item(items, i);

			g_hash_table_add(self->view_ids, g_strdup(launch_item_get_id(item)));
		}
		if (error != NULL)
			launch_gtk_window_toast(self, error->message);
	}
	if (view == VIEW_CONTINUE)
		load_continue(self);
	adw_navigation_view_pop_to_tag(self->nav, "library");
	refilter(self);
	if (n_visible(self) > 0)
		select_position(self, 0);
}

/* the minibuffer's results */
static void
on_minibuffer_accepted(
	LaunchMinibuffer *minibuffer,
	const gchar      *purpose,
	const gchar      *value,
	gpointer          user_data
){
	LaunchGtkWindow *self;
	g_autoptr(GError) error = NULL;
	LaunchItem *item;

	(void)minibuffer;
	self = user_data;
	item = launch_gtk_window_get_selected(self);
	if (g_strcmp0(purpose, "find-item") == 0 || g_strcmp0(purpose, "launch-pick") == 0)
	{
		LaunchItem *found = launch_library_get_item_by_id(self->library, value);
		guint i;

		if (found == NULL)
			return;
		set_view(self, VIEW_LIBRARY, NULL, "Library");
		gtk_editable_set_text(GTK_EDITABLE(self->search), "");
		for (i = 0; i < n_visible(self); i++)
		{
			g_autoptr(LaunchItem) candidate = g_list_model_get_item(G_LIST_MODEL(self->selection), i);

			if (candidate == found)
			{
				select_position(self, i);
				break;
			}
		}
		if (g_strcmp0(purpose, "launch-pick") == 0)
			launch_gtk_window_run_command(self, "launch-item");
		else
			launch_gtk_window_show_detail(self, found);
	}
	else if (g_strcmp0(purpose, "execute-command") == 0)
		launch_gtk_window_run_command(self, value);
	else if (g_strcmp0(purpose, "switch-collection") == 0)
	{
		g_autofree gchar *server_id = NULL;
		g_autofree gchar *library_id = NULL;

		if (g_strcmp0(value, "view:library") == 0)
			set_view(self, VIEW_LIBRARY, NULL, "Library");
		else if (g_strcmp0(value, "view:favorites") == 0)
			set_view(self, VIEW_FAVORITES, NULL, "Favorites");
		else if (g_strcmp0(value, "view:recent") == 0)
			set_view(self, VIEW_RECENT, NULL, "Recently played");
		else if (g_strcmp0(value, "view:running") == 0)
			set_view(self, VIEW_RUNNING, NULL, "Running");
		else if (g_strcmp0(value, "view:continue") == 0)
			set_view(self, VIEW_CONTINUE, NULL, "Continue watching");
		else if (g_strcmp0(value, "view:health") == 0)
			launch_gtk_window_run_command(self, "show-health");
		else if (g_strcmp0(value, "view:stats") == 0)
			launch_gtk_window_run_command(self, "show-stats");
		else if (g_strcmp0(value, "action:media-servers") == 0)
			launch_gtk_media_servers_present(self);
		else if (g_str_has_prefix(value, "server:"))
		{
			g_autoptr(LaunchMediaServer) server = launch_media_manager_get_server(launch_app_get_media(self->app),
			                                                                      value + 7);

			set_view(self, VIEW_SERVER, value + 7, server != NULL ? server->name : "Media server");
		}
		else if (split_library_target(value, &server_id, &library_id))
		{
			LaunchMediaManager *media = launch_app_get_media(self->app);
			g_autoptr(LaunchMediaServer) server = launch_media_manager_get_server(media, server_id);
			g_autoptr(LaunchMediaLibrary) library = launch_media_manager_find_library(media, server_id, library_id);
			g_autofree gchar *title = g_strdup_printf("%s \xe2\x96\xb8 %s", server != NULL ? server->name : server_id,
			                                          library != NULL ? library->name : "Library");

			set_view(self, VIEW_MEDIA_LIBRARY, value + strlen("library:"), title);
		}
		else if (g_str_has_prefix(value, "tag:"))
		{
			g_autofree gchar *title = g_strdup_printf("#%s", value + 4);

			set_view(self, VIEW_TAG, value + 4, title);
		}
		else if (g_str_has_prefix(value, "provider:"))
		{
			LaunchProvider *provider = launch_provider_registry_lookup(launch_service_get_providers(self->service),
			                                                           value + 9);

			set_view(self, VIEW_PROVIDER, value + 9, provider != NULL ? launch_provider_get_name(provider) : value + 9);
		}
		else if (g_str_has_prefix(value, "collection:"))
		{
			LaunchCollection *c = launch_library_get_collection(self->library, value + 11);

			set_view(self, VIEW_COLLECTION, value + 11, c != NULL ? launch_collection_get_name(c) : "Collection");
		}
	}
	else if (g_strcmp0(purpose, "tag-item") == 0 && item != NULL && *value != '\0')
	{
		gboolean ok = launch_item_has_tag(item, value)
		              ? launch_library_remove_tag(self->library, launch_item_get_id(item), value, &error)
		              : launch_library_add_tag(self->library, launch_item_get_id(item), value, &error);

		if (!ok)
			launch_gtk_window_toast(self, error->message);
	}
	else if (g_strcmp0(purpose, "launch-with-profile") == 0 && item != NULL)
	{
		if (launch_service_launch(self->service, item, value, &error) == NULL)
			launch_gtk_window_toast(self, error->message);
	}
	else if (g_strcmp0(purpose, "play-episode") == 0 && item != NULL)
	{
		if (!launch_gtk_media_play(self, item, value, -1, &error))
			launch_gtk_window_toast(self, error->message);
	}
	else if (g_strcmp0(purpose, "add-note") == 0 && item != NULL && *value != '\0')
	{
		g_autoptr(LaunchNote) note = launch_library_add_note(self->library, launch_item_get_id(item), value, &error);

		launch_gtk_window_toast(self, note != NULL ? "Note added" : error->message);
	}
	else if (g_strcmp0(purpose, "add-link") == 0 && item != NULL && *value != '\0')
	{
		g_autoptr(LaunchLink) link = launch_library_add_link(self->library, launch_item_get_id(item), value, NULL, NULL,
		                                                     &error);

		launch_gtk_window_toast(self, link != NULL ? "Link added" : error->message);
	}
	else if (g_strcmp0(purpose, "query") == 0 && *value != '\0')
	{
		g_autofree gchar *query = g_strdup_printf("items | %s", value);

		set_view(self, VIEW_QUERY, query, value);
	}
	else if (g_strcmp0(purpose, "new-collection") == 0 && *value != '\0')
	{
		g_autoptr(LaunchCollection) c = launch_collection_new(value, NULL);

		if (!launch_library_save_collection(self->library, c, &error))
			launch_gtk_window_toast(self, error->message);
	}
	else if (g_strcmp0(purpose, "add-to-collection") == 0 && item != NULL)
	{
		if (!launch_library_add_to_collection(self->library, value, launch_item_get_id(item), &error))
			launch_gtk_window_toast(self, error->message);
	}
}

/* -- commands -------------------------------------------------------------------------- */

void
launch_gtk_window_run_command(
	LaunchGtkWindow *self,
	const gchar     *command
){
	g_autoptr(GError) error = NULL;

	g_return_if_fail(LAUNCH_IS_GTK_WINDOW(self));
	if (!launch_commands_run(self->commands, command, NULL, &error))
		echo(self, error->message);
}

void
launch_gtk_window_show_detail(
	LaunchGtkWindow *self,
	LaunchItem      *item
){
	AdwNavigationPage *page;

	g_return_if_fail(LAUNCH_IS_GTK_WINDOW(self));
	if (item == NULL)
		return;
	/* the page wears the item's colour */
	if (self->config->ui.dynamic_accent)
	{
		g_autofree gchar *accent = launch_gtk_item_accent(self->library, item);

		launch_gtk_style_set_accent(accent);
	}
	page = adw_navigation_page_new(launch_gtk_detail_new(self, item), launch_item_get_title(item));
	adw_navigation_page_set_tag(page, "detail");
	adw_navigation_view_pop_to_tag(self->nav, "library");
	adw_navigation_view_push(self->nav, page);
}

/**
 * launch_gtk_window_push_page:
 * @self: the window
 * @page: (transfer full): a page to show over the library
 * @tag: its tag ("stats"); a page with the same tag is replaced
 *
 * Shows @page over the library, as an item's page is shown.
 */
void
launch_gtk_window_push_page(
	LaunchGtkWindow   *self,
	AdwNavigationPage *page,
	const gchar       *tag
){
	g_return_if_fail(LAUNCH_IS_GTK_WINDOW(self));
	adw_navigation_page_set_tag(page, tag);
	adw_navigation_view_pop_to_tag(self->nav, "library");
	adw_navigation_view_push(self->nav, page);
}

/* saves the configuration after a UI change, quietly */
static void
on_config_saved(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GError) error = NULL;

	(void)user_data;
	if (!launch_config_save_finish(LAUNCH_CONFIG(source), result, &error))
		g_warning("cannot save the configuration: %s", error->message);
}

static void
save_config(
	LaunchGtkWindow *self
){
	launch_config_save_async(self->config, NULL, on_config_saved, NULL);
}

#define WINDOW(data) LAUNCH_GTK_WINDOW(data)
#define COMMAND(fn) static gboolean fn(const gchar *argument, gpointer user_data, GError **error)

COMMAND(cmd_item_left) { (void)argument; (void)error; move_selection(WINDOW(user_data), -1); return TRUE; }
COMMAND(cmd_item_right) { (void)argument; (void)error; move_selection(WINDOW(user_data), 1); return TRUE; }
COMMAND(cmd_item_up)
{
	(void)argument; (void)error;
	move_selection(WINDOW(user_data), -(gint)grid_columns(WINDOW(user_data)));
	return TRUE;
}
COMMAND(cmd_item_down)
{
	(void)argument; (void)error;
	move_selection(WINDOW(user_data), (gint)grid_columns(WINDOW(user_data)));
	return TRUE;
}
COMMAND(cmd_first_item) { (void)argument; (void)error; select_position(WINDOW(user_data), 0); return TRUE; }
COMMAND(cmd_last_item)
{
	(void)argument; (void)error;
	select_position(WINDOW(user_data), n_visible(WINDOW(user_data)) > 0 ? n_visible(WINDOW(user_data)) - 1 : 0);
	return TRUE;
}

COMMAND(cmd_launch_item)
{
	LaunchGtkWindow *self = WINDOW(user_data);
	LaunchItem *item = launch_gtk_window_get_selected(self);
	LaunchSession *session;

	(void)argument;
	if (item == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "nothing selected");
		return FALSE;
	}
	/* continue watching plays the entry shown (the next episode) */
	if (self->view == VIEW_CONTINUE && self->continue_entries != NULL &&
	    g_hash_table_contains(self->continue_entries, launch_item_get_id(item)))
	{
		LaunchMediaEntry *next = g_hash_table_lookup(self->continue_entries, launch_item_get_id(item));

		return launch_gtk_media_play(self, item, next->kind == LAUNCH_MEDIA_ENTRY_MOVIE ? NULL : next->ref, -1, error);
	}
	session = launch_service_launch(self->service, item, NULL, error);
	if (session == NULL)
		return FALSE;
	{
		g_autofree gchar *text = g_strdup_printf("Launched %s", launch_item_get_title(item));

		launch_gtk_window_toast(self, text);
	}
	return TRUE;
}

COMMAND(cmd_open_item)
{
	LaunchGtkWindow *self = WINDOW(user_data);

	(void)argument;
	(void)error;
	launch_gtk_window_show_detail(self, launch_gtk_window_get_selected(self));
	return TRUE;
}

COMMAND(cmd_go_back)
{
	(void)argument; (void)error;
	adw_navigation_view_pop(WINDOW(user_data)->nav);
	return TRUE;
}

COMMAND(cmd_focus_search)
{
	(void)argument; (void)error;
	gtk_widget_grab_focus(GTK_WIDGET(WINDOW(user_data)->search));
	return TRUE;
}

COMMAND(cmd_stop_session)
{
	LaunchGtkWindow *self = WINDOW(user_data);
	LaunchItem *item = launch_gtk_window_get_selected(self);
	LaunchSession *session = item != NULL ? launch_service_find_session(self->service, launch_item_get_id(item)) : NULL;

	(void)argument;
	if (session == NULL && g_list_model_get_n_items(launch_service_get_sessions(self->service)) == 1)
	{
		g_autoptr(LaunchSession) only = g_list_model_get_item(launch_service_get_sessions(self->service), 0);

		return launch_service_stop(self->service, only, FALSE, error);
	}
	if (session == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "nothing to stop");
		return FALSE;
	}
	return launch_service_stop(self->service, session, FALSE, error);
}

COMMAND(cmd_toggle_favorite)
{
	LaunchGtkWindow *self = WINDOW(user_data);
	LaunchItem *item = launch_gtk_window_get_selected(self);

	(void)argument;
	if (item == NULL)
		return TRUE;
	launch_item_set_favorite(item, !launch_item_get_favorite(item));
	return launch_library_save_item(self->library, item, error);
}

COMMAND(cmd_toggle_hidden)
{
	LaunchGtkWindow *self = WINDOW(user_data);
	LaunchItem *item = launch_gtk_window_get_selected(self);

	(void)argument;
	if (item == NULL)
		return TRUE;
	launch_item_set_hidden(item, !launch_item_get_hidden(item));
	return launch_library_save_item(self->library, item, error);
}

/* prompts are commands too */
#define PROMPT_COMMAND(fn, purpose) \
	COMMAND(fn) { (void)argument; (void)error; launch_gtk_window_open_minibuffer(WINDOW(user_data), purpose); return TRUE; }
PROMPT_COMMAND(cmd_find_item, "find-item")
PROMPT_COMMAND(cmd_execute_command, "execute-command")
PROMPT_COMMAND(cmd_switch_collection, "switch-collection")
PROMPT_COMMAND(cmd_tag_item, "tag-item")
PROMPT_COMMAND(cmd_launch_with_profile, "launch-with-profile")
PROMPT_COMMAND(cmd_add_note, "add-note")
PROMPT_COMMAND(cmd_add_link, "add-link")
PROMPT_COMMAND(cmd_query, "query")
PROMPT_COMMAND(cmd_new_collection, "new-collection")
PROMPT_COMMAND(cmd_add_to_collection, "add-to-collection")
PROMPT_COMMAND(cmd_describe_bindings, "describe-bindings")

/*
 * runs launch_service_check_health() and keeps, per item, what is wrong
 * ("can't launch: …; no cover art"), for the health view, its subtitles
 * and the sidebar's count
 */
static void
check_health(
	LaunchGtkWindow *self
){
	g_autoptr(GPtrArray) issues = launch_service_check_health(self->service);
	GHashTable *health = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	guint i;

	memset(self->health_counts, 0, sizeof(self->health_counts));
	for (i = 0; i < issues->len; i++)
	{
		LaunchHealthIssue *issue = g_ptr_array_index(issues, i);
		const gchar *before = g_hash_table_lookup(health, issue->item_id);
		g_autofree gchar *what = NULL;

		if (issue->kind < G_N_ELEMENTS(self->health_counts))
			self->health_counts[issue->kind]++;
		what = issue->kind == LAUNCH_HEALTH_CANNOT_LAUNCH ? g_strdup_printf("can't launch: %s", issue->message)
		                                                  : g_strdup(issue->message);
		g_hash_table_insert(health, g_strdup(issue->item_id),
		                    before != NULL ? g_strdup_printf("%s; %s", before, what) : g_steal_pointer(&what));
	}
	g_clear_pointer(&self->health, g_hash_table_unref);
	self->health = health;
}

static gboolean
on_health_timer(
	gpointer user_data
){
	LaunchGtkWindow *self = user_data;

	self->health_timer = 0;
	check_health(self);
	if (self->view == VIEW_HEALTH)
		refilter(self);
	refresh_sidebar(self);
	return G_SOURCE_REMOVE;
}

/* a check soon, once changes settle (a scan changes many items) */
static void
schedule_health_check(
	LaunchGtkWindow *self
){
	if (self->health_timer != 0)
		g_source_remove(self->health_timer);
	self->health_timer = g_timeout_add_seconds(2, on_health_timer, self);
}

COMMAND(cmd_welcome)
{
	(void)argument; (void)error;
	launch_gtk_welcome_present(WINDOW(user_data));
	return TRUE;
}

/* the welcome screen, once the window is on screen */
static gboolean
on_welcome_idle(
	gpointer user_data
){
	launch_gtk_welcome_present(user_data);
	return G_SOURCE_REMOVE;
}

/* choose-cover [cover|hero|logo|icon]: the artwork picker for the selection */
COMMAND(cmd_choose_cover)
{
	LaunchItem *item = launch_gtk_window_get_selected(WINDOW(user_data));
	gint kind = LAUNCH_ARTWORK_COVER;

	if (argument != NULL && *argument != '\0' && !launch_enum_from_nick(LAUNCH_TYPE_ARTWORK_KIND, argument, &kind))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "no artwork kind \"%s\" (cover, hero, logo, icon)",
		            argument);
		return FALSE;
	}
	if (item != NULL)
		launch_gtk_art_picker_present(WINDOW(user_data), item, (LaunchArtworkKind)kind);
	return TRUE;
}

/* show-stats: playtime over the last weeks */
COMMAND(cmd_show_stats)
{
	(void)argument; (void)error;
	launch_gtk_stats_present(WINDOW(user_data));
	return TRUE;
}

/* show-health: the items with a problem, each saying what */
COMMAND(cmd_show_health)
{
	LaunchGtkWindow *self = WINDOW(user_data);

	(void)argument; (void)error;
	check_health(self);
	set_view(self, VIEW_HEALTH, NULL, "Library health");
	refresh_sidebar(self);
	return TRUE;
}

#define VIEW_COMMAND(fn, kind, title) \
	COMMAND(fn) { (void)argument; (void)error; set_view(WINDOW(user_data), kind, NULL, title); return TRUE; }
VIEW_COMMAND(cmd_show_library, VIEW_LIBRARY, "Library")
VIEW_COMMAND(cmd_show_favorites, VIEW_FAVORITES, "Favorites")
VIEW_COMMAND(cmd_show_recent, VIEW_RECENT, "Recently played")
VIEW_COMMAND(cmd_show_running, VIEW_RUNNING, "Running")
VIEW_COMMAND(cmd_show_continue, VIEW_CONTINUE, "Continue watching")

COMMAND(cmd_media_servers)
{
	(void)argument; (void)error;
	launch_gtk_media_servers_present(WINDOW(user_data));
	return TRUE;
}

static void
on_media_synced(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(LaunchGtkWindow) self = user_data;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *text = NULL;
	guint added;
	guint updated;
	guint removed;

	if (!launch_media_manager_sync_finish(LAUNCH_MEDIA_MANAGER(source), result, &added, &updated, &removed, &error))
		text = g_strdup_printf("Media sync: %s", error->message);
	else
		text = g_strdup_printf("Media synced: %u new, %u changed, %u removed", added, updated, removed);
	launch_gtk_window_toast(self, text);
}

COMMAND(cmd_sync_media)
{
	LaunchGtkWindow *self = WINDOW(user_data);

	(void)argument; (void)error;
	launch_gtk_window_toast(self, "Syncing media servers…");
	launch_media_manager_sync_async(launch_app_get_media(self->app), NULL, FALSE, NULL, on_media_synced,
	                                g_object_ref(self));
	return TRUE;
}

COMMAND(cmd_toggle_watched)
{
	LaunchGtkWindow *self = WINDOW(user_data);
	LaunchItem *item = launch_gtk_window_get_selected(self);

	(void)argument;
	if (item == NULL || !launch_media_manager_owns_item(launch_app_get_media(self->app), item))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "not on a media server");
		return FALSE;
	}
	launch_gtk_media_toggle_watched(self, item);
	return TRUE;
}

COMMAND(cmd_play_episode)
{
	LaunchGtkWindow *self = WINDOW(user_data);
	LaunchItem *item = launch_gtk_window_get_selected(self);

	(void)argument;
	if (item == NULL || !launch_media_manager_owns_item(launch_app_get_media(self->app), item))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "not a show or album on a media server");
		return FALSE;
	}
	launch_gtk_media_choose_episode(self, item);
	return TRUE;
}

COMMAND(cmd_toggle_view)
{
	LaunchGtkWindow *self = WINDOW(user_data);
	/* from the setting, not the stack: the stack shows "empty" when no
	 * item matches, and holds scrolled windows, not the views themselves */
	gboolean to_list = g_strcmp0(self->config->ui.view, "list") != 0;

	(void)argument;
	return launch_config_set_string(self->config, "ui.view", to_list ? "list" : "grid", error);
}

/* the media library on view: in or out of All items */
COMMAND(cmd_toggle_in_all_items)
{
	LaunchGtkWindow *self = WINDOW(user_data);
	LaunchMediaManager *media = launch_app_get_media(self->app);
	g_autofree gchar *target = NULL;
	g_autofree gchar *server_id = NULL;
	g_autofree gchar *library_id = NULL;
	g_autoptr(LaunchMediaLibrary) library = NULL;
	g_autofree gchar *text = NULL;

	(void)argument;
	target = self->view == VIEW_MEDIA_LIBRARY ? g_strdup_printf("library:%s", self->view_arg) : NULL;
	if (!split_library_target(target, &server_id, &library_id) ||
	    (library = launch_media_manager_find_library(media, server_id, library_id)) == NULL)
	{
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "open a media server's library first");
		return FALSE;
	}
	if (!launch_media_manager_set_library_in_all_items(media, server_id, library_id, !library->in_all_items, error))
		return FALSE;
	text = g_strdup_printf("%s %s All items", library->name, library->in_all_items ? "left" : "is back in");
	launch_gtk_window_toast(self, text);
	return TRUE;
}

COMMAND(cmd_toggle_sidebar)
{
	LaunchGtkWindow *self = WINDOW(user_data);

	(void)argument; (void)error;
	adw_overlay_split_view_set_show_sidebar(self->split, !adw_overlay_split_view_get_show_sidebar(self->split));
	return TRUE;
}

COMMAND(cmd_next_theme)
{
	LaunchGtkWindow *self = WINDOW(user_data);
	const gchar *next = launch_theme_next(self->config->ui.theme);
	g_autofree gchar *label = launch_theme_get_label(next);
	g_autofree gchar *text = g_strdup_printf("Theme: %s", label);

	(void)argument;
	if (!launch_config_set_string(self->config, "ui.theme", next, error))
		return FALSE;
	echo(self, text);
	return TRUE;
}

static gboolean
zoom(
	LaunchGtkWindow  *self,
	gint              delta,
	GError          **error
){
	return launch_config_set_int(self->config, "ui.card_size", CLAMP(self->card_size + delta, 96, 480), error);
}

COMMAND(cmd_zoom_in) { (void)argument; return zoom(WINDOW(user_data), 20, error); }
COMMAND(cmd_zoom_out) { (void)argument; return zoom(WINDOW(user_data), -20, error); }

static void
on_scanned(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *text = NULL;
	guint added = 0;
	guint updated = 0;

	if (!launch_service_scan_finish(LAUNCH_SERVICE(source), result, &added, &updated, &error))
		text = g_strdup(error->message);
	else
		text = g_strdup_printf("Scan finished: %u new, %u updated", added, updated);
	if (LAUNCH_IS_GTK_WINDOW(user_data))
		launch_gtk_window_toast(LAUNCH_GTK_WINDOW(user_data), text);
	g_object_unref(user_data);
}

COMMAND(cmd_scan_library)
{
	LaunchGtkWindow *self = WINDOW(user_data);

	(void)argument; (void)error;
	launch_gtk_window_toast(self, "Scanning…");
	launch_service_scan_async(self->service, NULL, NULL, on_scanned, g_object_ref(self));
	return TRUE;
}

/* the fetch for the selected item finished: say what happened */
static void
on_metadata_fetched(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(LaunchGtkWindow) self = user_data;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *text = NULL;
	guint changes = 0;

	if (!launch_service_fetch_metadata_finish(LAUNCH_SERVICE(source), result, &changes, NULL, &error))
		text = g_strdup_printf("Metadata: %s", error->message);
	else if (changes == 0)
		text = g_strdup("No new metadata found");
	else
		text = g_strdup_printf("Fetched %u new detail%s", changes, changes == 1 ? "" : "s");
	launch_gtk_window_toast(self, text);
}

COMMAND(cmd_fetch_metadata)
{
	LaunchGtkWindow *self = WINDOW(user_data);
	LaunchItem *item;

	(void)argument;
	item = launch_gtk_window_get_selected(self);
	if (item == NULL)
	{
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no item selected");
		return FALSE;
	}
	launch_gtk_window_toast(self, "Fetching metadata…");
	launch_service_fetch_metadata_async(self->service, item, NULL, FALSE, NULL, on_metadata_fetched, g_object_ref(self));
	return TRUE;
}

COMMAND(cmd_refresh)
{
	LaunchGtkWindow *self = WINDOW(user_data);

	(void)argument;
	if (!launch_library_reload(self->library, error))
		return FALSE;
	refresh_sidebar(self);
	refilter(self);
	return TRUE;
}

COMMAND(cmd_preferences)
{
	(void)argument; (void)error;
	launch_gtk_prefs_present(WINDOW(user_data));
	return TRUE;
}

COMMAND(cmd_quit)
{
	(void)argument; (void)error;
	gtk_window_close(GTK_WINDOW(user_data));
	return TRUE;
}

/* -- couch mode and the gamepad --------------------------------------------------------- */

/* the covers' width: the configured one, larger in couch mode */
static gint
effective_card_size(
	LaunchGtkWindow *self
){
	if (!self->couch)
		return self->config->ui.card_size;
	return CLAMP(self->config->ui.card_size * 3 / 2, 280, 480);
}

/*
 * a horizontal bar that never sets the window's minimum width: a hidden
 * GtkRevealer still measures its child at full width, so a legend or a
 * sessions bar wider than the screen made the whole window wider than its
 * monitor (a tiling compositor then cuts off the header's right end).  The
 * bar is clipped to the window instead, and its labels ellipsize.
 */
static GtkWidget *
bar_without_width_floor(
	GtkWidget *child
){
	GtkWidget *scroller = gtk_scrolled_window_new();

	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_EXTERNAL, GTK_POLICY_NEVER);
	gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(scroller), TRUE);
	gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroller), TRUE);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), child);
	return scroller;
}

/* the glyph a button is drawn with in the legend */
static const gchar *
button_glyph(
	const gchar *button
){
	if (g_strcmp0(button, "south") == 0)
		return "Ⓐ";
	if (g_strcmp0(button, "east") == 0)
		return "Ⓑ";
	if (g_strcmp0(button, "north") == 0)
		return "Ⓨ";
	if (g_strcmp0(button, "west") == 0)
		return "Ⓧ";
	if (g_strcmp0(button, "start") == 0)
		return "☰";
	if (g_strcmp0(button, "l1") == 0)
		return "LB";
	if (g_strcmp0(button, "r1") == 0)
		return "RB";
	if (g_strcmp0(button, "thumbl") == 0)
		return "L3";
	return button;
}

/* a word or two for the legend (a television is read from the sofa);
 * commands not listed show their description */
static const gchar *
legend_name(
	const gchar *command
){
	static const gchar * const names[][2] = {
		{ "launch-item", "Play" }, { "go-back", "Back" }, { "open-item", "Details" },
		{ "toggle-favorite", "Favorite" }, { "previous-view", "Previous view" }, { "next-view", "Next view" },
		{ "execute-command", "Commands" }, { "show-continue", "Continue watching" },
		{ "stop-session", "Stop" }, { "toggle-sidebar", "Sidebar" }, { "zoom-in", "Larger" },
		{ "zoom-out", "Smaller" }, { "toggle-couch-mode", "Desktop" }, { "find-item", "Find" },
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(names); i++)
	{
		if (g_strcmp0(names[i][0], command) == 0)
			return names[i][1];
	}
	return NULL;
}

/* the button legend at the bottom: what the face buttons do now */
static void
refresh_legend(
	LaunchGtkWindow *self
){
	static const gchar * const shown[] = { "south", "east", "north", "west", "l1", "r1", "start", "thumbl", NULL };
	GtkWidget *child;
	guint i;

	while ((child = gtk_widget_get_first_child(GTK_WIDGET(self->legend_box))) != NULL)
		gtk_box_remove(self->legend_box, child);
	for (i = 0; shown[i] != NULL; i++)
	{
		const gchar *command = self->gamepad != NULL ? launch_gamepad_get_command(self->gamepad, shown[i]) : NULL;
		const gchar *description;
		GtkWidget *chip;
		GtkWidget *glyph;
		GtkWidget *label;

		if (command == NULL)
			continue;
		/* "continue watching" only means something with media servers */
		if (g_strcmp0(command, "show-continue") == 0)
		{
			g_autoptr(GPtrArray) servers = launch_media_manager_list_servers(launch_app_get_media(self->app), NULL);

			if (servers->len == 0)
				continue;
		}
		description = launch_commands_get_description(self->commands, command);
		chip = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
		gtk_widget_add_css_class(chip, "launch-legend-chip");
		glyph = gtk_label_new(button_glyph(shown[i]));
		gtk_widget_add_css_class(glyph, "launch-legend-glyph");
		gtk_widget_add_css_class(glyph, shown[i]);
		label = gtk_label_new(legend_name(command) != NULL ? legend_name(command)
		                      : description != NULL ? description : command);
		/* shortened, not cut off, when the window is narrow */
		gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
		gtk_label_set_width_chars(GTK_LABEL(label), 6);
		gtk_widget_set_tooltip_text(label, description != NULL ? description : command);
		gtk_box_append(GTK_BOX(chip), glyph);
		gtk_box_append(GTK_BOX(chip), label);
		gtk_box_append(self->legend_box, chip);
	}
}

/*
 * set_couch_mode:
 *
 * Couch mode is the library for a television: full screen, no sidebar,
 * larger covers, a heavier selection ring, and a legend of what the
 * gamepad's buttons do.  Leaving it restores the window.
 */
static void
set_couch_mode(
	LaunchGtkWindow *self,
	gboolean         couch
){
	self->couch = couch;
	if (couch)
	{
		gtk_widget_add_css_class(GTK_WIDGET(self), "launch-couch");
		gtk_window_fullscreen(GTK_WINDOW(self));
	}
	else
	{
		gtk_widget_remove_css_class(GTK_WIDGET(self), "launch-couch");
		gtk_window_unfullscreen(GTK_WINDOW(self));
	}
	adw_overlay_split_view_set_show_sidebar(self->split, !couch);
	refresh_legend(self);
	gtk_revealer_set_reveal_child(self->legend_revealer, couch);
	self->card_size = effective_card_size(self);
	gtk_widget_queue_resize(GTK_WIDGET(self->grid));
	gtk_filter_changed(GTK_FILTER(self->filter), GTK_FILTER_CHANGE_DIFFERENT);
	/* the legend says it; a toast rather than the echo area, which the legend sits under */
	if (!couch)
		launch_gtk_window_toast(self, "Couch mode off");
}

/* a button pressed: run its command, or steer the open minibuffer */
static void
on_gamepad_command(
	LaunchGamepad *gamepad,
	const gchar   *command,
	const gchar   *button,
	gpointer       user_data
){
	LaunchGtkWindow *self = user_data;

	(void)gamepad;
	/* never while another window (the game) has the focus */
	if (!gtk_window_is_active(GTK_WINDOW(self)))
		return;
	if (launch_minibuffer_is_active(self->minibuffer))
	{
		if (g_strcmp0(button, "dpad-up") == 0)
			launch_gtk_window_feed_keys(self, "C-p");
		else if (g_strcmp0(button, "dpad-down") == 0)
			launch_gtk_window_feed_keys(self, "C-n");
		else if (g_strcmp0(button, "south") == 0)
			launch_gtk_window_feed_keys(self, "RET");
		else if (g_strcmp0(button, "east") == 0)
			launch_gtk_window_feed_keys(self, "C-g");
		return;
	}
	launch_gtk_window_run_command(self, command);
}

static void
on_gamepad_devices(
	LaunchGamepad *gamepad,
	gpointer       user_data
){
	LaunchGtkWindow *self = user_data;
	g_autofree gchar *message = NULL;

	message = g_strdup_printf("%u game controller%s", launch_gamepad_get_n_devices(gamepad),
	                          launch_gamepad_get_n_devices(gamepad) == 1 ? "" : "s");
	echo(self, message);
}

/* gamepad.* into the reader: start, stop, rebind */
static void
apply_gamepad_config(
	LaunchGtkWindow *self
){
	if (!self->config->gamepad.enabled)
	{
		if (self->gamepad != NULL)
		{
			g_signal_handlers_disconnect_by_data(self->gamepad, self);
			launch_gamepad_stop(self->gamepad);
			g_clear_object(&self->gamepad);
		}
		return;
	}
	if (self->gamepad == NULL)
	{
		g_autoptr(GError) error = NULL;

		self->gamepad = launch_gamepad_new();
		g_signal_connect(self->gamepad, "command", G_CALLBACK(on_gamepad_command), self);
		g_signal_connect(self->gamepad, "devices-changed", G_CALLBACK(on_gamepad_devices), self);
		/* the screenshot fixture and tests drive it through feed_gamepad */
		if (g_getenv("LAUNCH_SCREENSHOT") == NULL && launch_gamepad_start(self->gamepad, &error) == 0 && error != NULL)
			g_debug("gamepad: %s", error->message);
	}
	launch_gamepad_set_bindings(self->gamepad, (const gchar * const *)self->config->gamepad.bindings);
	launch_gamepad_set_deadzone(self->gamepad, self->config->gamepad.deadzone);
	refresh_legend(self);
}

/**
 * launch_gtk_window_get_gamepad:
 * @self: the window
 *
 * Returns: (transfer none) (nullable): the gamepad reader, when
 *   `gamepad.enabled`
 */
LaunchGamepad *
launch_gtk_window_get_gamepad(
	LaunchGtkWindow *self
){
	g_return_val_if_fail(LAUNCH_IS_GTK_WINDOW(self), NULL);
	return self->gamepad;
}

/* the sidebar rows that switch views, and which one is shown */
static void
cycle_view(
	LaunchGtkWindow *self,
	gint             step
){
	g_autoptr(GPtrArray) rows = g_ptr_array_new();
	GtkListBoxRow *current = gtk_list_box_get_selected_row(self->sidebar);
	GtkWidget *child;
	gint at = -1;
	gint next;

	for (child = gtk_widget_get_first_child(GTK_WIDGET(self->sidebar)); child != NULL;
	     child = gtk_widget_get_next_sibling(child))
	{
		if (GTK_IS_LIST_BOX_ROW(child) && g_object_get_data(G_OBJECT(child), "target") != NULL)
		{
			if (GTK_LIST_BOX_ROW(child) == current)
				at = (gint)rows->len;
			g_ptr_array_add(rows, child);
		}
	}
	if (rows->len == 0)
		return;
	next = at < 0 ? (step > 0 ? 0 : (gint)rows->len - 1) : ((at + step) % (gint)rows->len + (gint)rows->len) % (gint)rows->len;
	gtk_list_box_select_row(self->sidebar, g_ptr_array_index(rows, next));
	on_minibuffer_accepted(NULL, "switch-collection", g_object_get_data(G_OBJECT(g_ptr_array_index(rows, next)), "target"),
	                       self);
}

COMMAND(cmd_toggle_couch_mode)
{
	LaunchGtkWindow *self = WINDOW(user_data);

	(void)argument; (void)error;
	set_couch_mode(self, !self->couch);
	return TRUE;
}

COMMAND(cmd_next_view) { (void)argument; (void)error; cycle_view(WINDOW(user_data), 1); return TRUE; }
COMMAND(cmd_previous_view) { (void)argument; (void)error; cycle_view(WINDOW(user_data), -1); return TRUE; }

COMMAND(cmd_edit_profile)
{
	LaunchGtkWindow *self = WINDOW(user_data);
	LaunchItem *item = launch_gtk_window_get_selected(self);
	g_autoptr(LaunchProfile) profile = NULL;

	(void)error;
	if (item == NULL)
		return TRUE;
	profile = argument != NULL && *argument != '\0'
	          ? launch_library_find_profile(self->library, launch_item_get_id(item), argument, error)
	          : launch_library_get_default_profile(self->library, launch_item_get_id(item));
	if (profile == NULL)
		return argument == NULL || *argument == '\0';
	launch_gtk_profile_editor_present(self, item, profile);
	return TRUE;
}

static void popup_item_menu(LaunchGtkWindow *self, LaunchItem *item, GtkWidget *anchor, gdouble x, gdouble y);

/* the card or row now showing @position, if it is on screen */
static GtkWidget *
cell_at(
	GtkWidget *widget,
	guint      position
){
	GtkWidget *child;

	for (child = gtk_widget_get_first_child(widget); child != NULL; child = gtk_widget_get_next_sibling(child))
	{
		GtkListItem *list_item = g_object_get_data(G_OBJECT(child), "list-item");
		GtkWidget *found;

		if (list_item != NULL && gtk_list_item_get_position(list_item) == position)
			return child;
		/* cells sit one level down, inside the view's own item widgets */
		if (GTK_IS_WIDGET(child) && (found = gtk_widget_get_first_child(child)) != NULL &&
		    (list_item = g_object_get_data(G_OBJECT(found), "list-item")) != NULL &&
		    gtk_list_item_get_position(list_item) == position)
			return found;
	}
	return NULL;
}

/* the item menu from the keyboard: over the selected card, or the view */
COMMAND(cmd_item_menu)
{
	LaunchGtkWindow *self = WINDOW(user_data);
	LaunchItem *item = launch_gtk_window_get_selected(self);
	GtkWidget *view = showing_list(self) ? GTK_WIDGET(self->list) : GTK_WIDGET(self->grid);
	GtkWidget *cell;

	(void)argument; (void)error;
	if (item == NULL)
		return TRUE;
	cell = cell_at(view, gtk_single_selection_get_selected(self->selection));
	if (cell != NULL)
		popup_item_menu(self, item, cell, gtk_widget_get_width(cell) / 2.0, gtk_widget_get_height(cell) / 3.0);
	else
		popup_item_menu(self, item, view, gtk_widget_get_width(view) / 3.0, gtk_widget_get_height(view) / 4.0);
	return TRUE;
}

/*
 * random-item: something to play from the view on show, the backlog and
 * the never-played first; selected, its page opened, with a toast
 */
COMMAND(cmd_random_item)
{
	LaunchGtkWindow *self = WINDOW(user_data);
	g_autoptr(LaunchItem) item = launch_library_pick_random(self->library, G_LIST_MODEL(self->selection), TRUE);
	g_autofree gchar *text = NULL;

	(void)argument; (void)error;
	if (item == NULL)
	{
		launch_gtk_window_toast(self, "Nothing here to pick from");
		return TRUE;
	}
	launch_gtk_window_select_item(self, item);
	launch_gtk_window_show_detail(self, item);
	text = g_strdup_printf("How about %s?", launch_item_get_title(item));
	launch_gtk_window_toast(self, text);
	return TRUE;
}

/* add-item [PROGRAM-OR-ADDRESS]: the Add item dialog, optionally started with a target */
COMMAND(cmd_add_item)
{
	(void)error;
	launch_gtk_item_editor_present(WINDOW(user_data), NULL, argument);
	return TRUE;
}

COMMAND(cmd_edit_item)
{
	LaunchItem *item = launch_gtk_window_get_selected(WINDOW(user_data));

	(void)argument; (void)error;
	if (item != NULL)
		launch_gtk_item_editor_present(WINDOW(user_data), item, NULL);
	return TRUE;
}

COMMAND(cmd_remove_item)
{
	LaunchItem *item = launch_gtk_window_get_selected(WINDOW(user_data));

	(void)argument; (void)error;
	if (item != NULL)
		launch_gtk_item_remove_confirm(WINDOW(user_data), NULL, item);
	return TRUE;
}

COMMAND(cmd_save_backups)
{
	(void)argument; (void)error;
	launch_gtk_saves_present(WINDOW(user_data));
	return TRUE;
}

COMMAND(cmd_backup_saves)
{
	LaunchItem *item = launch_gtk_window_get_selected(WINDOW(user_data));

	(void)argument; (void)error;
	if (item != NULL)
		launch_gtk_saves_backup_item(WINDOW(user_data), item);
	return TRUE;
}

COMMAND(cmd_restore_saves)
{
	LaunchItem *item = launch_gtk_window_get_selected(WINDOW(user_data));

	(void)argument; (void)error;
	if (item != NULL)
		launch_gtk_saves_restore_item(WINDOW(user_data), item);
	return TRUE;
}

COMMAND(cmd_new_profile)
{
	LaunchGtkWindow *self = WINDOW(user_data);
	LaunchItem *item = launch_gtk_window_get_selected(self);

	(void)argument; (void)error;
	if (item != NULL)
		launch_gtk_profile_editor_present(self, item, NULL);
	return TRUE;
}

static void
register_commands(
	LaunchGtkWindow *self
){
	static const struct { const gchar *name; const gchar *description; LaunchCommandFunc func; } table[] = {
		{ "item-left", "Select the previous item", cmd_item_left },
		{ "item-right", "Select the next item", cmd_item_right },
		{ "item-up", "Select the item above", cmd_item_up },
		{ "item-down", "Select the item below", cmd_item_down },
		{ "first-item", "Select the first item", cmd_first_item },
		{ "last-item", "Select the last item", cmd_last_item },
		{ "launch-item", "Launch the selected item", cmd_launch_item },
		{ "launch-with-profile", "Launch the selected item with a profile", cmd_launch_with_profile },
		{ "stop-session", "Stop the selected item's session", cmd_stop_session },
		{ "open-item", "Open the selected item's page", cmd_open_item },
		{ "go-back", "Go back", cmd_go_back },
		{ "find-item", "Find an item by name", cmd_find_item },
		{ "execute-command", "Run a command by name", cmd_execute_command },
		{ "focus-search", "Search the library", cmd_focus_search },
		{ "switch-collection", "Show a view, collection or tag", cmd_switch_collection },
		{ "show-library", "Show the whole library", cmd_show_library },
		{ "show-favorites", "Show favourites", cmd_show_favorites },
		{ "show-recent", "Show recently played", cmd_show_recent },
		{ "show-running", "Show running items", cmd_show_running },
		{ "show-continue", "Show what to continue watching (media servers)", cmd_show_continue },
		{ "play-episode", "Play an episode or track of the selected show or album", cmd_play_episode },
		{ "toggle-watched", "Mark the selected media item watched or unwatched", cmd_toggle_watched },
		{ "media-servers", "Add, sync and remove media servers (Jellyfin, Plex)", cmd_media_servers },
		{ "sync-media", "Sync the media servers now", cmd_sync_media },
		{ "welcome", "Show the welcome screen: where to look, media servers, your own items", cmd_welcome },
		{ "choose-cover", "Choose the selected item's cover (or hero, logo, icon) from SteamGridDB and Steam",
		  cmd_choose_cover },
		{ "show-stats", "Show playtime over the last weeks, with an org export", cmd_show_stats },
		{ "show-health", "Show what is wrong: items that cannot launch, missing covers, duplicates", cmd_show_health },
		{ "random-item", "Pick something to play (the backlog and the never played first)", cmd_random_item },
		{ "item-menu", "Show the selected item's menu (as a right click does)", cmd_item_menu },
		{ "add-item", "Add your own program, script, game or link", cmd_add_item },
		{ "edit-item", "Edit the selected item (title, kind, tags, artwork)", cmd_edit_item },
		{ "remove-item", "Remove the selected item from the library", cmd_remove_item },
		{ "toggle-favorite", "Mark or unmark the selected item as a favourite", cmd_toggle_favorite },
		{ "toggle-hidden", "Hide or show the selected item", cmd_toggle_hidden },
		{ "tag-item", "Add or remove a tag", cmd_tag_item },
		{ "add-note", "Add a note to the selected item", cmd_add_note },
		{ "add-link", "Add a link to the selected item", cmd_add_link },
		{ "query", "Show the items an LQL query returns", cmd_query },
		{ "new-collection", "Create a collection", cmd_new_collection },
		{ "add-to-collection", "Add the selected item to a collection", cmd_add_to_collection },
		{ "toggle-view", "Switch between grid and list", cmd_toggle_view },
		{ "toggle-in-all-items", "Show or hide the media library on view in All items", cmd_toggle_in_all_items },
		{ "toggle-sidebar", "Show or hide the sidebar", cmd_toggle_sidebar },
		{ "next-theme", "Switch to the next colour theme", cmd_next_theme },
		{ "zoom-in", "Bigger covers", cmd_zoom_in },
		{ "zoom-out", "Smaller covers", cmd_zoom_out },
		{ "scan-library", "Scan providers for new items", cmd_scan_library },
		{ "fetch-metadata", "Fetch metadata and artwork", cmd_fetch_metadata },
		{ "refresh", "Reload the library", cmd_refresh },
		{ "preferences", "Open preferences", cmd_preferences },
		{ "describe-bindings", "List commands and their keys", cmd_describe_bindings },
		{ "quit", "Close the window", cmd_quit },
		{ "toggle-couch-mode", "Full screen with large covers, for a gamepad", cmd_toggle_couch_mode },
		{ "next-view", "Show the next view, collection or tag", cmd_next_view },
		{ "previous-view", "Show the previous view, collection or tag", cmd_previous_view },
		{ "edit-profile", "Edit the selected item's default (or named) profile", cmd_edit_profile },
		{ "new-profile", "Add a launch profile to the selected item", cmd_new_profile },
		{ "save-backups", "Save games: back up or restore several games at once", cmd_save_backups },
		{ "backup-saves", "Back up the selected item's saves", cmd_backup_saves },
		{ "restore-saves", "Restore the selected item's newest save backup", cmd_restore_saves },
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(table); i++)
		launch_commands_register(self->commands, table[i].name, table[i].description, table[i].func, self, NULL);
}

/* -- keys -------------------------------------------------------------------------------- */

/* whether focus is in a text field */
static gboolean
typing(
	LaunchGtkWindow *self
){
	GtkWidget *focus;

	focus = gtk_root_get_focus(GTK_ROOT(self));
	return focus != NULL && (GTK_IS_TEXT(focus) || GTK_IS_EDITABLE(focus) || GTK_IS_TEXT_VIEW(focus));
}

/* one key from any source: minibuffer first, then the keymap */
static gboolean
handle_key(
	LaunchGtkWindow *self,
	const gchar     *name,
	gunichar         ch
){
	g_autofree gchar *command = NULL;
	LaunchKeymapState state;
	LaunchKeyResult result;

	if (name == NULL)
		return FALSE;
	if (launch_minibuffer_is_active(self->minibuffer))
		return launch_minibuffer_handle_key(self->minibuffer, name, ch);

	state = typing(self) ? LAUNCH_KEYMAP_INSERT : LAUNCH_KEYMAP_NORMAL;
	if (state == LAUNCH_KEYMAP_INSERT && g_strcmp0(name, "ESC") == 0 &&
	    launch_keymap_get_pending(self->keymap)[0] == '\0')
	{
		/* leave the text field: back to normal state */
		gtk_widget_grab_focus(gtk_stack_get_visible_child(self->views));
		return TRUE;
	}
	result = launch_keymap_feed(self->keymap, state, name, &command);
	switch (result)
	{
	case LAUNCH_KEY_COMMAND:
		hide_whichkey(self);
		launch_gtk_window_run_command(self, command);
		return TRUE;
	case LAUNCH_KEY_PENDING:
		show_whichkey(self, state);
		return TRUE;
	case LAUNCH_KEY_CANCELLED:
		hide_whichkey(self);
		echo(self, "Quit");
		return TRUE;
	case LAUNCH_KEY_UNDEFINED:
		{
			g_autofree gchar *text = g_strdup_printf("%s is undefined", name);

			hide_whichkey(self);
			echo(self, text);
			return TRUE;
		}
	case LAUNCH_KEY_PASS:
	default:
		/* Emacs-style type-to-search in normal state */
		if (state == LAUNCH_KEYMAP_NORMAL && ch != 0 && g_unichar_isalnum(ch) && strchr(name, '-') == NULL &&
		    launch_keymap_get_profile(self->keymap) == LAUNCH_KEYMAP_EMACS)
		{
			gchar buf[8] = { 0 };

			g_unichar_to_utf8(ch, buf);
			gtk_widget_grab_focus(GTK_WIDGET(self->search));
			gtk_editable_set_text(GTK_EDITABLE(self->search), buf);
			gtk_editable_set_position(GTK_EDITABLE(self->search), -1);
			return TRUE;
		}
		return FALSE;
	}
}

static gboolean
on_key_pressed(
	GtkEventControllerKey *controller,
	guint                  keyval,
	guint                  keycode,
	GdkModifierType        state,
	gpointer               user_data
){
	g_autofree gchar *name = NULL;
	LaunchKeyModifiers mods;

	(void)controller;
	(void)keycode;
	mods = LAUNCH_KEY_MOD_NONE;
	if (state & GDK_CONTROL_MASK)
		mods |= LAUNCH_KEY_MOD_CONTROL;
	if (state & GDK_ALT_MASK)
		mods |= LAUNCH_KEY_MOD_META;
	if (state & GDK_SHIFT_MASK)
		mods |= LAUNCH_KEY_MOD_SHIFT;
	if (state & GDK_SUPER_MASK)
		mods |= LAUNCH_KEY_MOD_SUPER;
	name = launch_key_name(gdk_keyval_name(keyval), gdk_keyval_to_unicode(keyval), mods);
	return handle_key(LAUNCH_GTK_WINDOW(user_data), name, gdk_keyval_to_unicode(keyval));
}

/**
 * launch_gtk_window_feed_keys:
 *
 * Feeds space-separated key names as if typed (screenshots, tests, the
 * control socket's ui.keys).
 */
void
launch_gtk_window_feed_keys(
	LaunchGtkWindow *self,
	const gchar     *keys
){
	g_auto(GStrv) names = NULL;
	guint i;

	g_return_if_fail(LAUNCH_IS_GTK_WINDOW(self));
	names = g_strsplit(keys, " ", -1);
	for (i = 0; names[i] != NULL; i++)
	{
		gunichar ch = g_utf8_strlen(names[i], -1) == 1 ? g_utf8_get_char(names[i]) : 0;

		if (g_strcmp0(names[i], "SPC") == 0)
			ch = ' ';
		handle_key(self, names[i], ch);
	}
}

/* -- the item menu (right click on a card or row) ---------------------------------------- */

static void
on_menu_command(
	GtkButton *button,
	gpointer   user_data
){
	LaunchGtkWindow *self = user_data;
	GtkWidget *popover = gtk_widget_get_ancestor(GTK_WIDGET(button), GTK_TYPE_POPOVER);
	g_autofree gchar *command = g_strdup(g_object_get_data(G_OBJECT(button), "command"));

	/* close first: the command may open a dialog or the minibuffer */
	if (popover != NULL)
		gtk_popover_popdown(GTK_POPOVER(popover));
	launch_gtk_window_run_command(self, command);
}

static void
menu_button(
	LaunchGtkWindow *self,
	GtkWidget       *box,
	const gchar     *icon,
	const gchar     *label,
	const gchar     *command
){
	GtkWidget *button = gtk_button_new();
	GtkWidget *content = adw_button_content_new();

	adw_button_content_set_icon_name(ADW_BUTTON_CONTENT(content), icon);
	adw_button_content_set_label(ADW_BUTTON_CONTENT(content), label);
	gtk_widget_set_halign(content, GTK_ALIGN_START);
	gtk_button_set_child(GTK_BUTTON(button), content);
	gtk_widget_add_css_class(button, "flat");
	g_object_set_data_full(G_OBJECT(button), "command", g_strdup(command), g_free);
	g_signal_connect(button, "clicked", G_CALLBACK(on_menu_command), self);
	gtk_box_append(GTK_BOX(box), button);
}

static void
menu_separator(
	GtkWidget *box
){
	GtkWidget *separator = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);

	gtk_widget_set_margin_top(separator, 4);
	gtk_widget_set_margin_bottom(separator, 4);
	gtk_box_append(GTK_BOX(box), separator);
}

/*
 * the item menu: what the selected item's commands do, by its state
 * (stop while it runs, unfavourite a favourite, the media entries for
 * movies, shows and albums), shown over @anchor at (@x, @y); every entry
 * runs a named command on the selection, so it is the same as M-x
 */
static void
popup_item_menu(
	LaunchGtkWindow *self,
	LaunchItem      *item,
	GtkWidget       *anchor,
	gdouble          x,
	gdouble          y
){
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	GtkWidget *popover;
	GdkRectangle where;
	LaunchItemKind kind = launch_item_get_kind(item);
	gboolean media = kind == LAUNCH_ITEM_KIND_MOVIE || kind == LAUNCH_ITEM_KIND_SHOW || kind == LAUNCH_ITEM_KIND_ALBUM;

	gtk_widget_add_css_class(box, "launch-item-menu");
	if (item_is_running(self, item))
		menu_button(self, box, "media-playback-stop-symbolic", "Stop", "stop-session");
	else
		menu_button(self, box, "media-playback-start-symbolic", media ? "Play" : "Launch", "launch-item");
	if (kind == LAUNCH_ITEM_KIND_SHOW || kind == LAUNCH_ITEM_KIND_ALBUM)
		menu_button(self, box, "view-list-bullet-symbolic", kind == LAUNCH_ITEM_KIND_SHOW ? "Play an episode…"
		            : "Play a track…", "play-episode");
	if (!media)
		menu_button(self, box, "view-more-horizontal-symbolic", "Launch with profile…", "launch-with-profile");
	menu_button(self, box, "go-next-symbolic", "Open its page", "open-item");
	menu_separator(box);
	menu_button(self, box, launch_item_get_favorite(item) ? "non-starred-symbolic" : "starred-symbolic",
	            launch_item_get_favorite(item) ? "Remove from favourites" : "Add to favourites", "toggle-favorite");
	if (media)
		menu_button(self, box, "object-select-symbolic", "Mark watched or unwatched", "toggle-watched");
	menu_button(self, box, "tag-symbolic", "Tag…", "tag-item");
	menu_button(self, box, "folder-new-symbolic", "Add to collection…", "add-to-collection");
	menu_button(self, box, "document-edit-symbolic", "Edit…", "edit-item");
	if (!media)
	{
		menu_button(self, box, "image-x-generic-symbolic", "Choose cover…", "choose-cover");
		menu_button(self, box, "folder-download-symbolic", "Fetch metadata and artwork", "fetch-metadata");
	}
	if (!media)
		menu_button(self, box, "document-properties-symbolic", "Edit default profile…", "edit-profile");
	menu_separator(box);
	menu_button(self, box, launch_item_get_hidden(item) ? "view-reveal-symbolic" : "view-conceal-symbolic",
	            launch_item_get_hidden(item) ? "Show in the library" : "Hide from the library", "toggle-hidden");
	menu_button(self, box, "user-trash-symbolic", "Remove…", "remove-item");

	popover = gtk_popover_new();
	gtk_popover_set_has_arrow(GTK_POPOVER(popover), FALSE);
	gtk_widget_set_halign(popover, GTK_ALIGN_START);
	gtk_popover_set_child(GTK_POPOVER(popover), box);
	gtk_widget_set_parent(popover, anchor);
	where.x = (gint)x;
	where.y = (gint)y;
	where.width = 1;
	where.height = 1;
	gtk_popover_set_pointing_to(GTK_POPOVER(popover), &where);
	/* unparented when closed: the card may be recycled meanwhile */
	g_signal_connect(popover, "closed", G_CALLBACK(gtk_widget_unparent), NULL);
	if (self->item_menu != NULL)
		g_object_remove_weak_pointer(G_OBJECT(self->item_menu), (gpointer *)&self->item_menu);
	self->item_menu = popover;
	g_object_add_weak_pointer(G_OBJECT(popover), (gpointer *)&self->item_menu);
	gtk_popover_popup(GTK_POPOVER(popover));
}

/* right click (or a long press) on a card or row: select it, then its menu */
static void
on_item_pressed(
	GtkGesture *gesture,
	gdouble     x,
	gdouble     y,
	gpointer    user_data
){
	LaunchGtkWindow *self = user_data;
	GtkWidget *cell = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture));
	GtkListItem *list_item = g_object_get_data(G_OBJECT(cell), "list-item");
	LaunchItem *item;
	guint position;

	if (list_item == NULL || (item = gtk_list_item_get_item(list_item)) == NULL)
		return;
	position = gtk_list_item_get_position(list_item);
	if (position != GTK_INVALID_LIST_POSITION)
		select_position(self, position);
	gtk_gesture_set_state(gesture, GTK_EVENT_SEQUENCE_CLAIMED);
	popup_item_menu(self, item, cell, x, y);
}

static void
on_item_right_click(
	GtkGestureClick *gesture,
	gint             n_press,
	gdouble          x,
	gdouble          y,
	gpointer         user_data
){
	(void)n_press;
	on_item_pressed(GTK_GESTURE(gesture), x, y, user_data);
}

/* the item menu on a card or row: right click, or a long press on touch */
static void
add_item_menu(
	LaunchGtkWindow *self,
	GtkWidget       *cell,
	GtkListItem     *list_item
){
	GtkGesture *click = gtk_gesture_click_new();
	GtkGesture *press = gtk_gesture_long_press_new();

	g_object_set_data(G_OBJECT(cell), "list-item", list_item);
	gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_SECONDARY);
	g_signal_connect(click, "pressed", G_CALLBACK(on_item_right_click), self);
	gtk_widget_add_controller(cell, GTK_EVENT_CONTROLLER(click));
	gtk_gesture_single_set_touch_only(GTK_GESTURE_SINGLE(press), TRUE);
	g_signal_connect(press, "pressed", G_CALLBACK(on_item_pressed), self);
	gtk_widget_add_controller(cell, GTK_EVENT_CONTROLLER(press));
}

/* -- cards -------------------------------------------------------------------------------- */

static void
card_setup(
	GtkSignalListItemFactory *factory,
	GtkListItem              *list_item,
	gpointer                  user_data
){
	LaunchGtkWindow *self;
	GtkWidget *card;
	GtkWidget *overlay;
	GtkWidget *cover;
	GtkWidget *badges;
	GtkWidget *favorite;
	GtkWidget *running;
	GtkWidget *title;
	GtkWidget *subtitle;

	(void)factory;
	self = user_data;
	card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_widget_add_css_class(card, "launch-card");
	overlay = gtk_overlay_new();
	cover = launch_gtk_cover_new(self->library, FALSE);
	launch_gtk_cover_set_size(LAUNCH_GTK_COVER(cover), self->card_size, self->card_size * 3 / 2);
	gtk_overlay_set_child(GTK_OVERLAY(overlay), cover);
	badges = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_set_halign(badges, GTK_ALIGN_END);
	gtk_widget_set_valign(badges, GTK_ALIGN_START);
	running = gtk_label_new("● RUNNING");
	gtk_widget_add_css_class(running, "launch-badge");
	gtk_widget_add_css_class(running, "running");
	favorite = gtk_label_new("★");
	gtk_widget_add_css_class(favorite, "launch-badge");
	gtk_widget_add_css_class(favorite, "favorite");
	gtk_box_append(GTK_BOX(badges), running);
	gtk_box_append(GTK_BOX(badges), favorite);
	gtk_overlay_add_overlay(GTK_OVERLAY(overlay), badges);
	title = gtk_label_new(NULL);
	gtk_widget_add_css_class(title, "launch-card-title");
	gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
	gtk_label_set_xalign(GTK_LABEL(title), 0.0f);
	gtk_label_set_max_width_chars(GTK_LABEL(title), 1);
	subtitle = gtk_label_new(NULL);
	gtk_widget_add_css_class(subtitle, "launch-card-subtitle");
	gtk_label_set_ellipsize(GTK_LABEL(subtitle), PANGO_ELLIPSIZE_END);
	gtk_label_set_xalign(GTK_LABEL(subtitle), 0.0f);
	gtk_label_set_max_width_chars(GTK_LABEL(subtitle), 1);
	gtk_box_append(GTK_BOX(card), overlay);
	gtk_box_append(GTK_BOX(card), title);
	gtk_box_append(GTK_BOX(card), subtitle);
	g_object_set_data(G_OBJECT(card), "cover", cover);
	g_object_set_data(G_OBJECT(card), "favorite", favorite);
	g_object_set_data(G_OBJECT(card), "running", running);
	g_object_set_data(G_OBJECT(card), "title", title);
	g_object_set_data(G_OBJECT(card), "subtitle", subtitle);
	add_item_menu(self, card, list_item);
	gtk_list_item_set_child(list_item, card);
}

/* "game · 12h 30m" / "app · never played"; in continue watching what
 * plays ("S01E02 · The Long Haul", "1:00:00 left") */
static gchar *
item_subtitle(
	LaunchGtkWindow *self,
	LaunchItem      *item
){
	gint64 playtime;
	const gchar *kind;
	LaunchMediaEntry *next;

	if (self->view == VIEW_HEALTH && self->health != NULL && g_hash_table_contains(self->health, launch_item_get_id(item)))
		return g_strdup(g_hash_table_lookup(self->health, launch_item_get_id(item)));
	next = self->view == VIEW_CONTINUE && self->continue_entries != NULL
	       ? g_hash_table_lookup(self->continue_entries, launch_item_get_id(item)) : NULL;
	if (next != NULL && next->kind == LAUNCH_MEDIA_ENTRY_EPISODE)
		return g_strdup_printf("S%02dE%02d · %s", next->parent_index, next->index, next->title);
	if (next != NULL && next->duration > next->position && next->position > 0)
	{
		gint64 left = (next->duration - next->position) / 60000;

		return left >= 60 ? g_strdup_printf("%" G_GINT64_FORMAT "h %02" G_GINT64_FORMAT "m left", left / 60, left % 60)
		                  : g_strdup_printf("%" G_GINT64_FORMAT " min left", MAX(left, 1));
	}

	kind = launch_enum_to_nick(LAUNCH_TYPE_ITEM_KIND, launch_item_get_kind(item));
	playtime = launch_item_get_playtime(item);
	if (playtime >= 3600)
		return g_strdup_printf("%s · %" G_GINT64_FORMAT "h %" G_GINT64_FORMAT "m", kind, playtime / 3600,
		                       (playtime % 3600) / 60);
	if (playtime >= 60)
		return g_strdup_printf("%s · %" G_GINT64_FORMAT "m", kind, playtime / 60);
	if (launch_item_get_launch_count(item) > 0)
		return g_strdup_printf("%s · played", kind);
	return g_strdup_printf("%s · %s", kind, launch_item_get_provider(item));
}

static void
card_bind(
	GtkSignalListItemFactory *factory,
	GtkListItem              *list_item,
	gpointer                  user_data
){
	LaunchGtkWindow *self;
	GtkWidget *card;
	LaunchItem *item;
	g_autofree gchar *subtitle = NULL;

	(void)factory;
	self = user_data;
	card = gtk_list_item_get_child(list_item);
	item = gtk_list_item_get_item(list_item);
	launch_gtk_cover_set_item(g_object_get_data(G_OBJECT(card), "cover"), item);
	launch_gtk_cover_set_size(g_object_get_data(G_OBJECT(card), "cover"), self->card_size, self->card_size * 3 / 2);
	gtk_label_set_text(g_object_get_data(G_OBJECT(card), "title"), launch_item_get_title(item));
	/* generated covers already paint the title: only real art needs the label */
	gtk_widget_set_visible(g_object_get_data(G_OBJECT(card), "title"),
	                       launch_gtk_cover_has_artwork(g_object_get_data(G_OBJECT(card), "cover")));
	subtitle = item_subtitle(self, item);
	gtk_label_set_text(g_object_get_data(G_OBJECT(card), "subtitle"), subtitle);
	gtk_widget_set_visible(g_object_get_data(G_OBJECT(card), "favorite"), launch_item_get_favorite(item));
	gtk_widget_set_visible(g_object_get_data(G_OBJECT(card), "running"), item_is_running(self, item));
	gtk_widget_set_size_request(card, self->card_size, -1);
}

static void
row_setup(
	GtkSignalListItemFactory *factory,
	GtkListItem              *list_item,
	gpointer                  user_data
){
	LaunchGtkWindow *self;
	GtkWidget *row;
	GtkWidget *cover;
	GtkWidget *texts;
	GtkWidget *title;
	GtkWidget *subtitle;
	GtkWidget *tags;

	(void)factory;
	self = user_data;
	row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
	cover = launch_gtk_cover_new(self->library, FALSE);
	launch_gtk_cover_set_size(LAUNCH_GTK_COVER(cover), 40, 60);
	gtk_widget_add_css_class(cover, "launch-list-cover");
	texts = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_widget_set_valign(texts, GTK_ALIGN_CENTER);
	gtk_widget_set_hexpand(texts, TRUE);
	title = gtk_label_new(NULL);
	gtk_widget_add_css_class(title, "launch-card-title");
	gtk_label_set_xalign(GTK_LABEL(title), 0.0f);
	gtk_widget_set_margin_top(title, 0);
	subtitle = gtk_label_new(NULL);
	gtk_widget_add_css_class(subtitle, "launch-card-subtitle");
	gtk_label_set_xalign(GTK_LABEL(subtitle), 0.0f);
	tags = gtk_label_new(NULL);
	gtk_widget_add_css_class(tags, "launch-card-subtitle");
	gtk_box_append(GTK_BOX(texts), title);
	gtk_box_append(GTK_BOX(texts), subtitle);
	gtk_box_append(GTK_BOX(row), cover);
	gtk_box_append(GTK_BOX(row), texts);
	gtk_box_append(GTK_BOX(row), tags);
	g_object_set_data(G_OBJECT(row), "cover", cover);
	g_object_set_data(G_OBJECT(row), "title", title);
	g_object_set_data(G_OBJECT(row), "subtitle", subtitle);
	g_object_set_data(G_OBJECT(row), "tags", tags);
	add_item_menu(self, row, list_item);
	gtk_list_item_set_child(list_item, row);
}

static void
row_bind(
	GtkSignalListItemFactory *factory,
	GtkListItem              *list_item,
	gpointer                  user_data
){
	GtkWidget *row;
	LaunchItem *item;
	g_autofree gchar *subtitle = NULL;
	g_autofree gchar *tags = NULL;

	(void)factory;
	row = gtk_list_item_get_child(list_item);
	item = gtk_list_item_get_item(list_item);
	launch_gtk_cover_set_item(g_object_get_data(G_OBJECT(row), "cover"), item);
	gtk_label_set_text(g_object_get_data(G_OBJECT(row), "title"), launch_item_get_title(item));
	subtitle = item_subtitle(LAUNCH_GTK_WINDOW(user_data), item);
	gtk_label_set_text(g_object_get_data(G_OBJECT(row), "subtitle"), subtitle);
	tags = g_strjoinv("  #", (gchar **)launch_item_get_tags(item));
	if (*tags != '\0')
	{
		g_autofree gchar *with_hash = g_strdup_printf("#%s", tags);

		gtk_label_set_text(g_object_get_data(G_OBJECT(row), "tags"), with_hash);
	}
	else
		gtk_label_set_text(g_object_get_data(G_OBJECT(row), "tags"), "");
}

static void
on_activate(
	GtkWidget *view,
	guint      position,
	gpointer   user_data
){
	LaunchGtkWindow *self;

	(void)view;
	self = user_data;
	select_position(self, position);
	launch_gtk_window_show_detail(self, launch_gtk_window_get_selected(self));
}

static void
on_selection_changed(
	GtkSelectionModel *model,
	guint              position,
	guint              n_items,
	gpointer           user_data
){
	LaunchGtkWindow *self;
	LaunchItem *item;

	(void)model;
	(void)position;
	(void)n_items;
	self = user_data;
	item = launch_gtk_window_get_selected(self);
	if (item != NULL && self->config->ui.dynamic_accent)
	{
		g_autofree gchar *accent = launch_gtk_item_accent(self->library, item);

		launch_gtk_style_set_accent(accent);
	}
}

/* -- continue watching ------------------------------------------------------------------------- */

static void
on_continue_loaded(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) entries = NULL;
	LaunchGtkWindow *self;
	guint i;

	entries = launch_media_manager_list_continue_finish(LAUNCH_MEDIA_MANAGER(source), result, &error);
	if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		return;
	self = user_data;
	if (entries == NULL)
	{
		launch_gtk_window_toast(self, error->message);
		return;
	}
	/* one card per item: a show's newest entry stands for it */
	g_clear_pointer(&self->continue_order, g_hash_table_unref);
	g_clear_pointer(&self->continue_entries, g_hash_table_unref);
	self->continue_order = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	self->continue_entries = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
	                                               (GDestroyNotify)launch_media_entry_free);
	for (i = 0; i < entries->len; i++)
	{
		LaunchMediaEntry *entry = g_ptr_array_index(entries, i);
		LaunchItem *item = launch_media_manager_get_entry_item(launch_app_get_media(self->app), entry);

		if (item == NULL || g_hash_table_contains(self->continue_order, launch_item_get_id(item)))
			continue;
		g_hash_table_insert(self->continue_order, g_strdup(launch_item_get_id(item)),
		                    GUINT_TO_POINTER(g_hash_table_size(self->continue_order) + 1));
		g_hash_table_insert(self->continue_entries, g_strdup(launch_item_get_id(item)), launch_media_entry_copy(entry));
	}
	if (self->view == VIEW_CONTINUE)
	{
		refilter(self);
		if (n_visible(self) > 0)
			select_position(self, 0);
	}
}

/* reads continue watching (the manager caches it for media.continue_minutes) */
static void
load_continue(
	LaunchGtkWindow *self
){
	launch_media_manager_list_continue_async(launch_app_get_media(self->app), FALSE, self->media_cancellable,
	                                         on_continue_loaded, self);
}

static void
on_continue_changed(
	LaunchMediaManager *media,
	gpointer            user_data
){
	LaunchGtkWindow *self = user_data;

	(void)media;
	if (self->view == VIEW_CONTINUE)
		load_continue(self);
}

/**
 * launch_gtk_window_get_continue_entry:
 * @self: the window
 * @item: an item
 *
 * Returns: (transfer none) (nullable): what continue watching would play
 *   for @item, if it was read
 */
LaunchMediaEntry *
launch_gtk_window_get_continue_entry(
	LaunchGtkWindow *self,
	LaunchItem      *item
){
	g_return_val_if_fail(LAUNCH_IS_GTK_WINDOW(self), NULL);
	return self->continue_entries != NULL ? g_hash_table_lookup(self->continue_entries, launch_item_get_id(item)) : NULL;
}

/* -- sidebar ------------------------------------------------------------------------------- */

static GtkWidget *
sidebar_row(
	const gchar *icon,
	const gchar *label,
	const gchar *count,
	const gchar *target
){
	GtkWidget *row;
	GtkWidget *box;
	GtkWidget *text;

	row = gtk_list_box_row_new();
	box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	gtk_box_append(GTK_BOX(box), gtk_image_new_from_icon_name(icon));
	text = gtk_label_new(label);
	gtk_label_set_xalign(GTK_LABEL(text), 0.0f);
	gtk_label_set_ellipsize(GTK_LABEL(text), PANGO_ELLIPSIZE_END);
	gtk_widget_set_hexpand(text, TRUE);
	gtk_box_append(GTK_BOX(box), text);
	if (count != NULL)
	{
		GtkWidget *c = gtk_label_new(count);

		gtk_widget_add_css_class(c, "launch-count");
		gtk_box_append(GTK_BOX(box), c);
	}
	gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
	g_object_set_data_full(G_OBJECT(row), "target", g_strdup(target), g_free);
	return row;
}

static GtkWidget *
sidebar_section(
	const gchar *label
){
	GtkWidget *row;
	GtkWidget *text;

	row = gtk_list_box_row_new();
	text = gtk_label_new(label);
	gtk_widget_add_css_class(text, "launch-section");
	gtk_label_set_xalign(GTK_LABEL(text), 0.0f);
	gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), text);
	gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), FALSE);
	gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(row), FALSE);
	return row;
}

/* a symbolic icon for a provider's sidebar row */
static const gchar *
provider_icon(
	const gchar *id
){
	if (g_strcmp0(id, LAUNCH_PROVIDER_STEAM) == 0 || g_strcmp0(id, LAUNCH_PROVIDER_LUTRIS) == 0 ||
	    g_strcmp0(id, LAUNCH_PROVIDER_HEROIC) == 0 || g_strcmp0(id, LAUNCH_PROVIDER_ITCH) == 0)
		return "input-gaming-symbolic";
	if (g_strcmp0(id, LAUNCH_PROVIDER_EMULATOR) == 0)
		return "media-optical-symbolic";
	if (g_strcmp0(id, LAUNCH_PROVIDER_FLATPAK) == 0)
		return "package-x-generic-symbolic";
	if (g_strcmp0(id, LAUNCH_PROVIDER_WINE) == 0 || g_strcmp0(id, LAUNCH_PROVIDER_BOTTLES) == 0)
		return "application-x-executable-symbolic";
	if (g_strcmp0(id, LAUNCH_PROVIDER_SOURCE) == 0)
		return "text-x-script-symbolic";
	if (g_strcmp0(id, "jellyfin") == 0 || g_strcmp0(id, "plex") == 0)
		return "video-x-generic-symbolic";
	return "application-x-executable-symbolic";
}

/* the icon of a media library's row */
static const gchar *
library_icon(
	LaunchMediaLibraryKind kind
){
	switch (kind)
	{
	case LAUNCH_MEDIA_LIBRARY_MOVIES:
		return "video-x-generic-symbolic";
	case LAUNCH_MEDIA_LIBRARY_SHOWS:
		return "video-display-symbolic";
	case LAUNCH_MEDIA_LIBRARY_MUSIC:
		return "audio-x-generic-symbolic";
	case LAUNCH_MEDIA_LIBRARY_MIXED:
	case LAUNCH_MEDIA_LIBRARY_OTHER:
	default:
		return "folder-videos-symbolic";
	}
}

static void schedule_library_idle(LaunchGtkWindow *self, gboolean refilter_views);

/* the disclosure arrow of a server row: fold or unfold its libraries */
static void
on_server_disclosure(
	GtkButton *button,
	gpointer   user_data
){
	LaunchGtkWindow *self = user_data;
	const gchar *server_id = g_object_get_data(G_OBJECT(button), "server-id");

	if (!g_hash_table_remove(self->collapsed_servers, server_id))
		g_hash_table_add(self->collapsed_servers, g_strdup(server_id));
	/* not from inside the button's own handler: the row is rebuilt */
	schedule_library_idle(self, FALSE);
}

/* the "Show in All items" check of a library's popover */
static void
on_library_in_all_items(
	GtkCheckButton *check,
	gpointer        user_data
){
	LaunchGtkWindow *self = user_data;
	g_autoptr(GError) error = NULL;

	if (!launch_media_manager_set_library_in_all_items(launch_app_get_media(self->app),
	                                                   g_object_get_data(G_OBJECT(check), "server-id"),
	                                                   g_object_get_data(G_OBJECT(check), "library-id"),
	                                                   gtk_check_button_get_active(check), &error))
		launch_gtk_window_toast(self, error->message);
}

/* right click on a library row: its "Show in All items" switch */
static void
on_library_row_pressed(
	GtkGestureClick *gesture,
	gint             n_press,
	gdouble          x,
	gdouble          y,
	gpointer         user_data
){
	LaunchGtkWindow *self = user_data;
	GtkWidget *row = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture));
	GtkWidget *popover;
	GtkWidget *check;
	GdkRectangle where;

	(void)n_press;
	check = gtk_check_button_new_with_label("Show in All items");
	gtk_check_button_set_active(GTK_CHECK_BUTTON(check),
	                            GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "in-all-items")));
	g_object_set_data_full(G_OBJECT(check), "server-id", g_strdup(g_object_get_data(G_OBJECT(row), "server-id")),
	                       g_free);
	g_object_set_data_full(G_OBJECT(check), "library-id", g_strdup(g_object_get_data(G_OBJECT(row), "library-id")),
	                       g_free);
	g_signal_connect(check, "toggled", G_CALLBACK(on_library_in_all_items), self);
	popover = gtk_popover_new();
	gtk_popover_set_child(GTK_POPOVER(popover), check);
	gtk_widget_set_parent(popover, row);
	where.x = (gint)x;
	where.y = (gint)y;
	where.width = 1;
	where.height = 1;
	gtk_popover_set_pointing_to(GTK_POPOVER(popover), &where);
	/* unparented when closed (the row may be rebuilt meanwhile) */
	g_signal_connect(popover, "closed", G_CALLBACK(gtk_widget_unparent), NULL);
	gtk_popover_popup(GTK_POPOVER(popover));
}

/*
 * a media server's sidebar row and, unless folded, a row per library it
 * provides (indented; a library switched out of All items shows a dimmed
 * "hidden" sign; right click switches it)
 */
static void
append_server_tree(
	LaunchGtkWindow   *self,
	LaunchMediaServer *server,
	const gchar       *count,
	const gchar       *target
){
	g_autoptr(GPtrArray) libraries = launch_media_manager_list_libraries(launch_app_get_media(self->app), server->id);
	gboolean folded = g_hash_table_contains(self->collapsed_servers, server->id);
	GtkWidget *row;
	guint i;

	row = sidebar_row(server->enabled ? "network-server-symbolic" : "network-offline-symbolic", server->name, count,
	                  target);
	if (libraries->len > 0)
	{
		GtkWidget *box = gtk_list_box_row_get_child(GTK_LIST_BOX_ROW(row));
		GtkWidget *arrow = gtk_button_new_from_icon_name(folded ? "pan-end-symbolic" : "pan-down-symbolic");

		gtk_widget_add_css_class(arrow, "flat");
		gtk_widget_add_css_class(arrow, "launch-disclosure");
		gtk_widget_set_valign(arrow, GTK_ALIGN_CENTER);
		gtk_widget_set_tooltip_text(arrow, folded ? "Show its libraries" : "Hide its libraries");
		g_object_set_data_full(G_OBJECT(arrow), "server-id", g_strdup(server->id), g_free);
		g_signal_connect(arrow, "clicked", G_CALLBACK(on_server_disclosure), self);
		gtk_box_append(GTK_BOX(box), arrow);
	}
	gtk_list_box_append(self->sidebar, row);
	if (folded)
		return;

	for (i = 0; i < libraries->len; i++)
	{
		LaunchMediaLibrary *library = g_ptr_array_index(libraries, i);
		g_autofree gchar *library_target = g_strdup_printf("library:%s:%s", server->id, library->id);
		g_autofree gchar *library_count = g_strdup_printf("%u", library->items);
		GtkGesture *click;
		GtkWidget *child;

		child = sidebar_row(library_icon(library->kind), library->name, library_count, library_target);
		gtk_widget_add_css_class(child, "launch-sidebar-child");
		if (!library->in_all_items)
		{
			GtkWidget *box = gtk_list_box_row_get_child(GTK_LIST_BOX_ROW(child));
			GtkWidget *hidden = gtk_image_new_from_icon_name("view-conceal-symbolic");

			gtk_widget_add_css_class(hidden, "dim-label");
			gtk_widget_set_tooltip_text(hidden, "Not in All items (right click to change)");
			gtk_box_insert_child_after(GTK_BOX(box), hidden, gtk_widget_get_first_child(box));
			gtk_widget_set_tooltip_text(child, "Not in All items");
		}
		g_object_set_data_full(G_OBJECT(child), "server-id", g_strdup(server->id), g_free);
		g_object_set_data_full(G_OBJECT(child), "library-id", g_strdup(library->id), g_free);
		g_object_set_data(G_OBJECT(child), "in-all-items", GINT_TO_POINTER(library->in_all_items));
		click = gtk_gesture_click_new();
		gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_SECONDARY);
		g_signal_connect(click, "pressed", G_CALLBACK(on_library_row_pressed), self);
		gtk_widget_add_controller(child, GTK_EVENT_CONTROLLER(click));
		gtk_list_box_append(self->sidebar, child);
	}
}

/* rebuilds the sidebar: views, collections, smart collections, providers, tags */
static void
refresh_sidebar(
	LaunchGtkWindow *self
){
	GListModel *collections;
	g_auto(GStrv) tags = NULL;
	g_autofree gchar *all = NULL;
	g_autofree gchar *favorites = NULL;
	guint n_favorites;
	guint n_items;
	guint n_all;
	guint i;
	guint j;

	gtk_list_box_remove_all(self->sidebar);
	n_items = g_list_model_get_n_items(G_LIST_MODEL(self->library));
	n_favorites = 0;
	n_all = 0;
	for (i = 0; i < n_items; i++)
	{
		g_autoptr(LaunchItem) item = g_list_model_get_item(G_LIST_MODEL(self->library), i);

		if (launch_item_get_favorite(item))
			n_favorites++;
		if (launch_app_item_in_all_items(self->app, item))
			n_all++;
	}
	all = g_strdup_printf("%u", n_all);
	favorites = g_strdup_printf("%u", n_favorites);
	gtk_list_box_append(self->sidebar, sidebar_section("LIBRARY"));
	gtk_list_box_append(self->sidebar, sidebar_row("view-grid-symbolic", "All items", all, "view:library"));
	gtk_list_box_append(self->sidebar, sidebar_row("starred-symbolic", "Favorites", favorites, "view:favorites"));
	gtk_list_box_append(self->sidebar, sidebar_row("document-open-recent-symbolic", "Recently played", NULL,
	                                               "view:recent"));
	gtk_list_box_append(self->sidebar, sidebar_row("media-playback-start-symbolic", "Running", NULL, "view:running"));
	{
		/* the count of items with a problem, once checked */
		g_autofree gchar *problems = self->health != NULL ? g_strdup_printf("%u", g_hash_table_size(self->health)) : NULL;
		gboolean fine = self->health != NULL && g_hash_table_size(self->health) == 0;

		gtk_list_box_append(self->sidebar, sidebar_row(fine ? "emblem-ok-symbolic" : "dialog-warning-symbolic",
		                                               "Library health", fine ? NULL : problems, "view:health"));
	}
	gtk_list_box_append(self->sidebar, sidebar_row("utilities-system-monitor-symbolic", "Stats", NULL, "view:stats"));

	/* media servers: continue watching, then each server with its items */
	{
		g_autoptr(GPtrArray) servers = launch_media_manager_list_servers(launch_app_get_media(self->app), NULL);
		guint s_index;

		if (servers->len > 0)
		{
			gtk_list_box_append(self->sidebar, sidebar_section("MEDIA"));
			gtk_list_box_append(self->sidebar, sidebar_row("media-playlist-repeat-symbolic", "Continue watching", NULL,
			                                               "view:continue"));
		}
		for (s_index = 0; s_index < servers->len; s_index++)
		{
			LaunchMediaServer *server = g_ptr_array_index(servers, s_index);
			g_autofree gchar *prefix = g_strdup_printf("%s:", server->id);
			g_autofree gchar *target = g_strdup_printf("server:%s", server->id);
			g_autofree gchar *count = NULL;
			guint n = 0;

			for (i = 0; i < n_items; i++)
			{
				g_autoptr(LaunchItem) item = g_list_model_get_item(G_LIST_MODEL(self->library), i);

				if (g_strcmp0(launch_item_get_provider(item), server->backend) == 0 &&
				    g_str_has_prefix(launch_item_get_provider_ref(item), prefix))
					n++;
			}
			count = g_strdup_printf("%u", n);
			append_server_tree(self, server, count, target);
		}
		if (servers->len > 0)
			gtk_list_box_append(self->sidebar, sidebar_row("emblem-system-symbolic", "Media servers…", NULL,
			                                               "action:media-servers"));
	}

	/* collections, then smart collections (saved LQL queries) */
	collections = launch_library_get_collections(self->library);
	for (j = 0; j < 2; j++)
	{
		gboolean smart = j == 1;
		gboolean headed = FALSE;

		for (i = 0; i < g_list_model_get_n_items(collections); i++)
		{
			g_autoptr(LaunchCollection) c = g_list_model_get_item(collections, i);
			g_autofree gchar *target = NULL;

			if (launch_collection_is_smart(c) != smart)
				continue;
			if (!headed)
			{
				gtk_list_box_append(self->sidebar, sidebar_section(smart ? "SMART COLLECTIONS" : "COLLECTIONS"));
				headed = TRUE;
			}
			target = g_strdup_printf("collection:%s", launch_collection_get_id(c));
			gtk_list_box_append(self->sidebar, sidebar_row(smart ? "edit-find-symbolic" : "folder-symbolic",
			                                               launch_collection_get_name(c), NULL, target));
		}
	}

	/* providers with items, by count */
	{
		g_autoptr(GHashTable) counts = g_hash_table_new(g_str_hash, g_str_equal);
		GListModel *providers = launch_provider_registry_list(launch_service_get_providers(self->service));
		gboolean headed = FALSE;

		for (i = 0; i < n_items; i++)
		{
			g_autoptr(LaunchItem) item = g_list_model_get_item(G_LIST_MODEL(self->library), i);
			const gchar *id = launch_item_get_provider(item);

			g_hash_table_replace(counts, (gpointer)id,
			                     GUINT_TO_POINTER(GPOINTER_TO_UINT(g_hash_table_lookup(counts, id)) + 1));
		}
		for (i = 0; i < g_list_model_get_n_items(providers); i++)
		{
			g_autoptr(LaunchProvider) provider = g_list_model_get_item(providers, i);
			guint n = GPOINTER_TO_UINT(g_hash_table_lookup(counts, launch_provider_get_id(provider)));
			g_autofree gchar *target = NULL;
			g_autofree gchar *count = NULL;

			if (n == 0)
				continue;
			if (!headed)
			{
				gtk_list_box_append(self->sidebar, sidebar_section("PROVIDERS"));
				headed = TRUE;
			}
			target = g_strdup_printf("provider:%s", launch_provider_get_id(provider));
			count = g_strdup_printf("%u", n);
			gtk_list_box_append(self->sidebar, sidebar_row(provider_icon(launch_provider_get_id(provider)),
			                                               launch_provider_get_name(provider), count, target));
		}
	}

	tags = launch_library_list_tags(self->library);
	if (tags[0] != NULL)
		gtk_list_box_append(self->sidebar, sidebar_section("TAGS"));
	for (i = 0; tags[i] != NULL; i++)
	{
		g_autofree gchar *target = g_strdup_printf("tag:%s", tags[i]);
		g_autofree gchar *count = NULL;
		guint n = 0;

		for (j = 0; j < n_items; j++)
		{
			g_autoptr(LaunchItem) item = g_list_model_get_item(G_LIST_MODEL(self->library), j);

			if (launch_item_has_tag(item, tags[i]))
				n++;
		}
		count = g_strdup_printf("%u", n);
		gtk_list_box_append(self->sidebar, sidebar_row("user-bookmarks-symbolic", tags[i], count, target));
	}
}

static void
on_sidebar_activated(
	GtkListBox    *box,
	GtkListBoxRow *row,
	gpointer       user_data
){
	(void)box;
	on_minibuffer_accepted(NULL, "switch-collection", g_object_get_data(G_OBJECT(row), "target"), user_data);
}

/* -- jump back in --------------------------------------------------------------------- */

#define JUMP_BACK_ITEMS (8)

/* "2 days ago · 6h 52m" */
static gchar *
jump_subtitle(
	LaunchItem *item
){
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	gint64 ago = g_date_time_to_unix(now) - launch_item_get_last_played(item);
	gint64 playtime = launch_item_get_playtime(item);
	g_autofree gchar *when = NULL;

	if (ago < 3600)
		when = g_strdup("just now");
	else if (ago < 86400)
		when = g_strdup_printf("%" G_GINT64_FORMAT "h ago", ago / 3600);
	else if (ago < 2 * 86400)
		when = g_strdup("yesterday");
	else if (ago < 30 * 86400)
		when = g_strdup_printf("%" G_GINT64_FORMAT " days ago", ago / 86400);
	else
	{
		g_autoptr(GDateTime) then = g_date_time_new_from_unix_local(launch_item_get_last_played(item));

		when = g_date_time_format(then, "%b %e");
	}
	if (playtime >= 3600)
		return g_strdup_printf("%s · %" G_GINT64_FORMAT "h %02" G_GINT64_FORMAT "m", when, playtime / 3600,
		                       (playtime % 3600) / 60);
	if (playtime >= 60)
		return g_strdup_printf("%s · %" G_GINT64_FORMAT "m", when, playtime / 60);
	return g_steal_pointer(&when);
}

/* a tile launches its item */
static void
on_jump_clicked(
	GtkButton *button,
	gpointer   user_data
){
	LaunchGtkWindow *self = user_data;
	LaunchItem *item = launch_library_get_item_by_id(self->library, g_object_get_data(G_OBJECT(button), "item-id"));
	g_autoptr(GError) error = NULL;

	if (item == NULL)
		return;
	if (launch_service_launch(self->service, item, NULL, &error) == NULL)
	{
		launch_gtk_window_toast(self, error->message);
		return;
	}
	{
		g_autofree gchar *text = g_strdup_printf("Launched %s", launch_item_get_title(item));

		launch_gtk_window_toast(self, text);
	}
}

/* right click on a tile: the item's menu, when the item is in the view */
static void
on_jump_right_click(
	GtkGestureClick *gesture,
	gint             n_press,
	gdouble          x,
	gdouble          y,
	gpointer         user_data
){
	LaunchGtkWindow *self = user_data;
	GtkWidget *tile = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture));
	LaunchItem *item = launch_library_get_item_by_id(self->library, g_object_get_data(G_OBJECT(tile), "item-id"));

	(void)n_press;
	if (item != NULL && launch_gtk_window_select_item(self, item))
	{
		gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
		popup_item_menu(self, item, tile, x, y);
	}
}

static GtkWidget *
jump_tile(
	LaunchGtkWindow *self,
	LaunchItem      *item
){
	GtkWidget *button = gtk_button_new();
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	GtkWidget *texts = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	GtkWidget *cover = launch_gtk_cover_new(self->library, FALSE);
	GtkWidget *title = gtk_label_new(launch_item_get_title(item));
	g_autofree gchar *subtitle_text = jump_subtitle(item);
	GtkWidget *subtitle = gtk_label_new(subtitle_text);
	g_autofree gchar *tooltip = g_strdup_printf("Launch %s (right click for more)", launch_item_get_title(item));
	GtkGesture *click = gtk_gesture_click_new();

	launch_gtk_cover_set_item(LAUNCH_GTK_COVER(cover), item);
	launch_gtk_cover_set_size(LAUNCH_GTK_COVER(cover), 48, 72);
	gtk_widget_add_css_class(cover, "launch-list-cover");
	gtk_widget_add_css_class(title, "launch-card-title");
	gtk_label_set_xalign(GTK_LABEL(title), 0.0f);
	gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
	gtk_label_set_max_width_chars(GTK_LABEL(title), 18);
	gtk_label_set_width_chars(GTK_LABEL(title), 18);
	gtk_widget_add_css_class(subtitle, "launch-card-subtitle");
	gtk_label_set_xalign(GTK_LABEL(subtitle), 0.0f);
	gtk_label_set_ellipsize(GTK_LABEL(subtitle), PANGO_ELLIPSIZE_END);
	gtk_label_set_max_width_chars(GTK_LABEL(subtitle), 18);
	gtk_widget_set_valign(texts, GTK_ALIGN_CENTER);
	gtk_box_append(GTK_BOX(texts), title);
	gtk_box_append(GTK_BOX(texts), subtitle);
	gtk_box_append(GTK_BOX(box), cover);
	gtk_box_append(GTK_BOX(box), texts);
	gtk_button_set_child(GTK_BUTTON(button), box);
	gtk_widget_add_css_class(button, "launch-jump-tile");
	gtk_widget_set_tooltip_text(button, tooltip);
	g_object_set_data_full(G_OBJECT(button), "item-id", g_strdup(launch_item_get_id(item)), g_free);
	g_signal_connect(button, "clicked", G_CALLBACK(on_jump_clicked), self);
	gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_SECONDARY);
	g_signal_connect(click, "pressed", G_CALLBACK(on_jump_right_click), self);
	gtk_widget_add_controller(button, GTK_EVENT_CONTROLLER(click));
	return button;
}

/*
 * the "Jump back in" row: shown above All items (not while searching,
 * not in couch mode) with what you played last; rebuilt only when what
 * it would show changed (the order, or an item's last play)
 */
static void
update_jump_back(
	LaunchGtkWindow *self
){
	g_autoptr(GPtrArray) recent = NULL;
	g_autoptr(GString) ids = NULL;
	GtkWidget *child;
	gboolean show;
	guint i;

	if (self->jump_back == NULL)
		return;
	show = self->config->ui.jump_back_in && self->view == VIEW_LIBRARY && self->search_error == NULL &&
	       *gtk_editable_get_text(GTK_EDITABLE(self->search)) == '\0' &&
	       !gtk_widget_has_css_class(GTK_WIDGET(self), "launch-couch");
	recent = show ? launch_library_list_recent(self->library, JUMP_BACK_ITEMS) : NULL;
	show = show && recent->len > 0;
	gtk_widget_set_visible(self->jump_back, show);
	if (!show)
		return;
	ids = g_string_new(NULL);
	for (i = 0; i < recent->len; i++)
	{
		LaunchItem *item = g_ptr_array_index(recent, i);

		g_string_append_printf(ids, "%s@%" G_GINT64_FORMAT "@%s;", launch_item_get_id(item),
		                       launch_item_get_last_played(item), launch_item_get_title(item));
	}
	if (g_strcmp0(ids->str, self->jump_ids) == 0)
		return;
	g_free(self->jump_ids);
	g_clear_pointer(&self->health, g_hash_table_unref);
	self->jump_ids = g_strdup(ids->str);
	while ((child = gtk_widget_get_first_child(self->jump_tiles)) != NULL)
		gtk_box_remove(GTK_BOX(self->jump_tiles), child);
	for (i = 0; i < recent->len; i++)
		gtk_box_append(GTK_BOX(self->jump_tiles), jump_tile(self, g_ptr_array_index(recent, i)));
}

/* -- heading and sessions ---------------------------------------------------------------- */

static void
update_heading(
	LaunchGtkWindow *self
){
	g_autofree gchar *count = NULL;

	gtk_label_set_text(self->heading, self->view_title != NULL ? self->view_title : "Library");
	/* an LQL search that does not parse says why instead of a count */
	if (self->search_error != NULL)
		count = g_strdup_printf("LQL: %s", self->search_error);
	else if (self->view == VIEW_HEALTH)
		count = n_visible(self) == 0
		        ? g_strdup("Nothing wrong: every item launches, every game has a cover, no titles repeat")
		        : g_strdup_printf("%u can't launch · %u without a cover · %u duplicates — right click an item to "
		                          "fix, edit, hide or remove it", self->health_counts[LAUNCH_HEALTH_CANNOT_LAUNCH],
		                          self->health_counts[LAUNCH_HEALTH_NO_COVER],
		                          self->health_counts[LAUNCH_HEALTH_DUPLICATE]);
	else
		count = g_strdup_printf("%u items", n_visible(self));
	gtk_label_set_text(self->subheading, count);
	update_jump_back(self);
	gtk_stack_set_visible_child_name(self->views, n_visible(self) == 0 ? "empty"
	                                 : g_strcmp0(self->config->ui.view, "list") == 0 ? "list" : "grid");
	/* the layout button shows the layout it switches to */
	if (self->view_button != NULL)
	{
		gboolean list = g_strcmp0(self->config->ui.view, "list") == 0;

		gtk_button_set_icon_name(self->view_button, list ? "view-grid-symbolic" : "view-list-symbolic");
		gtk_widget_set_tooltip_text(GTK_WIDGET(self->view_button), list ? "Show as a grid of covers (t v)"
		                                                                : "Show as a list (t v)");
	}
}

static void
on_stop_clicked(
	GtkButton *button,
	gpointer   user_data
){
	LaunchGtkWindow *self;
	LaunchSession *session;
	g_autoptr(GError) error = NULL;

	self = user_data;
	session = g_object_get_data(G_OBJECT(button), "session");
	if (session != NULL && !launch_service_stop(self->service, session, FALSE, &error))
		launch_gtk_window_toast(self, error->message);
}

/* rebuilds the running-sessions bar */
static void
refresh_sessions(
	LaunchGtkWindow *self
){
	GListModel *sessions;
	GtkWidget *child;
	guint i;

	while ((child = gtk_widget_get_first_child(GTK_WIDGET(self->sessions_box))) != NULL)
		gtk_box_remove(self->sessions_box, child);
	sessions = launch_service_get_sessions(self->service);
	for (i = 0; i < g_list_model_get_n_items(sessions); i++)
	{
		g_autoptr(LaunchSession) session = g_list_model_get_item(sessions, i);
		GtkWidget *chip = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
		GtkWidget *dot = gtk_label_new("●");
		GtkWidget *title = gtk_label_new(launch_item_get_title(launch_session_get_item(session)));
		GtkWidget *elapsed = gtk_label_new("");
		GtkWidget *stop = gtk_button_new_from_icon_name("media-playback-stop-symbolic");

		gtk_widget_add_css_class(chip, "launch-session");
		gtk_widget_add_css_class(dot, "launch-session-dot");
		gtk_widget_add_css_class(title, "launch-card-title");
		gtk_widget_set_margin_top(title, 0);
		gtk_widget_add_css_class(elapsed, "launch-mono");
		gtk_widget_add_css_class(stop, "flat");
		gtk_widget_add_css_class(stop, "circular");
		gtk_widget_set_tooltip_text(stop, "Stop");
		g_object_set_data_full(G_OBJECT(stop), "session", g_object_ref(session), g_object_unref);
		g_signal_connect(stop, "clicked", G_CALLBACK(on_stop_clicked), self);
		g_object_set_data_full(G_OBJECT(elapsed), "session", g_object_ref(session), g_object_unref);
		gtk_box_append(GTK_BOX(chip), dot);
		gtk_box_append(GTK_BOX(chip), title);
		gtk_box_append(GTK_BOX(chip), elapsed);
		gtk_box_append(GTK_BOX(chip), stop);
		gtk_box_append(self->sessions_box, chip);
	}
	gtk_revealer_set_reveal_child(self->sessions_revealer, g_list_model_get_n_items(sessions) > 0);
}

/* the live timers */
static gboolean
on_session_tick(
	gpointer user_data
){
	LaunchGtkWindow *self;
	GtkWidget *chip;

	self = user_data;
	for (chip = gtk_widget_get_first_child(GTK_WIDGET(self->sessions_box)); chip != NULL;
	     chip = gtk_widget_get_next_sibling(chip))
	{
		GtkWidget *elapsed = gtk_widget_get_next_sibling(gtk_widget_get_next_sibling(gtk_widget_get_first_child(chip)));
		LaunchSession *session = g_object_get_data(G_OBJECT(elapsed), "session");
		gint64 seconds;
		g_autofree gchar *text = NULL;

		if (session == NULL)
			continue;
		seconds = launch_session_get_elapsed(session);
		text = g_strdup_printf("%" G_GINT64_FORMAT ":%02" G_GINT64_FORMAT ":%02" G_GINT64_FORMAT, seconds / 3600,
		                       (seconds / 60) % 60, seconds % 60);
		gtk_label_set_text(GTK_LABEL(elapsed), text);
	}
	return G_SOURCE_CONTINUE;
}

static void
on_session_event(
	LaunchService *service,
	LaunchSession *session,
	gpointer       user_data
){
	(void)service;
	(void)session;
	refresh_sessions(user_data);
	refilter(user_data);
}

/* -- library and config changes ------------------------------------------------------------ */

/* once per main-loop turn after any item signals: the counts and the
 * sidebar (the views follow the library model's own row changes, so a
 * reload of thousands of rows is not thousands of re-sorts) */
static gboolean
on_library_idle(
	gpointer user_data
){
	LaunchGtkWindow *self = user_data;

	self->library_idle = 0;
	schedule_health_check(self);
	if (self->library_refilter)
	{
		self->library_refilter = FALSE;
		refilter(self);
	}
	update_heading(self);
	refresh_sidebar(self);
	return G_SOURCE_REMOVE;
}

/* the heading, sidebar and (with @refilter_views) the views, once per
 * main-loop turn however many changes ask for it */
static void
schedule_library_idle(
	LaunchGtkWindow *self,
	gboolean         refilter_views
){
	if (refilter_views)
		self->library_refilter = TRUE;
	if (self->library_idle == 0)
		self->library_idle = g_idle_add(on_library_idle, self);
}

/* a library's switch, a sync, or another process changed what All items
 * holds or which libraries exist */
static void
on_libraries_changed(
	LaunchMediaManager *media,
	gpointer            user_data
){
	(void)media;
	schedule_library_idle(user_data, TRUE);
}

static void
on_collections_changed(
	LaunchLibrary *library,
	gpointer       user_data
){
	(void)library;
	refresh_sidebar(user_data);
}

static void
on_item_signal(
	LaunchLibrary *library,
	LaunchItem    *item,
	gpointer       user_data
){
	LaunchGtkWindow *self = user_data;

	(void)library;
	(void)item;
	schedule_library_idle(self, FALSE);
}

static void
on_config_changed(
	LaunchConfig *config,
	const gchar  *key,
	gpointer      user_data
){
	LaunchGtkWindow *self;
	g_autoptr(GError) error = NULL;
	guint i;

	self = user_data;
	if (g_strcmp0(key, "ui.theme") == 0)
		launch_gtk_style_apply_theme(config);
	else if (g_strcmp0(key, "ui.font") == 0 || g_strcmp0(key, "ui.animations") == 0)
		launch_gtk_style_apply_options(config);
	else if (g_str_has_prefix(key, "gamepad."))
		apply_gamepad_config(self);
	else if (g_strcmp0(key, "ui.card_size") == 0)
	{
		self->card_size = effective_card_size(self);
		gtk_widget_queue_resize(GTK_WIDGET(self->grid));
		gtk_filter_changed(GTK_FILTER(self->filter), GTK_FILTER_CHANGE_DIFFERENT);
	}
	else if (g_strcmp0(key, "ui.view") == 0 || g_strcmp0(key, "ui.sort") == 0 || g_strcmp0(key, "ui.show_hidden") == 0)
		refilter(self);
	else if (g_str_has_prefix(key, "all_items."))
		schedule_library_idle(self, TRUE);
	else if (g_strcmp0(key, "ui.dynamic_accent") == 0 && !config->ui.dynamic_accent)
		launch_gtk_style_set_accent(NULL);
	else if (g_str_has_prefix(key, "keys."))
	{
		gint profile;

		if (launch_enum_from_nick(LAUNCH_TYPE_KEYMAP_PROFILE, config->keys.profile, &profile))
			launch_keymap_set_profile(self->keymap, profile);
		for (i = 0; config->keys.bindings[i] != NULL; i++)
			launch_keymap_bind_from_string(self->keymap, config->keys.bindings[i], NULL);
	}
	save_config(self);
}

/* -- construction -------------------------------------------------------------------------- */

/*
 * run_search_query:
 *
 * The search entry starting with '|' is the rest of an LQL pipeline over
 * items ("| filter playtime_h > 10 | sort rating desc").  The ids it
 * returns become the filter; a query that does not parse (yet: the user
 * is typing) keeps the last good result and says why under the heading.
 */
static void
run_search_query(
	LaunchGtkWindow *self,
	const gchar     *text
){
	g_autoptr(GError) error = NULL;
	g_autoptr(GListModel) items = NULL;
	g_autofree gchar *query = NULL;
	g_autofree gchar *rest = g_strstrip(g_strdup(text + 1));
	guint i;

	g_clear_pointer(&self->search_error, g_free);
	query = *rest != '\0' ? g_strdup_printf("items | %s", rest) : g_strdup("items");
	items = launch_query_items(self->library, query, &error);
	if (items == NULL)
	{
		self->search_error = g_strdup(error->message);
		return;
	}
	g_clear_pointer(&self->search_ids, g_hash_table_unref);
	/* id -> position + 1: the query's own order ("| sort rating DESC") wins */
	self->search_ids = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	for (i = 0; i < g_list_model_get_n_items(items); i++)
	{
		g_autoptr(LaunchItem) item = g_list_model_get_item(items, i);

		g_hash_table_insert(self->search_ids, g_strdup(launch_item_get_id(item)), GUINT_TO_POINTER(i + 1));
	}
}

static void
on_search_changed(
	GtkSearchEntry *entry,
	gpointer        user_data
){
	LaunchGtkWindow *self = user_data;
	const gchar *text = gtk_editable_get_text(GTK_EDITABLE(entry));

	if (*text == '|')
	{
		gtk_widget_add_css_class(GTK_WIDGET(entry), "launch-lql");
		run_search_query(self, text);
	}
	else
	{
		gtk_widget_remove_css_class(GTK_WIDGET(entry), "launch-lql");
		g_clear_pointer(&self->search_ids, g_hash_table_unref);
		g_clear_pointer(&self->search_error, g_free);
	}
	refilter(user_data);
	if (n_visible(user_data) > 0)
		select_position(user_data, 0);
}

static void
on_search_activate(
	GtkSearchEntry *entry,
	gpointer        user_data
){
	(void)entry;
	launch_gtk_window_run_command(user_data, "launch-item");
}

static void
on_view_clicked(
	GtkButton *button,
	gpointer   user_data
){
	(void)button;
	launch_gtk_window_run_command(user_data, "toggle-view");
}

static void
on_scan_clicked(
	GtkButton *button,
	gpointer   user_data
){
	(void)button;
	launch_gtk_window_run_command(user_data, "scan-library");
}

static void
on_random_clicked(
	GtkButton *button,
	gpointer   user_data
){
	(void)button;
	launch_gtk_window_run_command(user_data, "random-item");
}

static void
on_add_clicked(
	GtkButton *button,
	gpointer   user_data
){
	(void)button;
	launch_gtk_window_run_command(user_data, "add-item");
}

/* a file dropped on the window: the Add item dialog, started with it */
static gboolean
on_file_dropped(
	GtkDropTarget *target,
	const GValue  *value,
	gdouble        x,
	gdouble        y,
	gpointer       user_data
){
	GFile *file;
	g_autofree gchar *path = NULL;

	(void)target; (void)x; (void)y;
	if (!G_VALUE_HOLDS(value, G_TYPE_FILE))
		return FALSE;
	file = g_value_get_object(value);
	path = file != NULL ? g_file_get_path(file) : NULL;
	if (path == NULL)
		return FALSE;
	launch_gtk_item_editor_present(WINDOW(user_data), NULL, path);
	return TRUE;
}

static void
on_prefs_clicked(
	GtkButton *button,
	gpointer   user_data
){
	(void)button;
	launch_gtk_window_run_command(user_data, "preferences");
}

static void
on_saves_clicked(
	GtkButton *button,
	gpointer   user_data
){
	(void)button;
	launch_gtk_window_run_command(user_data, "save-backups");
}

static void
on_sidebar_toggle(
	GtkButton *button,
	gpointer   user_data
){
	(void)button;
	launch_gtk_window_run_command(user_data, "toggle-sidebar");
}

/* Ctrl+scroll resizes the covers */
static gboolean
on_scroll(
	GtkEventControllerScroll *controller,
	gdouble                   dx,
	gdouble                   dy,
	gpointer                  user_data
){
	(void)dx;
	if (!(gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(controller)) & GDK_CONTROL_MASK))
		return FALSE;
	launch_gtk_window_run_command(user_data, dy < 0 ? "zoom-in" : "zoom-out");
	return TRUE;
}

static GtkWidget *
build_minibuffer(
	LaunchGtkWindow *self
){
	GtkWidget *outer;
	GtkWidget *line;
	GtkWidget *cursor;

	outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
	gtk_widget_set_valign(outer, GTK_ALIGN_END);

	/* which-key */
	self->whichkey_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_widget_add_css_class(self->whichkey_box, "launch-minibuffer");
	self->whichkey_title = GTK_LABEL(gtk_label_new(NULL));
	gtk_widget_add_css_class(GTK_WIDGET(self->whichkey_title), "launch-mb-prompt");
	gtk_label_set_xalign(self->whichkey_title, 0.0f);
	self->whichkey_grid = GTK_GRID(gtk_grid_new());
	gtk_grid_set_row_spacing(self->whichkey_grid, 2);
	gtk_box_append(GTK_BOX(self->whichkey_box), GTK_WIDGET(self->whichkey_title));
	gtk_box_append(GTK_BOX(self->whichkey_box), GTK_WIDGET(self->whichkey_grid));
	gtk_widget_set_visible(self->whichkey_box, FALSE);

	/* the prompt */
	self->minibuffer_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
	gtk_widget_add_css_class(self->minibuffer_box, "launch-minibuffer");
	self->mb_rows = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 0));
	line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	self->mb_count = GTK_LABEL(gtk_label_new(NULL));
	gtk_widget_add_css_class(GTK_WIDGET(self->mb_count), "launch-mb-count");
	self->mb_prompt = GTK_LABEL(gtk_label_new(NULL));
	gtk_widget_add_css_class(GTK_WIDGET(self->mb_prompt), "launch-mb-prompt");
	self->mb_input = GTK_LABEL(gtk_label_new(NULL));
	gtk_widget_add_css_class(GTK_WIDGET(self->mb_input), "launch-mb-input");
	cursor = gtk_label_new(" ");
	gtk_widget_add_css_class(cursor, "launch-mb-cursor");
	gtk_box_append(GTK_BOX(line), GTK_WIDGET(self->mb_count));
	gtk_box_append(GTK_BOX(line), GTK_WIDGET(self->mb_prompt));
	gtk_box_append(GTK_BOX(line), GTK_WIDGET(self->mb_input));
	gtk_box_append(GTK_BOX(line), cursor);
	gtk_box_append(GTK_BOX(self->minibuffer_box), line);
	gtk_box_append(GTK_BOX(self->minibuffer_box), GTK_WIDGET(self->mb_rows));
	gtk_widget_set_visible(self->minibuffer_box, FALSE);

	/* the echo area */
	self->echo = GTK_LABEL(gtk_label_new(NULL));
	gtk_widget_add_css_class(GTK_WIDGET(self->echo), "launch-minibuffer");
	gtk_label_set_xalign(self->echo, 0.0f);
	gtk_widget_set_visible(GTK_WIDGET(self->echo), FALSE);

	gtk_box_append(GTK_BOX(outer), self->whichkey_box);
	gtk_box_append(GTK_BOX(outer), self->minibuffer_box);
	gtk_box_append(GTK_BOX(outer), GTK_WIDGET(self->echo));
	return outer;
}

static GtkWidget *
build_sidebar(
	LaunchGtkWindow *self
){
	GtkWidget *box;
	GtkWidget *brand;
	GtkWidget *scroller;

	box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_add_css_class(box, "launch-sidebar");
	brand = gtk_label_new(NULL);
	gtk_label_set_markup(GTK_LABEL(brand), "<span>libre</span><span weight=\"900\">launch</span>");
	gtk_widget_add_css_class(brand, "launch-brand");
	gtk_label_set_xalign(GTK_LABEL(brand), 0.0f);
	self->sidebar = GTK_LIST_BOX(gtk_list_box_new());
	gtk_widget_add_css_class(GTK_WIDGET(self->sidebar), "navigation-sidebar");
	g_signal_connect(self->sidebar, "row-activated", G_CALLBACK(on_sidebar_activated), self);
	scroller = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), GTK_WIDGET(self->sidebar));
	gtk_widget_set_vexpand(scroller, TRUE);
	gtk_box_append(GTK_BOX(box), brand);
	gtk_box_append(GTK_BOX(box), scroller);
	return box;
}

static GtkWidget *
build_library_page(
	LaunchGtkWindow *self
){
	GtkListItemFactory *card_factory;
	GtkListItemFactory *row_factory;
	GtkFilterListModel *filtered;
	GtkSortListModel *sorted;
	GtkWidget *toolbar;
	GtkWidget *header;
	GtkWidget *content;
	GtkWidget *grid_scroller;
	GtkWidget *list_scroller;
	GtkWidget *empty;
	GtkWidget *headings;
	GtkWidget *prefs;
	GtkWidget *scan;
	GtkWidget *sidebar_button;
	GtkEventController *scroll;

	/* the model chain: library -> filter -> sort -> selection */
	self->filter = gtk_custom_filter_new(filter_item, self, NULL);
	self->sorter = gtk_custom_sorter_new(sort_items, self, NULL);
	filtered = gtk_filter_list_model_new(G_LIST_MODEL(g_object_ref(self->library)), GTK_FILTER(g_object_ref(self->filter)));
	sorted = gtk_sort_list_model_new(G_LIST_MODEL(filtered), GTK_SORTER(g_object_ref(self->sorter)));
	self->selection = gtk_single_selection_new(G_LIST_MODEL(sorted));
	gtk_single_selection_set_autoselect(self->selection, TRUE);
	g_signal_connect(self->selection, "selection-changed", G_CALLBACK(on_selection_changed), self);

	/* grid and list over the same selection */
	card_factory = gtk_signal_list_item_factory_new();
	g_signal_connect(card_factory, "setup", G_CALLBACK(card_setup), self);
	g_signal_connect(card_factory, "bind", G_CALLBACK(card_bind), self);
	self->grid = GTK_GRID_VIEW(gtk_grid_view_new(GTK_SELECTION_MODEL(g_object_ref(self->selection)), card_factory));
	gtk_grid_view_set_max_columns(self->grid, 30);
	gtk_widget_add_css_class(GTK_WIDGET(self->grid), "launch-grid");
	g_signal_connect(self->grid, "activate", G_CALLBACK(on_activate), self);
	grid_scroller = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(grid_scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(grid_scroller), GTK_WIDGET(self->grid));

	row_factory = gtk_signal_list_item_factory_new();
	g_signal_connect(row_factory, "setup", G_CALLBACK(row_setup), self);
	g_signal_connect(row_factory, "bind", G_CALLBACK(row_bind), self);
	self->list = GTK_LIST_VIEW(gtk_list_view_new(GTK_SELECTION_MODEL(g_object_ref(self->selection)), row_factory));
	gtk_widget_add_css_class(GTK_WIDGET(self->list), "launch-list");
	g_signal_connect(self->list, "activate", G_CALLBACK(on_activate), self);
	list_scroller = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(list_scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(list_scroller), GTK_WIDGET(self->list));

	empty = adw_status_page_new();
	adw_status_page_set_icon_name(ADW_STATUS_PAGE(empty), "applications-games-symbolic");
	adw_status_page_set_title(ADW_STATUS_PAGE(empty), "Nothing here");
	adw_status_page_set_description(ADW_STATUS_PAGE(empty),
	                                "Scan your providers, add a program with `librelaunch add`, or change the search.");

	self->views = GTK_STACK(gtk_stack_new());
	gtk_stack_set_transition_type(self->views, GTK_STACK_TRANSITION_TYPE_CROSSFADE);
	gtk_stack_add_named(self->views, grid_scroller, "grid");
	gtk_stack_add_named(self->views, list_scroller, "list");
	gtk_stack_add_named(self->views, empty, "empty");
	gtk_widget_set_vexpand(GTK_WIDGET(self->views), TRUE);
	scroll = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL);
	g_signal_connect(scroll, "scroll", G_CALLBACK(on_scroll), self);
	gtk_widget_add_controller(GTK_WIDGET(self->views), scroll);
	{
		/* drop a program, file or image on the library to add it */
		GtkDropTarget *drop = gtk_drop_target_new(G_TYPE_FILE, GDK_ACTION_COPY);

		g_signal_connect(drop, "drop", G_CALLBACK(on_file_dropped), self);
		gtk_widget_add_controller(GTK_WIDGET(self->views), GTK_EVENT_CONTROLLER(drop));
	}

	/* header: sidebar toggle, search, view/scan/preferences */
	header = adw_header_bar_new();
	sidebar_button = gtk_button_new_from_icon_name("sidebar-show-symbolic");
	gtk_widget_set_tooltip_text(sidebar_button, "Sidebar");
	g_signal_connect(sidebar_button, "clicked", G_CALLBACK(on_sidebar_toggle), self);
	adw_header_bar_pack_start(ADW_HEADER_BAR(header), sidebar_button);
	{
		GtkWidget *add = gtk_button_new_from_icon_name("list-add-symbolic");

		gtk_widget_set_tooltip_text(add, "Add an item (a program, script, game or link)");
		g_signal_connect(add, "clicked", G_CALLBACK(on_add_clicked), self);
		adw_header_bar_pack_start(ADW_HEADER_BAR(header), add);
	}
	{
		GtkWidget *random = gtk_button_new_from_icon_name("media-playlist-shuffle-symbolic");

		gtk_widget_set_tooltip_text(random, "Surprise me: pick something to play from this view");
		g_signal_connect(random, "clicked", G_CALLBACK(on_random_clicked), self);
		adw_header_bar_pack_start(ADW_HEADER_BAR(header), random);
	}
	self->search = GTK_SEARCH_ENTRY(gtk_search_entry_new());
	gtk_search_entry_set_placeholder_text(self->search, "Search, or | filter LQL…");
	gtk_widget_add_css_class(GTK_WIDGET(self->search), "launch-search");
	g_signal_connect(self->search, "search-changed", G_CALLBACK(on_search_changed), self);
	g_signal_connect(self->search, "activate", G_CALLBACK(on_search_activate), self);
	adw_header_bar_set_title_widget(ADW_HEADER_BAR(header), GTK_WIDGET(self->search));
	prefs = gtk_button_new_from_icon_name("emblem-system-symbolic");
	gtk_widget_set_tooltip_text(prefs, "Preferences");
	g_signal_connect(prefs, "clicked", G_CALLBACK(on_prefs_clicked), self);
	scan = gtk_button_new_from_icon_name("view-refresh-symbolic");
	gtk_widget_set_tooltip_text(scan, "Scan for new items");
	g_signal_connect(scan, "clicked", G_CALLBACK(on_scan_clicked), self);
	self->view_button = GTK_BUTTON(gtk_button_new_from_icon_name("view-list-symbolic"));
	g_signal_connect(self->view_button, "clicked", G_CALLBACK(on_view_clicked), self);
	adw_header_bar_pack_end(ADW_HEADER_BAR(header), prefs);
	{
		GtkWidget *saves = gtk_button_new_from_icon_name("document-save-symbolic");

		gtk_widget_set_tooltip_text(saves, "Save games");
		g_signal_connect(saves, "clicked", G_CALLBACK(on_saves_clicked), self);
		adw_header_bar_pack_end(ADW_HEADER_BAR(header), saves);
	}
	adw_header_bar_pack_end(ADW_HEADER_BAR(header), scan);
	adw_header_bar_pack_end(ADW_HEADER_BAR(header), GTK_WIDGET(self->view_button));

	headings = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	self->heading = GTK_LABEL(gtk_label_new("Library"));
	gtk_widget_add_css_class(GTK_WIDGET(self->heading), "launch-heading");
	gtk_label_set_xalign(self->heading, 0.0f);
	self->subheading = GTK_LABEL(gtk_label_new(NULL));
	gtk_widget_add_css_class(GTK_WIDGET(self->subheading), "launch-subheading");
	gtk_label_set_xalign(self->subheading, 0.0f);
	gtk_box_append(GTK_BOX(headings), GTK_WIDGET(self->heading));
	gtk_box_append(GTK_BOX(headings), GTK_WIDGET(self->subheading));

	/* jump back in: a row of what you played last, above All items */
	{
		GtkWidget *label = gtk_label_new("JUMP BACK IN");
		GtkWidget *scroller = gtk_scrolled_window_new();

		gtk_widget_add_css_class(label, "launch-section-title");
		gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
		self->jump_tiles = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
		gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
		gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), self->jump_tiles);
		/* the row never asks for its tiles' width: the window may be narrow */
		gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(scroller), FALSE);
		gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroller), TRUE);
		self->jump_back = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
		gtk_widget_add_css_class(self->jump_back, "launch-jump-back");
		gtk_box_append(GTK_BOX(self->jump_back), label);
		gtk_box_append(GTK_BOX(self->jump_back), scroller);
		gtk_widget_set_visible(self->jump_back, FALSE);
	}

	content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_box_append(GTK_BOX(content), headings);
	gtk_box_append(GTK_BOX(content), self->jump_back);
	gtk_box_append(GTK_BOX(content), GTK_WIDGET(self->views));

	toolbar = adw_toolbar_view_new();
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), header);
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), content);
	return toolbar;
}

static void
launch_gtk_window_dispose(
	GObject *object
){
	LaunchGtkWindow *self;

	self = LAUNCH_GTK_WINDOW(object);
	g_clear_handle_id(&self->session_timer, g_source_remove);
	g_clear_handle_id(&self->echo_timeout, g_source_remove);
	g_clear_handle_id(&self->library_idle, g_source_remove);
	g_clear_handle_id(&self->health_timer, g_source_remove);
	g_clear_pointer(&self->collapsed_servers, g_hash_table_unref);
	if (self->library != NULL)
		g_signal_handlers_disconnect_by_data(self->library, self);
	if (self->service != NULL)
		g_signal_handlers_disconnect_by_data(self->service, self);
	if (self->config != NULL)
		g_signal_handlers_disconnect_by_data(self->config, self);
	if (self->minibuffer != NULL)
		g_signal_handlers_disconnect_by_data(self->minibuffer, self);
	g_clear_object(&self->selection);
	g_clear_object(&self->filter);
	g_clear_object(&self->sorter);
	g_clear_object(&self->commands);
	g_clear_object(&self->keymap);
	g_clear_object(&self->minibuffer);
	if (self->app != NULL && launch_app_get_media(self->app) != NULL)
		g_signal_handlers_disconnect_by_data(launch_app_get_media(self->app), self);
	g_clear_object(&self->app);
	g_clear_pointer(&self->view_ids, g_hash_table_unref);
	g_clear_pointer(&self->search_ids, g_hash_table_unref);
	if (self->media_cancellable != NULL)
		g_cancellable_cancel(self->media_cancellable);
	g_clear_object(&self->media_cancellable);
	g_clear_pointer(&self->continue_order, g_hash_table_unref);
	g_clear_pointer(&self->continue_entries, g_hash_table_unref);
	if (self->gamepad != NULL)
	{
		g_signal_handlers_disconnect_by_data(self->gamepad, self);
		launch_gamepad_stop(self->gamepad);
		g_clear_object(&self->gamepad);
	}
	G_OBJECT_CLASS(launch_gtk_window_parent_class)->dispose(object);
}

static void
launch_gtk_window_finalize(
	GObject *object
){
	LaunchGtkWindow *self;

	self = LAUNCH_GTK_WINDOW(object);
	g_free(self->view_arg);
	g_free(self->view_title);
	g_free(self->jump_ids);
	g_free(self->search_error);
	G_OBJECT_CLASS(launch_gtk_window_parent_class)->finalize(object);
}

static void
launch_gtk_window_class_init(
	LaunchGtkWindowClass *klass
){
	G_OBJECT_CLASS(klass)->dispose = launch_gtk_window_dispose;
	G_OBJECT_CLASS(klass)->finalize = launch_gtk_window_finalize;
}

static void
launch_gtk_window_init(
	LaunchGtkWindow *self
){
	self->view = VIEW_LIBRARY;
	self->view_title = g_strdup("Library");
	self->collapsed_servers = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
}

LaunchGtkWindow *
launch_gtk_window_new(
	AdwApplication *application,
	LaunchApp      *app
){
	LaunchGtkWindow *self;
	AdwNavigationPage *root;
	GtkWidget *overlay;
	GtkWidget *outer;
	GtkWidget *sessions;
	GtkEventController *keys;
	gint profile;
	guint i;

	self = g_object_new(LAUNCH_TYPE_GTK_WINDOW, "application", application, "title", "librelaunch",
	                    "default-width", 1440, "default-height", 900, NULL);
	self->app = g_object_ref(app);
	self->config = launch_app_get_config(app);
	self->library = launch_app_get_library(app);
	self->service = launch_app_get_service(app);
	self->card_size = effective_card_size(self);

	/* keys, commands, minibuffer */
	profile = LAUNCH_KEYMAP_DOOM;
	launch_enum_from_nick(LAUNCH_TYPE_KEYMAP_PROFILE, self->config->keys.profile, &profile);
	self->keymap = launch_keymap_new(profile);
	for (i = 0; self->config->keys.bindings[i] != NULL; i++)
	{
		g_autoptr(GError) error = NULL;

		if (!launch_keymap_bind_from_string(self->keymap, self->config->keys.bindings[i], &error))
			g_warning("%s", error->message);
	}
	self->commands = launch_commands_new();
	register_commands(self);
	self->minibuffer = launch_minibuffer_new();
	g_signal_connect(self->minibuffer, "changed", G_CALLBACK(on_minibuffer_changed), self);
	g_signal_connect(self->minibuffer, "accepted", G_CALLBACK(on_minibuffer_accepted), self);

	/* layout */
	self->nav = ADW_NAVIGATION_VIEW(adw_navigation_view_new());
	root = adw_navigation_page_new(build_library_page(self), "Library");
	adw_navigation_page_set_tag(root, "library");
	adw_navigation_view_add(self->nav, root);

	self->split = ADW_OVERLAY_SPLIT_VIEW(adw_overlay_split_view_new());
	adw_overlay_split_view_set_sidebar(self->split, build_sidebar(self));
	adw_overlay_split_view_set_content(self->split, GTK_WIDGET(self->nav));
	adw_overlay_split_view_set_sidebar_width_fraction(self->split, 0.18);
	gtk_widget_set_vexpand(GTK_WIDGET(self->split), TRUE);

	self->sessions_box = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8));
	sessions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	gtk_widget_add_css_class(sessions, "launch-sessions");
	gtk_box_append(GTK_BOX(sessions), gtk_label_new("Running"));
	gtk_box_append(GTK_BOX(sessions), GTK_WIDGET(self->sessions_box));
	self->sessions_revealer = GTK_REVEALER(gtk_revealer_new());
	gtk_revealer_set_transition_type(self->sessions_revealer, GTK_REVEALER_TRANSITION_TYPE_SLIDE_UP);
	gtk_revealer_set_child(self->sessions_revealer, bar_without_width_floor(sessions));

	/* couch mode's button legend */
	self->legend_box = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 28));
	gtk_widget_set_halign(GTK_WIDGET(self->legend_box), GTK_ALIGN_CENTER);
	gtk_widget_add_css_class(GTK_WIDGET(self->legend_box), "launch-legend");
	self->legend_revealer = GTK_REVEALER(gtk_revealer_new());
	gtk_revealer_set_transition_type(self->legend_revealer, GTK_REVEALER_TRANSITION_TYPE_SLIDE_UP);
	gtk_revealer_set_child(self->legend_revealer, bar_without_width_floor(GTK_WIDGET(self->legend_box)));

	outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_box_append(GTK_BOX(outer), GTK_WIDGET(self->split));
	gtk_box_append(GTK_BOX(outer), GTK_WIDGET(self->sessions_revealer));
	gtk_box_append(GTK_BOX(outer), GTK_WIDGET(self->legend_revealer));
	overlay = gtk_overlay_new();
	gtk_overlay_set_child(GTK_OVERLAY(overlay), outer);
	gtk_overlay_add_overlay(GTK_OVERLAY(overlay), build_minibuffer(self));
	self->toasts = ADW_TOAST_OVERLAY(adw_toast_overlay_new());
	adw_toast_overlay_set_child(self->toasts, overlay);
	adw_application_window_set_content(ADW_APPLICATION_WINDOW(self), GTK_WIDGET(self->toasts));

	/* keys first, before any widget sees them */
	keys = gtk_event_controller_key_new();
	gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
	g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key_pressed), self);
	gtk_widget_add_controller(GTK_WIDGET(self), keys);

	/* follow the library, the sessions and the configuration */
	g_signal_connect(self->library, "item-added", G_CALLBACK(on_item_signal), self);
	g_signal_connect(self->library, "item-changed", G_CALLBACK(on_item_signal), self);
	g_signal_connect(self->library, "item-removed", G_CALLBACK(on_item_signal), self);
	g_signal_connect(self->library, "collections-changed", G_CALLBACK(on_collections_changed), self);
	g_signal_connect(self->service, "session-started", G_CALLBACK(on_session_event), self);
	g_signal_connect(self->service, "session-ended", G_CALLBACK(on_session_event), self);
	g_signal_connect(self->config, "changed", G_CALLBACK(on_config_changed), self);
	self->media_cancellable = g_cancellable_new();
	g_signal_connect_swapped(launch_app_get_media(self->app), "servers-changed", G_CALLBACK(refresh_sidebar), self);
	g_signal_connect(launch_app_get_media(self->app), "libraries-changed", G_CALLBACK(on_libraries_changed), self);
	g_signal_connect(launch_app_get_media(self->app), "continue-changed", G_CALLBACK(on_continue_changed), self);
	self->session_timer = g_timeout_add_seconds(1, on_session_tick, self);
	/* the health count, once the window is up */
	schedule_health_check(self);
	/* an empty library's first start: the welcome screen (ui.welcome) */
	if (self->config->ui.welcome && g_list_model_get_n_items(G_LIST_MODEL(self->library)) == 0 &&
	    g_getenv("LAUNCH_SCREENSHOT") == NULL)
		g_idle_add_full(G_PRIORITY_LOW, on_welcome_idle, g_object_ref(self), g_object_unref);

	refresh_sidebar(self);
	refresh_sessions(self);
	apply_gamepad_config(self);
	if (self->config->gamepad.couch_mode)
		set_couch_mode(self, TRUE);
	refilter(self);
	if (n_visible(self) > 0)
		select_position(self, 0);
	return self;
}

/**
 * launch_gtk_window_set_search:
 * @self: the window
 * @text: the search text ("| ..." for an LQL query)
 */
void
launch_gtk_window_set_search(
	LaunchGtkWindow *self,
	const gchar     *text
){
	g_return_if_fail(LAUNCH_IS_GTK_WINDOW(self));
	gtk_editable_set_text(GTK_EDITABLE(self->search), text);
}

/*
 * launch_gtk_window_get_item_menu:
 *
 * The labels of the item menu when it is open, one per line, else %NULL
 * (for screenshot checks: a popover is a surface of its own, which a
 * window screenshot does not show).
 */
gchar *
launch_gtk_window_get_item_menu(
	LaunchGtkWindow *self
){
	GString *labels;
	GtkWidget *box;
	GtkWidget *child;

	g_return_val_if_fail(LAUNCH_IS_GTK_WINDOW(self), NULL);
	if (self->item_menu == NULL || !gtk_widget_get_visible(self->item_menu))
		return NULL;
	labels = g_string_new(NULL);
	box = gtk_popover_get_child(GTK_POPOVER(self->item_menu));
	for (child = gtk_widget_get_first_child(box); child != NULL; child = gtk_widget_get_next_sibling(child))
		if (GTK_IS_BUTTON(child))
			g_string_append_printf(labels, "%s\n",
			                       adw_button_content_get_label(ADW_BUTTON_CONTENT(gtk_button_get_child(GTK_BUTTON(child)))));
	return g_string_free(labels, FALSE);
}

/*
 * launch_gtk_window_get_layout:
 *
 * The view on show: "grid", "list" or "empty" (for screenshot checks).
 */
const gchar *
launch_gtk_window_get_layout(
	LaunchGtkWindow *self
){
	g_return_val_if_fail(LAUNCH_IS_GTK_WINDOW(self), NULL);
	return gtk_stack_get_visible_child_name(self->views);
}

LaunchApp *
launch_gtk_window_get_app(
	LaunchGtkWindow *self
){
	g_return_val_if_fail(LAUNCH_IS_GTK_WINDOW(self), NULL);
	return self->app;
}
