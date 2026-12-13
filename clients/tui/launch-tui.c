/* launch-tui.c - the terminal frontend
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * `librelaunch --frontend tui` (or `ui.frontend: tui`): the library in a
 * terminal, with the same keymaps (doom, emacs, vim), named commands,
 * minibuffer and which-key as the GTK window, the mouse (click, double
 * click, wheel), and game controllers.  No curses: the terminal is put in
 * raw mode and drawn with ANSI sequences on the alternate screen, in the
 * theme's colours (24-bit) when the theme defines them.
 *
 *   header       librelaunch · VIEW · N items             search / query
 *   list         ● ★ Title            kind   provider   played   #tags
 *   detail       the selected item: description, default command, stats
 *   which-key    continuations of a pending key sequence
 *   minibuffer   prompt, input and candidates (M-x, find, tag, query, ...)
 *   echo         messages
 *
 * Launches go to a running instance when there is one (it tracks them);
 * otherwise this process tracks them and shows them running.
 *
 * For tests and documentation, with stdin not a terminal and
 * $LAUNCH_TUI_SNAPSHOT set, it reads key bytes from stdin until the end,
 * then writes the last frame as plain text to that file and exits
 * ($LAUNCH_TUI_SIZE=COLSxROWS, default 100x30).
 */

#include <errno.h>
#include <signal.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <glib-unix.h>

#include "clients.h"

/* how long a lone ESC waits for the rest of an escape sequence */
#define ESC_TIMEOUT_MS   (40)
/* how long an echo message stays */
#define ECHO_SECONDS     (4)
/* a double click */
#define DOUBLE_CLICK_US  (400 * 1000)
/* the most minibuffer candidates shown */
#define MB_ROWS          (10)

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
	VIEW_SERVER,       /* view_arg: a media server's id */
	VIEW_MEDIA_LIBRARY /* view_arg: "SERVER-ID:LIBRARY-ID" */
} ViewKind;

/* 24-bit colours from the theme; has_* FALSE falls back to plain ANSI */
typedef struct
{
	gboolean have;
	guint8   r, g, b;
} Colour;

typedef struct
{
	Colour bg;
	Colour fg;
	Colour dim;
	Colour accent;
	Colour accent_fg;
	Colour header;
	Colour success;
	Colour warning;
} Palette;

typedef struct
{
	LaunchApp        *app;
	LaunchConfig     *config;
	LaunchLibrary    *library;
	LaunchService    *service;
	LaunchKeymap     *keymap;
	LaunchCommands   *commands;
	LaunchMinibuffer *minibuffer;
	LaunchGamepad    *gamepad;
	GMainLoop        *loop;

	/* the terminal */
	gint              in_fd;
	guint             input_source;
	gint              out_fd;
	gboolean          interactive;   /* a real terminal (else scripted) */
	struct termios    saved;
	gboolean          raw;
	gint              width;
	gint              height;
	GString          *input;         /* bytes not yet decoded */
	guint             esc_timeout;
	guint             redraw_source;
	Palette           palette;

	/* what is shown */
	GPtrArray        *rows;          /* LaunchItem (ref) */
	guint             selected;
	guint             top;
	ViewKind          view;
	gchar            *view_arg;
	gchar            *view_title;
	GHashTable       *view_ids;
	gchar            *search;        /* the search text, "" for none */
	gboolean          searching;     /* typing into the search line */
	GHashTable       *search_ids;    /* id -> position + 1 of an LQL search */
	gchar            *search_error;
	gboolean          expanded;      /* the detail fills the screen */
	gboolean          bindings;      /* describe-bindings is shown */
	gchar            *echo;
	guint             echo_timeout;
	gint64            last_click;
	guint             last_click_row;

	/* scripted runs */
	GHashTable       *marks;         /* item ids marked for many-at-once commands */
	gchar            *saves_for;     /* the item whose save paths are below */
	GPtrArray        *save_paths;    /* found in the background, or NULL */
	GHashTable       *continue_order; /* item id -> position + 1 in continue watching */
	GHashTable       *continue_entries; /* item id -> LaunchMediaEntry to resume */
	gchar            *media_for;     /* the item whose seasons, episodes or tracks are below */
	GPtrArray        *media_children; /* LaunchMediaEntry, seasons each followed by its episodes */
	GHashTable       *media_seasons; /* season ref -> GPtrArray of episodes, while loading */
	gchar            *media_error;
	guint             media_pending; /* media requests in flight */
	GCancellable     *cancellable;   /* background work that touches this struct */

	gchar            *snapshot;
	gint              status;
} Tui;

static void tui_redraw(Tui *tui);
static void tui_queue_redraw(Tui *tui);
static void tui_refilter(Tui *tui);
static void tui_handle_key(Tui *tui, const gchar *name, gunichar ch);

/* -- the palette ------------------------------------------------------------ */

static gboolean
parse_hex(
	const gchar *text,
	Colour      *out
){
	guint r;
	guint g;
	guint b;

	if (text == NULL || text[0] != '#' || strlen(text) < 7 || sscanf(text + 1, "%2x%2x%2x", &r, &g, &b) != 3)
		return FALSE;
	out->have = TRUE;
	out->r = (guint8)r;
	out->g = (guint8)g;
	out->b = (guint8)b;
	return TRUE;
}

/* the theme's @define-color lines into colours (none for "system") */
static void
load_palette(
	Tui *tui
){
	g_autofree gchar *css = launch_theme_get_css(tui->config->ui.theme, NULL, NULL);
	g_auto(GStrv) lines = NULL;
	guint i;

	memset(&tui->palette, 0, sizeof(tui->palette));
	if (css == NULL)
		return;
	lines = g_strsplit(css, "\n", -1);
	for (i = 0; lines[i] != NULL; i++)
	{
		gchar name[64];
		gchar value[64];

		if (sscanf(lines[i], "@define-color %63s %63[^;];", name, value) != 2)
			continue;
		if (g_strcmp0(name, "window_bg_color") == 0)
			parse_hex(value, &tui->palette.bg);
		else if (g_strcmp0(name, "window_fg_color") == 0)
			parse_hex(value, &tui->palette.fg);
		else if (g_strcmp0(name, "launch_dim_fg_color") == 0)
			parse_hex(value, &tui->palette.dim);
		else if (g_strcmp0(name, "accent_bg_color") == 0)
			parse_hex(value, &tui->palette.accent);
		else if (g_strcmp0(name, "accent_fg_color") == 0)
			parse_hex(value, &tui->palette.accent_fg);
		else if (g_strcmp0(name, "headerbar_bg_color") == 0)
			parse_hex(value, &tui->palette.header);
		else if (g_strcmp0(name, "success_color") == 0)
			parse_hex(value, &tui->palette.success);
		else if (g_strcmp0(name, "warning_color") == 0)
			parse_hex(value, &tui->palette.warning);
	}
}

/* -- drawing helpers ---------------------------------------------------- */

typedef enum
{
	STYLE_NORMAL,
	STYLE_DIM,
	STYLE_HEADER,
	STYLE_SELECTED,
	STYLE_TITLE,
	STYLE_ACCENT,
	STYLE_RUNNING,
	STYLE_STAR
} Style;

/* the escape sequence of a style (nothing in plain-text snapshots) */
static void
style(
	Tui     *tui,
	GString *out,
	Style    which,
	gboolean ansi
){
	const Palette *p = &tui->palette;

	if (!ansi)
		return;
	g_string_append(out, "\033[0m");
	if (p->bg.have)
		g_string_append_printf(out, "\033[48;2;%u;%u;%um", p->bg.r, p->bg.g, p->bg.b);
	if (p->fg.have)
		g_string_append_printf(out, "\033[38;2;%u;%u;%um", p->fg.r, p->fg.g, p->fg.b);
	switch (which)
	{
	case STYLE_DIM:
		if (p->dim.have)
			g_string_append_printf(out, "\033[38;2;%u;%u;%um", p->dim.r, p->dim.g, p->dim.b);
		else
			g_string_append(out, "\033[2m");
		break;
	case STYLE_HEADER:
		if (p->header.have)
			g_string_append_printf(out, "\033[48;2;%u;%u;%um", p->header.r, p->header.g, p->header.b);
		g_string_append(out, "\033[1m");
		break;
	case STYLE_SELECTED:
		if (p->accent.have)
		{
			g_string_append_printf(out, "\033[48;2;%u;%u;%um", p->accent.r, p->accent.g, p->accent.b);
			if (p->accent_fg.have)
				g_string_append_printf(out, "\033[38;2;%u;%u;%um", p->accent_fg.r, p->accent_fg.g,
				                       p->accent_fg.b);
		}
		else
			g_string_append(out, "\033[7m");
		g_string_append(out, "\033[1m");
		break;
	case STYLE_TITLE:
		g_string_append(out, "\033[1m");
		break;
	case STYLE_ACCENT:
		if (p->accent.have)
			g_string_append_printf(out, "\033[38;2;%u;%u;%um", p->accent.r, p->accent.g, p->accent.b);
		else
			g_string_append(out, "\033[36m");
		g_string_append(out, "\033[1m");
		break;
	case STYLE_RUNNING:
		if (p->success.have)
			g_string_append_printf(out, "\033[38;2;%u;%u;%um", p->success.r, p->success.g, p->success.b);
		else
			g_string_append(out, "\033[32m");
		break;
	case STYLE_STAR:
		if (p->warning.have)
			g_string_append_printf(out, "\033[38;2;%u;%u;%um", p->warning.r, p->warning.g, p->warning.b);
		else
			g_string_append(out, "\033[33m");
		break;
	case STYLE_NORMAL:
	default:
		break;
	}
}

/* appends @text cut or padded to exactly @width columns (one per character) */
static void
fit(
	GString     *out,
	const gchar *text,
	gint         width
){
	const gchar *p;
	gint used = 0;

	if (width <= 0)
		return;
	text = text != NULL ? text : "";
	for (p = text; *p != '\0' && used < width; p = g_utf8_next_char(p))
	{
		gunichar c = g_utf8_get_char(p);

		/* a control character would move the cursor */
		if (c < 0x20 || c == 0x7f)
			c = ' ';
		if (used == width - 1 && *g_utf8_next_char(p) != '\0')
		{
			g_string_append(out, "…");
			used++;
			break;
		}
		g_string_append_unichar(out, c);
		used++;
	}
	for (; used < width; used++)
		g_string_append_c(out, ' ');
}

/* "12h 30m", "45m", "" */
static gchar *
duration_text(
	gint64 seconds
){
	if (seconds <= 0)
		return g_strdup("");
	if (seconds >= 3600)
		return g_strdup_printf("%" G_GINT64_FORMAT "h %02" G_GINT64_FORMAT "m", seconds / 3600, (seconds % 3600) / 60);
	return g_strdup_printf("%" G_GINT64_FORMAT "m", MAX(1, seconds / 60));
}

/* a command line with $HOME written as ~ */
static gchar *
abbreviate_home(
	const gchar *text
){
	const gchar *home = g_get_home_dir();
	g_auto(GStrv) parts = NULL;

	if (home == NULL || *home == '\0' || g_strcmp0(home, "/") == 0)
		return g_strdup(text);
	parts = g_strsplit(text, home, -1);
	return g_strjoinv("~", parts);
}

/* -- the rows ------------------------------------------------------------- */

static gboolean
item_running(
	Tui        *tui,
	LaunchItem *item
){
	return launch_service_find_session(tui->service, launch_item_get_id(item)) != NULL;
}

/* whether the view and the search show @item */
static gboolean
item_visible(
	Tui        *tui,
	LaunchItem *item
){
	g_autofree gchar *tags = NULL;
	g_autofree gchar *haystack = NULL;

	if (launch_item_get_hidden(item) && !tui->config->ui.show_hidden)
		return FALSE;
	switch (tui->view)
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
		if (!item_running(tui, item))
			return FALSE;
		break;
	case VIEW_TAG:
		if (!launch_item_has_tag(item, tui->view_arg))
			return FALSE;
		break;
	case VIEW_PROVIDER:
		if (g_strcmp0(launch_item_get_provider(item), tui->view_arg) != 0)
			return FALSE;
		break;
	case VIEW_COLLECTION:
	case VIEW_QUERY:
		if (tui->view_ids == NULL || !g_hash_table_contains(tui->view_ids, launch_item_get_id(item)))
			return FALSE;
		break;
	case VIEW_CONTINUE:
		if (tui->continue_order == NULL || !g_hash_table_contains(tui->continue_order, launch_item_get_id(item)))
			return FALSE;
		break;
	case VIEW_SERVER:
	case VIEW_MEDIA_LIBRARY:
	{
		/* a media server's items, or one of its libraries' */
		LaunchMediaManager *media = launch_app_get_media(tui->app);
		const gchar *colon = tui->view == VIEW_MEDIA_LIBRARY ? strchr(tui->view_arg, ':') : NULL;
		g_autofree gchar *server_id = colon != NULL ? g_strndup(tui->view_arg, (gsize)(colon - tui->view_arg))
		                                            : g_strdup(tui->view_arg);
		g_autofree gchar *prefix = g_strdup_printf("%s:", server_id);

		if (!launch_media_manager_owns_item(media, item) ||
		    !g_str_has_prefix(launch_item_get_provider_ref(item), prefix))
			return FALSE;
		if (colon != NULL)
		{
			g_autofree gchar *library = launch_media_manager_get_item_library(media, item);

			if (g_strcmp0(library, colon + 1) != 0)
				return FALSE;
		}
		break;
	}
	case VIEW_LIBRARY:
		/* All items: what the all_items rules and library switches allow */
		if (!launch_app_item_in_all_items(tui->app, item))
			return FALSE;
		break;
	default:
		break;
	}
	if (*tui->search == '\0')
		return TRUE;
	if (*tui->search == '|')
		return tui->search_ids == NULL || g_hash_table_contains(tui->search_ids, launch_item_get_id(item));
	tags = g_strjoinv(" ", (gchar **)launch_item_get_tags(item));
	haystack = g_strdup_printf("%s %s %s %s", launch_item_get_title(item), tags, launch_item_get_provider(item),
	                           launch_enum_to_nick(LAUNCH_TYPE_ITEM_KIND, launch_item_get_kind(item)));
	return launch_fuzzy_match(tui->search, haystack);
}

static gint
compare_rows(
	gconstpointer a,
	gconstpointer b,
	gpointer      user_data
){
	Tui *tui = user_data;
	LaunchItem *x = *(LaunchItem **)a;
	LaunchItem *y = *(LaunchItem **)b;
	const gchar *sort;

	if (tui->search_ids != NULL)
	{
		guint px = GPOINTER_TO_UINT(g_hash_table_lookup(tui->search_ids, launch_item_get_id(x)));
		guint py = GPOINTER_TO_UINT(g_hash_table_lookup(tui->search_ids, launch_item_get_id(y)));

		if (px != py)
			return px < py ? -1 : 1;
	}
	/* continue watching keeps the servers' order: most recent first */
	if (tui->view == VIEW_CONTINUE && tui->continue_order != NULL)
	{
		guint px = GPOINTER_TO_UINT(g_hash_table_lookup(tui->continue_order, launch_item_get_id(x)));
		guint py = GPOINTER_TO_UINT(g_hash_table_lookup(tui->continue_order, launch_item_get_id(y)));

		if (px != py)
			return px < py ? -1 : 1;
	}
	sort = tui->view == VIEW_RECENT ? "last-played" : tui->config->ui.sort;
	if (g_strcmp0(sort, "last-played") == 0 && launch_item_get_last_played(x) != launch_item_get_last_played(y))
		return launch_item_get_last_played(x) > launch_item_get_last_played(y) ? -1 : 1;
	if (g_strcmp0(sort, "added") == 0 && launch_item_get_added(x) != launch_item_get_added(y))
		return launch_item_get_added(x) > launch_item_get_added(y) ? -1 : 1;
	if (g_strcmp0(sort, "playtime") == 0 && launch_item_get_playtime(x) != launch_item_get_playtime(y))
		return launch_item_get_playtime(x) > launch_item_get_playtime(y) ? -1 : 1;
	if (g_strcmp0(sort, "rating") == 0 && launch_item_get_rating(x) != launch_item_get_rating(y))
		return launch_item_get_rating(x) > launch_item_get_rating(y) ? -1 : 1;
	return g_utf8_collate(launch_item_get_sort_title(x), launch_item_get_sort_title(y));
}

/* rebuilds the visible rows, keeping the selected item when it stays */
static void
tui_refilter(
	Tui *tui
){
	g_autoptr(LaunchItem) keep = NULL;
	GListModel *model = G_LIST_MODEL(tui->library);
	guint i;

	if (tui->selected < tui->rows->len)
		keep = g_object_ref(g_ptr_array_index(tui->rows, tui->selected));
	g_ptr_array_set_size(tui->rows, 0);
	for (i = 0; i < g_list_model_get_n_items(model); i++)
	{
		g_autoptr(LaunchItem) item = g_list_model_get_item(model, i);

		if (item_visible(tui, item))
			g_ptr_array_add(tui->rows, g_object_ref(item));
	}
	g_ptr_array_sort_with_data(tui->rows, compare_rows, tui);
	tui->selected = 0;
	for (i = 0; keep != NULL && i < tui->rows->len; i++)
	{
		if (g_ptr_array_index(tui->rows, i) == keep)
		{
			tui->selected = i;
			break;
		}
	}
	tui_queue_redraw(tui);
}

static LaunchItem *
selected_item(
	Tui *tui
){
	return tui->selected < tui->rows->len ? g_ptr_array_index(tui->rows, tui->selected) : NULL;
}

static void
echo(
	Tui         *tui,
	const gchar *text
);

static void load_continue(Tui *tui);

static void
set_view(
	Tui         *tui,
	ViewKind     view,
	const gchar *arg,
	const gchar *title
){
	g_autoptr(GError) error = NULL;

	tui->view = view;
	g_free(tui->view_arg);
	tui->view_arg = g_strdup(arg);
	g_free(tui->view_title);
	tui->view_title = g_strdup(title);
	g_clear_pointer(&tui->view_ids, g_hash_table_unref);
	if (view == VIEW_COLLECTION || view == VIEW_QUERY)
	{
		g_autoptr(GListModel) items = view == VIEW_COLLECTION
		                              ? launch_library_list_collection_items(tui->library, arg, &error)
		                              : launch_query_items(tui->library, arg, &error);
		guint i;

		tui->view_ids = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
		for (i = 0; items != NULL && i < g_list_model_get_n_items(items); i++)
		{
			g_autoptr(LaunchItem) item = g_list_model_get_item(items, i);

			g_hash_table_add(tui->view_ids, g_strdup(launch_item_get_id(item)));
		}
		if (error != NULL)
			echo(tui, error->message);
	}
	if (view == VIEW_CONTINUE)
		load_continue(tui);
	tui->expanded = FALSE;
	tui->selected = 0;
	tui->top = 0;
	tui_refilter(tui);
}

/* the search text; a leading '|' runs an LQL query */
static void
set_search(
	Tui         *tui,
	const gchar *text
){
	g_free(tui->search);
	tui->search = g_strdup(text);
	g_clear_pointer(&tui->search_error, g_free);
	if (*text == '|')
	{
		g_autoptr(GError) error = NULL;
		g_autoptr(GListModel) items = NULL;
		g_autofree gchar *rest = g_strstrip(g_strdup(text + 1));
		g_autofree gchar *query = *rest != '\0' ? g_strdup_printf("items | %s", rest) : g_strdup("items");
		guint i;

		items = launch_query_items(tui->library, query, &error);
		if (items == NULL)
			tui->search_error = g_strdup(error->message);
		else
		{
			g_clear_pointer(&tui->search_ids, g_hash_table_unref);
			tui->search_ids = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
			for (i = 0; i < g_list_model_get_n_items(items); i++)
			{
				g_autoptr(LaunchItem) item = g_list_model_get_item(items, i);

				g_hash_table_insert(tui->search_ids, g_strdup(launch_item_get_id(item)), GUINT_TO_POINTER(i + 1));
			}
		}
	}
	else
		g_clear_pointer(&tui->search_ids, g_hash_table_unref);
	tui_refilter(tui);
	/* a new search starts at its first match */
	tui->selected = 0;
	tui->top = 0;
}

/* -- messages ------------------------------------------------------------ */

static gboolean
on_echo_timeout(
	gpointer user_data
){
	Tui *tui = user_data;

	tui->echo_timeout = 0;
	g_clear_pointer(&tui->echo, g_free);
	tui_queue_redraw(tui);
	return G_SOURCE_REMOVE;
}

static void
echo(
	Tui         *tui,
	const gchar *text
){
	g_free(tui->echo);
	tui->echo = g_strdup(text);
	g_clear_handle_id(&tui->echo_timeout, g_source_remove);
	if (tui->interactive)
		tui->echo_timeout = g_timeout_add_seconds(ECHO_SECONDS, on_echo_timeout, tui);
	tui_queue_redraw(tui);
}

/* -- drawing ------------------------------------------------------------ */

/* one line: a style and text cut to the width */
static void
line(
	Tui         *tui,
	GString     *out,
	Style        which,
	const gchar *text,
	gboolean     ansi
){
	style(tui, out, which, ansi);
	fit(out, text, tui->width);
	g_string_append(out, ansi ? "\033[0m\r\n" : "\n");
}

/* the item row: markers, title, kind, provider, playtime, tags */
static void
item_line(
	Tui        *tui,
	GString    *out,
	LaunchItem *item,
	gboolean    is_selected,
	gboolean    ansi
){
	g_autofree gchar *played = duration_text(launch_item_get_playtime(item));
	g_autofree gchar *tags = NULL;
	GString *tagline = g_string_new(NULL);
	const gchar * const *t = launch_item_get_tags(item);
	gint title_width;
	Style base = is_selected ? STYLE_SELECTED : STYLE_NORMAL;
	guint i;

	for (i = 0; t != NULL && t[i] != NULL; i++)
		g_string_append_printf(tagline, "%s#%s", i > 0 ? " " : "", t[i]);
	tags = g_string_free(tagline, FALSE);
	title_width = MAX(12, tui->width - 2 - 2 - 7 - 11 - 9 - 2 - MIN(28, tui->width / 4));

	style(tui, out, is_selected ? STYLE_SELECTED : STYLE_RUNNING, ansi);
	g_string_append(out, is_selected ? "▸" : (g_hash_table_contains(tui->marks, launch_item_get_id(item)) ? "+" : " "));
	g_string_append(out, item_running(tui, item) ? "●" : " ");
	style(tui, out, is_selected ? STYLE_SELECTED : STYLE_STAR, ansi);
	g_string_append(out, launch_item_get_favorite(item) ? "★ " : "  ");
	style(tui, out, base == STYLE_SELECTED ? STYLE_SELECTED : STYLE_TITLE, ansi);
	fit(out, launch_item_get_title(item), title_width);
	style(tui, out, base == STYLE_SELECTED ? STYLE_SELECTED : STYLE_DIM, ansi);
	g_string_append_c(out, ' ');
	fit(out, launch_enum_to_nick(LAUNCH_TYPE_ITEM_KIND, launch_item_get_kind(item)), 6);
	g_string_append_c(out, ' ');
	fit(out, launch_item_get_provider(item), 10);
	{
		gchar right[16];

		g_snprintf(right, sizeof(right), "%8s ", played);
		g_string_append(out, right);
	}
	fit(out, tags, tui->width - 2 - 2 - title_width - 1 - 6 - 1 - 10 - 9);
	g_string_append(out, ansi ? "\033[0m\r\n" : "\n");
}

/* "ProtonDB platinum · Deck ✓ · SteamOS ◐ · Frame ✓", or NULL */
static gchar *
compat_summary(
	Tui        *tui,
	LaunchItem *item
){
	static const struct { const gchar *key; const gchar *name; } devices[] = {
		{ "deck_compat", "Deck" }, { "steamos_compat", "SteamOS" }, { "machine_compat", "Machine" },
		{ "frame_compat", "Frame" },
	};
	g_autofree gchar *tier = launch_library_get_metadata(tui->library, launch_item_get_id(item), "protondb_tier");
	GString *out = g_string_new(NULL);
	guint i;

	if (tier != NULL)
		g_string_append_printf(out, "ProtonDB %s", tier);
	for (i = 0; i < G_N_ELEMENTS(devices); i++)
	{
		g_autofree gchar *value = launch_library_get_metadata(tui->library, launch_item_get_id(item), devices[i].key);

		if (value == NULL)
			continue;
		g_string_append_printf(out, "%s%s %s", out->len > 0 ? " · " : "", devices[i].name,
		                       g_strcmp0(value, "verified") == 0 ? "✓" : g_strcmp0(value, "playable") == 0 ? "◐"
		                       : g_strcmp0(value, "unsupported") == 0 ? "✗" : "?");
	}
	if (out->len == 0)
	{
		g_string_free(out, TRUE);
		return NULL;
	}
	return g_string_free(out, FALSE);
}

static void
on_save_paths(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) found = launch_saves_locate_items_finish(LAUNCH_SAVES(source), result, &error);
	Tui *tui = user_data;

	/* the TUI is gone: nothing to update */
	if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		return;
	g_clear_pointer(&tui->save_paths, g_ptr_array_unref);
	tui->save_paths = found != NULL && found->len > 0 ? g_ptr_array_ref(g_ptr_array_index(found, 0))
	                                                  : g_ptr_array_new_with_free_func(g_free);
	tui_queue_redraw(tui);
}

/* the expanded page's Save games lines: where (found in the background) and the backups */
static void
saves_lines(
	Tui        *tui,
	LaunchItem *item,
	GPtrArray  *text
){
	g_autoptr(GPtrArray) backups = launch_library_list_save_backups(tui->library, launch_item_get_id(item));
	guint i;

	if (g_strcmp0(tui->saves_for, launch_item_get_id(item)) != 0)
	{
		g_autoptr(GPtrArray) one = g_ptr_array_new();

		g_free(tui->saves_for);
		tui->saves_for = g_strdup(launch_item_get_id(item));
		g_clear_pointer(&tui->save_paths, g_ptr_array_unref);
		g_ptr_array_add(one, item);
		launch_saves_locate_items_async(launch_app_get_saves(tui->app), one, tui->cancellable, on_save_paths, tui);
	}
	if (tui->save_paths == NULL)
		g_ptr_array_add(text, g_strdup("  looking…"));
	else if (tui->save_paths->len == 0)
		g_ptr_array_add(text, g_strdup("  no save location known (librelaunch saves path ITEM add PATH)"));
	for (i = 0; tui->save_paths != NULL && i < tui->save_paths->len; i++)
	{
		g_autofree gchar *shown = abbreviate_home(g_ptr_array_index(tui->save_paths, i));

		g_ptr_array_add(text, g_strdup_printf("  %s", shown));
	}
	for (i = 0; i < backups->len; i++)
	{
		LaunchSaveBackup *b = g_ptr_array_index(backups, i);
		g_autoptr(GDateTime) when = g_date_time_new_from_unix_local(b->created);
		g_autofree gchar *stamp = g_date_time_format(when, "%a %b %e %H:%M");
		g_autofree gchar *size = g_format_size_full((guint64)MAX(b->size, 0), G_FORMAT_SIZE_IEC_UNITS);

		g_ptr_array_add(text, g_strdup_printf("  backup #%" G_GINT64_FORMAT "  %s  %s  %d file%s  %s  %s", b->id, stamp,
		                                      size, b->files, b->files == 1 ? "" : "s", b->format, b->reason));
	}
}

/* -- media servers ------------------------------------------------------------- */

/* "1:02:03" or "2:03" for milliseconds */
static gchar *
clock_text(
	gint64 ms
){
	gint64 sec = ms / 1000;

	if (sec >= 3600)
		return g_strdup_printf("%" G_GINT64_FORMAT ":%02" G_GINT64_FORMAT ":%02" G_GINT64_FORMAT, sec / 3600,
		                       (sec / 60) % 60, sec % 60);
	return g_strdup_printf("%" G_GINT64_FORMAT ":%02" G_GINT64_FORMAT, sec / 60, sec % 60);
}

static void
on_continue_loaded(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) entries = NULL;
	Tui *tui = user_data;
	guint i;

	entries = launch_media_manager_list_continue_finish(LAUNCH_MEDIA_MANAGER(source), result, &error);
	if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		return;
	tui->media_pending--;
	if (entries == NULL)
	{
		echo(tui, error->message);
		return;
	}
	/* one row per item: a show's newest entry stands for it */
	g_clear_pointer(&tui->continue_order, g_hash_table_unref);
	g_clear_pointer(&tui->continue_entries, g_hash_table_unref);
	tui->continue_order = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	tui->continue_entries = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
	                                              (GDestroyNotify)launch_media_entry_free);
	for (i = 0; i < entries->len; i++)
	{
		LaunchMediaEntry *entry = g_ptr_array_index(entries, i);
		LaunchItem *item = launch_media_manager_get_entry_item(launch_app_get_media(tui->app), entry);

		if (item == NULL || g_hash_table_contains(tui->continue_order, launch_item_get_id(item)))
			continue;
		g_hash_table_insert(tui->continue_order, g_strdup(launch_item_get_id(item)),
		                    GUINT_TO_POINTER(g_hash_table_size(tui->continue_order) + 1));
		g_hash_table_insert(tui->continue_entries, g_strdup(launch_item_get_id(item)), launch_media_entry_copy(entry));
	}
	if (tui->view == VIEW_CONTINUE)
		tui_refilter(tui);
	if (g_hash_table_size(tui->continue_order) == 0)
		echo(tui, "Nothing to continue");
}

/* reads continue watching (cached by the manager for media.continue_minutes) */
static void
load_continue(
	Tui *tui
){
	tui->media_pending++;
	launch_media_manager_list_continue_async(launch_app_get_media(tui->app), FALSE, tui->cancellable,
	                                         on_continue_loaded, tui);
}

/* one season's request: which season (the TUI only while not cancelled) */
typedef struct
{
	Tui   *tui;
	gchar *season;
} SeasonRequest;

static void
season_request_free(
	SeasonRequest *request
){
	g_free(request->season);
	g_free(request);
}

G_DEFINE_AUTOPTR_CLEANUP_FUNC(SeasonRequest, season_request_free)

/* a season's episodes arrived: when every season's are in, list them */
static void
on_season_loaded(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(SeasonRequest) request = user_data;
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) episodes = NULL;
	Tui *tui;
	const gchar *season;
	guint i;

	episodes = launch_media_manager_list_children_finish(LAUNCH_MEDIA_MANAGER(source), result, &error);
	if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		return;
	tui = request->tui;
	season = request->season;
	tui->media_pending--;
	if (tui->media_seasons == NULL || tui->media_children == NULL)
		return;
	if (episodes == NULL)
	{
		g_free(tui->media_error);
		tui->media_error = g_strdup(error->message);
		episodes = g_ptr_array_new_with_free_func((GDestroyNotify)launch_media_entry_free);
	}
	g_hash_table_replace(tui->media_seasons, g_strdup(season), g_steal_pointer(&episodes));
	/* all in: seasons in order, each followed by its episodes */
	for (i = 0; i < tui->media_children->len; i++)
	{
		LaunchMediaEntry *entry = g_ptr_array_index(tui->media_children, i);

		if (entry->kind == LAUNCH_MEDIA_ENTRY_SEASON && !g_hash_table_contains(tui->media_seasons, entry->ref))
			return;
	}
	{
		g_autoptr(GPtrArray) all = g_ptr_array_new_with_free_func((GDestroyNotify)launch_media_entry_free);

		for (i = 0; i < tui->media_children->len; i++)
		{
			LaunchMediaEntry *entry = g_ptr_array_index(tui->media_children, i);
			GPtrArray *list = entry->kind == LAUNCH_MEDIA_ENTRY_SEASON
			                  ? g_hash_table_lookup(tui->media_seasons, entry->ref) : NULL;
			guint e;

			g_ptr_array_add(all, launch_media_entry_copy(entry));
			for (e = 0; list != NULL && e < list->len; e++)
				g_ptr_array_add(all, launch_media_entry_copy(g_ptr_array_index(list, e)));
		}
		g_ptr_array_unref(tui->media_children);
		tui->media_children = g_steal_pointer(&all);
		g_clear_pointer(&tui->media_seasons, g_hash_table_unref);
	}
	tui_queue_redraw(tui);
}

/* the item's own children arrived: tracks, or seasons whose episodes follow */
static void
on_children_loaded(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) children = NULL;
	Tui *tui = user_data;
	LaunchItem *item;
	guint i;

	children = launch_media_manager_list_children_finish(LAUNCH_MEDIA_MANAGER(source), result, &error);
	if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		return;
	tui->media_pending--;
	if (children == NULL)
	{
		g_free(tui->media_error);
		tui->media_error = g_strdup(error->message);
		tui_queue_redraw(tui);
		return;
	}
	item = launch_library_get_item_by_id(tui->library, tui->media_for);
	g_clear_pointer(&tui->media_seasons, g_hash_table_unref);
	tui->media_seasons = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_ptr_array_unref);
	for (i = 0; item != NULL && i < children->len; i++)
	{
		LaunchMediaEntry *entry = g_ptr_array_index(children, i);
		SeasonRequest *request;

		if (entry->kind != LAUNCH_MEDIA_ENTRY_SEASON)
			continue;
		tui->media_pending++;
		request = g_new0(SeasonRequest, 1);
		request->tui = tui;
		request->season = g_strdup(entry->ref);
		launch_media_manager_list_children_async(launch_app_get_media(tui->app), item, entry->ref, tui->cancellable,
		                                         on_season_loaded, request);
	}
	tui->media_children = g_steal_pointer(&children);
	/* tracks (or a show without seasons): nothing more to wait for */
	if (g_hash_table_size(tui->media_seasons) == 0 && tui->media_pending == 0)
		g_clear_pointer(&tui->media_seasons, g_hash_table_unref);
	else
	{
		gboolean seasons = FALSE;

		for (i = 0; i < tui->media_children->len; i++)
			seasons |= ((LaunchMediaEntry *)g_ptr_array_index(tui->media_children, i))->kind == LAUNCH_MEDIA_ENTRY_SEASON;
		if (!seasons)
			g_clear_pointer(&tui->media_seasons, g_hash_table_unref);
	}
	tui_queue_redraw(tui);
}

/* starts reading @item's seasons and episodes (or tracks) unless it is shown already */
static void
load_media(
	Tui        *tui,
	LaunchItem *item
){
	if (g_strcmp0(tui->media_for, launch_item_get_id(item)) == 0)
		return;
	g_free(tui->media_for);
	tui->media_for = g_strdup(launch_item_get_id(item));
	g_clear_pointer(&tui->media_children, g_ptr_array_unref);
	g_clear_pointer(&tui->media_seasons, g_hash_table_unref);
	g_clear_pointer(&tui->media_error, g_free);
	tui->media_pending++;
	launch_media_manager_list_children_async(launch_app_get_media(tui->app), item, NULL, tui->cancellable,
	                                         on_children_loaded, tui);
}

/* "Living room · 1:00 / 2:00:00 · in progress", or NULL for other items */
static gchar *
media_summary(
	Tui        *tui,
	LaunchItem *item
){
	const gchar *id = launch_item_get_id(item);
	g_autofree gchar *server = NULL;
	g_autofree gchar *played = NULL;
	g_autofree gchar *position = NULL;
	g_autofree gchar *duration = NULL;
	g_autofree gchar *unplayed = NULL;
	g_autofree gchar *where = NULL;
	g_autofree gchar *length = NULL;
	gint64 pos;
	gint64 len;
	LaunchMediaEntry *next;
	GString *out;

	if (!launch_media_manager_owns_item(launch_app_get_media(tui->app), item))
		return NULL;
	server = launch_library_get_metadata(tui->library, id, "server");
	played = launch_library_get_metadata(tui->library, id, "media_played");
	position = launch_library_get_metadata(tui->library, id, "media_position");
	duration = launch_library_get_metadata(tui->library, id, "media_duration");
	unplayed = launch_library_get_metadata(tui->library, id, "media_unplayed");
	pos = position != NULL ? g_ascii_strtoll(position, NULL, 10) : 0;
	len = duration != NULL ? g_ascii_strtoll(duration, NULL, 10) : 0;
	out = g_string_new(server != NULL ? server : launch_item_get_provider(item));
	if (len > 0 && launch_item_get_kind(item) == LAUNCH_ITEM_KIND_MOVIE)
	{
		where = clock_text(pos);
		length = clock_text(len);
		g_string_append_printf(out, " · %s%s%s", pos > 0 ? where : "", pos > 0 ? " / " : "", length);
	}
	if (g_strcmp0(played, "true") == 0)
		g_string_append(out, " · watched");
	else if (pos > 0)
		g_string_append(out, " · in progress");
	else if (unplayed != NULL && g_ascii_strtoll(unplayed, NULL, 10) > 0)
		g_string_append_printf(out, " · %s unwatched", unplayed);
	/* in continue watching: what launching plays */
	next = tui->continue_entries != NULL ? g_hash_table_lookup(tui->continue_entries, id) : NULL;
	if (next != NULL && tui->view == VIEW_CONTINUE)
	{
		g_autofree gchar *label = launch_media_entry_get_label(next);
		g_autofree gchar *at = clock_text(next->position);

		g_string_append_printf(out, " · next: %s%s%s", label, next->position > 0 ? " at " : "",
		                       next->position > 0 ? at : "");
	}
	return g_string_free(out, FALSE);
}

/* the expanded page's Episodes (or Tracks) lines */
static void
media_lines(
	Tui        *tui,
	LaunchItem *item,
	GPtrArray  *text
){
	guint i;

	load_media(tui, item);
	g_ptr_array_add(text, g_strdup(""));
	g_ptr_array_add(text, g_strdup(launch_item_get_kind(item) == LAUNCH_ITEM_KIND_ALBUM ? "Tracks" : "Episodes"));
	if (tui->media_error != NULL)
		g_ptr_array_add(text, g_strdup_printf("  %s", tui->media_error));
	if (tui->media_children == NULL || tui->media_seasons != NULL)
	{
		g_ptr_array_add(text, g_strdup("  loading…"));
		return;
	}
	if (tui->media_children->len == 0)
		g_ptr_array_add(text, g_strdup("  none"));
	for (i = 0; i < tui->media_children->len; i++)
	{
		LaunchMediaEntry *e = g_ptr_array_index(tui->media_children, i);
		g_autofree gchar *length = clock_text(e->duration);
		g_autofree gchar *where = clock_text(e->position);

		if (e->kind == LAUNCH_MEDIA_ENTRY_SEASON)
			g_ptr_array_add(text, g_strdup_printf("  %s%s", e->title, e->unplayed == 0 ? "  ✓" : ""));
		else if (e->kind == LAUNCH_MEDIA_ENTRY_EPISODE)
			g_ptr_array_add(text, g_strdup_printf("    %s %2d. %s  %s%s%s", e->played ? "✓" : (e->position > 0 ? "◐" : " "),
			                                      e->index, e->title, e->position > 0 ? where : "",
			                                      e->position > 0 ? " / " : "", length));
		else
			g_ptr_array_add(text, g_strdup_printf("  %s %2d. %s  %s", e->played ? "✓" : " ", e->index, e->title, length));
	}
}

/* plays an item (an episode or track of it) through the running instance, or here */
static gboolean
play_media(
	Tui          *tui,
	LaunchItem   *item,
	const gchar  *entry_ref,
	GError      **error
){
	g_autoptr(GError) local = NULL;
	g_autoptr(JsonObject) params = json_object_new();
	g_autofree gchar *text = NULL;

	json_object_set_string_member(params, "item", launch_item_get_id(item));
	if (entry_ref != NULL)
		json_object_set_string_member(params, "entry", entry_ref);
	if (launch_control_forward_session(NULL, "media.play", params, FALSE, NULL, NULL, &local))
	{
		text = g_strdup_printf("Playing %s (the running instance reports progress)", launch_item_get_title(item));
		echo(tui, text);
		return TRUE;
	}
	if (!g_error_matches(local, LAUNCH_ERROR, LAUNCH_ERROR_NO_INSTANCE))
	{
		g_propagate_error(error, g_steal_pointer(&local));
		return FALSE;
	}
	if (launch_media_manager_play(launch_app_get_media(tui->app), item, entry_ref, -1, error) == NULL)
		return FALSE;
	text = g_strdup_printf("Playing %s", launch_item_get_title(item));
	echo(tui, text);
	return TRUE;
}

/* the selected item's summary, @lines lines */
static void
detail_lines(
	Tui     *tui,
	GString *out,
	gint     lines,
	gboolean ansi
){
	LaunchItem *item = selected_item(tui);
	g_autoptr(GPtrArray) text = g_ptr_array_new_with_free_func(g_free);
	gint i;

	if (item != NULL)
	{
		g_autoptr(LaunchCommand) command = launch_service_build_command(tui->service, item, NULL, NULL);
		g_autofree gchar *played = duration_text(launch_item_get_playtime(item));
		g_autofree gchar *full = command != NULL ? launch_command_to_string(command) : g_strdup("(cannot be built)");
		g_autofree gchar *cmdline = abbreviate_home(full);
		g_auto(GStrv) description = g_strsplit(launch_item_get_description(item), "\n", -1);

		g_ptr_array_add(text, g_strdup_printf("%s", launch_item_get_title(item)));
		for (i = 0; description[i] != NULL && i < 2; i++)
		{
			if (*description[i] != '\0')
				g_ptr_array_add(text, g_strdup(description[i]));
		}
		g_ptr_array_add(text, g_strdup_printf("$ %s", cmdline));
		g_ptr_array_add(text, g_strdup_printf("%s · %s · played %s · launched %u× · rating %d/10",
		                                      launch_enum_to_nick(LAUNCH_TYPE_ITEM_KIND, launch_item_get_kind(item)),
		                                      launch_item_get_provider(item), *played != '\0' ? played : "never",
		                                      launch_item_get_launch_count(item), launch_item_get_rating(item)));
		{
			g_autofree gchar *compat = compat_summary(tui, item);
			g_autofree gchar *media = media_summary(tui, item);

			if (compat != NULL)
				g_ptr_array_add(text, g_steal_pointer(&compat));
			if (media != NULL)
				g_ptr_array_add(text, g_steal_pointer(&media));
		}
		/* the expanded page: profiles, notes, save games and recent sessions too */
		if (tui->expanded)
		{
			g_autoptr(GListModel) profiles = launch_library_list_profiles(tui->library, launch_item_get_id(item));
			g_autoptr(GPtrArray) notes = launch_library_list_notes(tui->library, launch_item_get_id(item));
			g_autoptr(GPtrArray) sessions = launch_library_list_sessions(tui->library, launch_item_get_id(item), 8);
			guint j;

			g_ptr_array_add(text, g_strdup(""));
			g_ptr_array_add(text, g_strdup("Profiles"));
			for (j = 0; j < g_list_model_get_n_items(profiles); j++)
			{
				g_autoptr(LaunchProfile) profile = g_list_model_get_item(profiles, j);
				g_autoptr(LaunchCommand) pc = launch_service_build_command(tui->service, item, profile, NULL);
				g_autofree gchar *pfull = pc != NULL ? launch_command_to_string(pc) : g_strdup("(cannot be built)");
				g_autofree gchar *pl = abbreviate_home(pfull);

				g_ptr_array_add(text, g_strdup_printf("  %s %s: %s", launch_profile_get_is_default(profile) ? "✓" : " ",
				                                      launch_profile_get_name(profile), pl));
			}
			if (notes->len > 0)
			{
				g_ptr_array_add(text, g_strdup(""));
				g_ptr_array_add(text, g_strdup("Notes"));
				for (j = 0; j < notes->len; j++)
					g_ptr_array_add(text, g_strdup_printf("  • %s", ((LaunchNote *)g_ptr_array_index(notes, j))->text));
			}
			/* a show or album: its episodes or tracks; a game: its saves */
			if (launch_media_manager_owns_item(launch_app_get_media(tui->app), item))
			{
				if (launch_item_get_kind(item) == LAUNCH_ITEM_KIND_SHOW ||
				    launch_item_get_kind(item) == LAUNCH_ITEM_KIND_ALBUM)
					media_lines(tui, item, text);
			}
			else
			{
				g_ptr_array_add(text, g_strdup(""));
				g_ptr_array_add(text, g_strdup("Save games"));
				saves_lines(tui, item, text);
			}
			g_ptr_array_add(text, g_strdup(""));
			g_ptr_array_add(text, g_strdup("Recent sessions"));
			for (j = 0; j < sessions->len; j++)
			{
				LaunchSessionRecord *record = g_ptr_array_index(sessions, j);
				g_autoptr(GDateTime) when = g_date_time_new_from_unix_local(record->started);
				g_autofree gchar *stamp = g_date_time_format(when, "%a %b %e %H:%M");
				g_autofree gchar *length = duration_text(record->ended > 0 ? record->ended - record->started : 0);

				g_ptr_array_add(text, record->ended > 0
				                      ? g_strdup_printf("  %s  %s  exit %d", stamp, length, record->exit_status)
				                      : g_strdup_printf("  %s  running", stamp));
			}
			if (sessions->len == 0)
				g_ptr_array_add(text, g_strdup("  never launched"));
		}
	}
	for (i = 0; i < lines; i++)
	{
		const gchar *t = i < (gint)text->len ? g_ptr_array_index(text, i) : "";
		Style s = i == 0 ? STYLE_ACCENT : (g_str_has_prefix(t, "$ ") ? STYLE_DIM : STYLE_NORMAL);
		g_autofree gchar *padded = g_strdup_printf(" %s", t);

		if (tui->expanded && (g_strcmp0(t, "Profiles") == 0 || g_strcmp0(t, "Notes") == 0 ||
		                      g_strcmp0(t, "Save games") == 0 || g_strcmp0(t, "Recent sessions") == 0 ||
		                      g_strcmp0(t, "Episodes") == 0 || g_strcmp0(t, "Tracks") == 0))
			s = STYLE_TITLE;
		line(tui, out, s, padded, ansi);
	}
}

static gint
compare_names(
	gconstpointer a,
	gconstpointer b,
	gpointer      user_data
){
	(void)user_data;
	return g_strcmp0(*(const gchar * const *)a, *(const gchar * const *)b);
}

/* every command with its keys (describe-bindings) */
static void
bindings_lines(
	Tui     *tui,
	GString *out,
	gint     lines,
	gboolean ansi
){
	g_auto(GStrv) names = launch_commands_list(tui->commands);
	gint i;

	/* alphabetical: the registry's order is a hash table's */
	g_qsort_with_data(names, (gint)g_strv_length(names), sizeof(gchar *), compare_names, NULL);
	for (i = 0; i < lines; i++)
	{
		g_autofree gchar *keys = NULL;
		g_autofree gchar *text = NULL;

		if (names[i] == NULL)
		{
			line(tui, out, STYLE_NORMAL, "", ansi);
			continue;
		}
		keys = launch_keymap_where_is(tui->keymap, LAUNCH_KEYMAP_NORMAL, names[i]);
		text = g_strdup_printf(" %-14s %-24s %s", keys != NULL ? keys : "", names[i],
		                       launch_commands_get_description(tui->commands, names[i]));
		line(tui, out, STYLE_NORMAL, text, ansi);
		if (names[i + 1] == NULL)
		{
			/* the rest blank */
			for (i = i + 1; i < lines; i++)
				line(tui, out, STYLE_NORMAL, "", ansi);
			break;
		}
	}
}

/* one which-key hint: "%-5s → %-18s" */
#define HINT_WIDTH (5 + 3 + 18)

/* which-key order: prefix groups before commands, each kept in its order */
static gint
prefixes_first(
	gconstpointer a,
	gconstpointer b
){
	const LaunchKeyHint *x = *(LaunchKeyHint * const *)a;
	const LaunchKeyHint *y = *(LaunchKeyHint * const *)b;

	return (gint)y->is_prefix - (gint)x->is_prefix;
}

/* the whole frame */
static GString *
render(
	Tui      *tui,
	gboolean  ansi
){
	GString *out = g_string_new(NULL);
	g_autofree gchar *header = NULL;
	g_autofree gchar *columns = NULL;
	g_autoptr(GPtrArray) hints = NULL;
	GPtrArray *matches = NULL;
	gint mb_lines = 0;
	gint hint_lines = 0;
	gint hint_columns = 1;
	gint detail = 0;
	gint list_lines;
	gint i;

	if (ansi)
		g_string_append(out, "\033[H");

	/* header */
	header = g_strdup_printf(" librelaunch · %s · %u item%s%s%s", tui->view_title, tui->rows->len,
	                         tui->rows->len == 1 ? "" : "s",
	                         *tui->search != '\0' ? "   search: " : "", tui->search);
	line(tui, out, STYLE_HEADER, header, ansi);

	/* what the bottom needs */
	if (launch_minibuffer_is_active(tui->minibuffer))
	{
		matches = launch_minibuffer_get_matches(tui->minibuffer);
		mb_lines = matches != NULL ? (gint)MIN(matches->len, MB_ROWS) : 0;
	}
	else if (*launch_keymap_get_pending(tui->keymap) != '\0')
	{
		hints = launch_keymap_get_continuations(tui->keymap, tui->searching ? LAUNCH_KEYMAP_INSERT
		                                                                     : LAUNCH_KEYMAP_NORMAL);
		/* prefixes first (they lead further), as many per row as fit */
		g_ptr_array_sort(hints, prefixes_first);
		hint_columns = MAX(1, (tui->width - 1) / HINT_WIDTH);
		hint_lines = MIN((gint)((hints->len + (guint)hint_columns - 1) / (guint)hint_columns), MAX(6, tui->height / 3));
	}
	if (!tui->bindings)
		detail = tui->expanded ? tui->height - 4 - mb_lines - hint_lines : (tui->height >= 18 ? 5 : 0);
	list_lines = tui->height - 3 - detail - mb_lines - hint_lines - (detail > 0 ? 1 : 0);

	if (tui->bindings)
		bindings_lines(tui, out, tui->height - 2 - mb_lines - hint_lines, ansi);
	else if (tui->expanded)
	{
		detail_lines(tui, out, detail + 1, ansi);
	}
	else
	{
		columns = g_strdup_printf("     %-*s %-6s %-10s %8s  %s", MAX(12, tui->width - 2 - 2 - 7 - 11 - 9 - 2 -
		                                                            MIN(28, tui->width / 4)) - 1,
		                          "TITLE", "KIND", "PROVIDER", "PLAYED", "TAGS");
		line(tui, out, STYLE_DIM, columns, ansi);
		/* keep the selection on screen */
		if (list_lines > 0)
		{
			if (tui->selected < tui->top)
				tui->top = tui->selected;
			if (tui->selected >= tui->top + (guint)list_lines)
				tui->top = tui->selected - (guint)list_lines + 1;
		}
		for (i = 0; i < list_lines; i++)
		{
			guint index = tui->top + (guint)i;

			if (index < tui->rows->len)
				item_line(tui, out, g_ptr_array_index(tui->rows, index), index == tui->selected, ansi);
			else if (i == 0 && tui->rows->len == 0)
				line(tui, out, STYLE_DIM, "   nothing here", ansi);
			else
				line(tui, out, STYLE_NORMAL, "", ansi);
		}
		if (detail > 0)
		{
			GString *rule = g_string_new(NULL);
			gint c;

			for (c = 0; c < tui->width; c++)
				g_string_append(rule, "─");
			style(tui, out, STYLE_DIM, ansi);
			g_string_append(out, rule->str);
			g_string_append(out, ansi ? "\033[0m\r\n" : "\n");
			g_string_free(rule, TRUE);
			detail_lines(tui, out, detail, ansi);
		}
	}

	/* which-key */
	for (i = 0; hints != NULL && i < hint_lines; i++)
	{
		GString *row = g_string_new(" ");
		guint j;

		for (j = (guint)(i * hint_columns); j < hints->len && j < (guint)((i + 1) * hint_columns); j++)
		{
			LaunchKeyHint *hint = g_ptr_array_index(hints, j);

			g_string_append_printf(row, "%-5s → %-18s", hint->key, hint->label);
		}
		line(tui, out, STYLE_ACCENT, row->str, ansi);
		g_string_free(row, TRUE);
	}

	/* minibuffer candidates */
	for (i = 0; i < mb_lines; i++)
	{
		guint selected = launch_minibuffer_get_selected(tui->minibuffer);
		guint first = selected >= (guint)mb_lines ? selected - (guint)mb_lines + 1 : 0;
		LaunchCandidate *candidate = g_ptr_array_index(matches, first + (guint)i);
		g_autofree gchar *text = g_strdup_printf(" %s%s%s%s", first + (guint)i == selected ? "› " : "  ",
		                                         candidate->label, candidate->detail != NULL ? "   " : "",
		                                         candidate->detail != NULL ? candidate->detail : "");

		line(tui, out, first + (guint)i == selected ? STYLE_SELECTED : STYLE_NORMAL, text, ansi);
	}

	/* the last line: minibuffer, search, pending keys or a message */
	{
		g_autofree gchar *bottom = NULL;
		Style s = STYLE_DIM;

		if (launch_minibuffer_is_active(tui->minibuffer))
		{
			bottom = g_strdup_printf(" %s%s█   %u", launch_minibuffer_get_prompt(tui->minibuffer),
			                         launch_minibuffer_get_input(tui->minibuffer), matches != NULL ? matches->len : 0);
			s = STYLE_ACCENT;
		}
		else if (tui->searching)
		{
			bottom = g_strdup_printf(" /%s█%s%s", tui->search, tui->search_error != NULL ? "   LQL: " : "",
			                         tui->search_error != NULL ? tui->search_error : "");
			s = STYLE_ACCENT;
		}
		else if (*launch_keymap_get_pending(tui->keymap) != '\0')
			bottom = g_strdup_printf(" %s-", launch_keymap_get_pending(tui->keymap));
		else if (tui->echo != NULL)
			bottom = g_strdup_printf(" %s", tui->echo);
		else
		{
			g_autofree gchar *launch = launch_keymap_where_is(tui->keymap, LAUNCH_KEYMAP_NORMAL, "launch-item");
			g_autofree gchar *find = launch_keymap_where_is(tui->keymap, LAUNCH_KEYMAP_NORMAL, "find-item");
			g_autofree gchar *mx = launch_keymap_where_is(tui->keymap, LAUNCH_KEYMAP_NORMAL, "execute-command");
			g_autofree gchar *quit = launch_keymap_where_is(tui->keymap, LAUNCH_KEYMAP_NORMAL, "quit");

			bottom = g_strdup_printf(" %s launch · %s find · %s commands · / search · %s quit",
			                         launch != NULL ? launch : "RET", find != NULL ? find : "?",
			                         mx != NULL ? mx : "M-x", quit != NULL ? quit : "C-q");
		}
		style(tui, out, s, ansi);
		fit(out, bottom, tui->width);
		if (ansi)
			g_string_append(out, "\033[0m");
	}
	return out;
}

static gboolean
on_redraw(
	gpointer user_data
){
	Tui *tui = user_data;

	tui->redraw_source = 0;
	tui_redraw(tui);
	return G_SOURCE_REMOVE;
}

static void
tui_queue_redraw(
	Tui *tui
){
	if (tui->redraw_source == 0 && tui->interactive)
		tui->redraw_source = g_idle_add(on_redraw, tui);
}

/* writes all of @data, retrying short writes */
static void
write_all(
	gint         fd,
	const gchar *data,
	gsize        length
){
	while (length > 0)
	{
		gssize n = write(fd, data, length);

		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return;
		data += n;
		length -= (gsize)n;
	}
}

static void
tui_redraw(
	Tui *tui
){
	g_autoptr(GString) frame = NULL;

	if (!tui->interactive)
		return;
	frame = render(tui, TRUE);
	write_all(tui->out_fd, frame->str, frame->len);
}

/* -- the terminal ----------------------------------------------------------- */

static void
read_size(
	Tui *tui
){
	struct winsize size;

	if (ioctl(tui->out_fd, TIOCGWINSZ, &size) == 0 && size.ws_col > 0 && size.ws_row > 0)
	{
		tui->width = size.ws_col;
		tui->height = size.ws_row;
	}
}

static gboolean
terminal_enter(
	Tui *tui
){
	struct termios raw;

	if (tcgetattr(tui->in_fd, &tui->saved) != 0)
		return FALSE;
	raw = tui->saved;
	/* no echo, no line editing, no signals or flow control: C-c, C-s, C-q are keys */
	raw.c_iflag &= ~(tcflag_t)(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
	raw.c_oflag &= ~(tcflag_t)(OPOST);
	raw.c_cflag |= CS8;
	raw.c_lflag &= ~(tcflag_t)(ECHO | ICANON | IEXTEN | ISIG);
	raw.c_cc[VMIN] = 0;
	raw.c_cc[VTIME] = 0;
	if (tcsetattr(tui->in_fd, TCSAFLUSH, &raw) != 0)
		return FALSE;
	tui->raw = TRUE;
	/* the alternate screen, no cursor, SGR mouse reporting */
	write_all(tui->out_fd, "\033[?1049h\033[?25l\033[?1000h\033[?1006h\033[2J", 33);
	return TRUE;
}

static void
terminal_leave(
	Tui *tui
){
	if (!tui->raw)
		return;
	write_all(tui->out_fd, "\033[0m\033[?1006l\033[?1000l\033[?25h\033[?1049l", 31);
	tcsetattr(tui->in_fd, TCSAFLUSH, &tui->saved);
	tui->raw = FALSE;
}

/* -- input: bytes into key names ------------------------------------------- */

/* the key name of one decoded key */
static void
feed_key(
	Tui                *tui,
	const gchar        *keyval,
	gunichar            ch,
	LaunchKeyModifiers  modifiers
){
	g_autofree gchar *name = launch_key_name(keyval, ch, modifiers);

	if (name != NULL)
		tui_handle_key(tui, name, (modifiers & (LAUNCH_KEY_MOD_CONTROL | LAUNCH_KEY_MOD_META)) == 0 ? ch : 0);
}

/* the xterm modifier parameter (2 = Shift, 3 = Alt, 5 = Control, ...) */
static LaunchKeyModifiers
csi_modifiers(
	gint parameter
){
	LaunchKeyModifiers mods = LAUNCH_KEY_MOD_NONE;

	if (parameter <= 1)
		return mods;
	parameter -= 1;
	if (parameter & 1)
		mods |= LAUNCH_KEY_MOD_SHIFT;
	if (parameter & 2)
		mods |= LAUNCH_KEY_MOD_META;
	if (parameter & 4)
		mods |= LAUNCH_KEY_MOD_CONTROL;
	return mods;
}

static void mouse_event(Tui *tui, gint button, gint x, gint y, gboolean press);

/*
 * decode_csi:
 *
 * An escape sequence after "ESC [": arrows, Home/End, PgUp/PgDn, Delete,
 * F-keys, and SGR mouse reports.  Returns how many bytes of @s it used, 0
 * when it is not complete yet.
 */
static gsize
decode_csi(
	Tui         *tui,
	const gchar *s,
	gsize        length
){
	gsize i;
	gint params[4] = { 0, 0, 0, 0 };
	gint n = 0;
	gboolean mouse = FALSE;
	gchar final;
	LaunchKeyModifiers mods;

	i = 0;
	if (i < length && s[i] == '<')
	{
		mouse = TRUE;
		i++;
	}
	for (; i < length; i++)
	{
		if (s[i] >= '0' && s[i] <= '9')
			params[n] = params[n] * 10 + (s[i] - '0');
		else if (s[i] == ';' && n < 3)
			n++;
		else
			break;
	}
	if (i >= length)
		return 0;
	final = s[i];
	i++;
	if (mouse)
	{
		if (final == 'M' || final == 'm')
			mouse_event(tui, params[0], params[1], params[2], final == 'M');
		return i;
	}
	mods = csi_modifiers(n >= 1 ? params[1] : 0);
	switch (final)
	{
	case 'A': feed_key(tui, "Up", 0, mods); break;
	case 'B': feed_key(tui, "Down", 0, mods); break;
	case 'C': feed_key(tui, "Right", 0, mods); break;
	case 'D': feed_key(tui, "Left", 0, mods); break;
	case 'H': feed_key(tui, "Home", 0, mods); break;
	case 'F': feed_key(tui, "End", 0, mods); break;
	case 'Z': feed_key(tui, "Tab", 0, LAUNCH_KEY_MOD_SHIFT); break;
	case '~':
		switch (params[0])
		{
		case 1: case 7: feed_key(tui, "Home", 0, mods); break;
		case 4: case 8: feed_key(tui, "End", 0, mods); break;
		case 3: feed_key(tui, "Delete", 0, mods); break;
		case 5: feed_key(tui, "Prior", 0, mods); break;
		case 6: feed_key(tui, "Next", 0, mods); break;
		case 15: feed_key(tui, "F5", 0, mods); break;
		default: break;
		}
		break;
	default:
		break;
	}
	return i;
}

/* one key from the start of @s (a byte, a UTF-8 character, ESC sequences) */
static gsize
decode_one(
	Tui         *tui,
	const gchar *s,
	gsize        length,
	gboolean     flush
){
	guchar c = (guchar)s[0];

	if (c == 0x1b)
	{
		if (length == 1)
		{
			/* a lone ESC, unless more bytes are on the way */
			if (!flush)
				return 0;
			feed_key(tui, "Escape", 0, LAUNCH_KEY_MOD_NONE);
			return 1;
		}
		if (s[1] == '[')
		{
			gsize used = decode_csi(tui, s + 2, length - 2);

			if (used == 0 && !flush)
				return 0;
			return used == 0 ? length : used + 2;
		}
		if (s[1] == 'O' && length >= 3)
		{
			switch (s[2])
			{
			case 'A': feed_key(tui, "Up", 0, 0); break;
			case 'B': feed_key(tui, "Down", 0, 0); break;
			case 'C': feed_key(tui, "Right", 0, 0); break;
			case 'D': feed_key(tui, "Left", 0, 0); break;
			case 'H': feed_key(tui, "Home", 0, 0); break;
			case 'F': feed_key(tui, "End", 0, 0); break;
			default: break;
			}
			return 3;
		}
		/* ESC then a key: Meta */
		{
			gunichar ch = g_utf8_get_char_validated(s + 1, (gssize)length - 1);

			if (ch == (gunichar)-2 && !flush)
				return 0;
			if (ch == (gunichar)-1 || ch == (gunichar)-2)
				return 2;
			if (ch == 0x7f)
				feed_key(tui, "BackSpace", 0, LAUNCH_KEY_MOD_META);
			else if (ch < 0x20)
				feed_key(tui, "x", (gunichar)(ch + 'a' - 1), LAUNCH_KEY_MOD_META | LAUNCH_KEY_MOD_CONTROL);
			else
			{
				gchar buf[8] = { 0 };

				g_unichar_to_utf8(ch, buf);
				feed_key(tui, buf, ch, LAUNCH_KEY_MOD_META);
			}
			return 1 + (gsize)(g_utf8_next_char(s + 1) - (s + 1));
		}
	}
	if (c == '\r' || c == '\n')
		feed_key(tui, "Return", 0, 0);
	else if (c == '\t')
		feed_key(tui, "Tab", 0, 0);
	else if (c == 0x7f || c == 0x08)
		feed_key(tui, "BackSpace", 0, 0);
	else if (c == 0)
		feed_key(tui, "space", ' ', LAUNCH_KEY_MOD_CONTROL);
	else if (c < 0x20)
	{
		gunichar letter = c + 'a' - 1;
		gchar buf[2] = { (gchar)letter, 0 };

		feed_key(tui, buf, letter, LAUNCH_KEY_MOD_CONTROL);
	}
	else
	{
		gunichar ch = g_utf8_get_char_validated(s, (gssize)length);
		gchar buf[8] = { 0 };

		if (ch == (gunichar)-2 && !flush)
			return 0;
		if (ch == (gunichar)-1 || ch == (gunichar)-2)
			return 1;
		g_unichar_to_utf8(ch, buf);
		feed_key(tui, ch == ' ' ? "space" : buf, ch, 0);
		return (gsize)(g_utf8_next_char(s) - s);
	}
	return 1;
}

/* decodes what is buffered; @flush treats an unfinished sequence as done */
static void
decode_input(
	Tui      *tui,
	gboolean  flush
){
	while (tui->input->len > 0)
	{
		gsize used = decode_one(tui, tui->input->str, tui->input->len, flush);

		if (used == 0)
			break;
		g_string_erase(tui->input, 0, (gssize)used);
	}
}

static gboolean
on_esc_timeout(
	gpointer user_data
){
	Tui *tui = user_data;

	tui->esc_timeout = 0;
	decode_input(tui, TRUE);
	return G_SOURCE_REMOVE;
}

static gboolean
on_input(
	gint         fd,
	GIOCondition condition,
	gpointer     user_data
){
	Tui *tui = user_data;
	gchar buffer[256];
	gssize n;

	(void)condition;
	n = read(fd, buffer, sizeof(buffer));
	if (n < 0 && (errno == EAGAIN || errno == EINTR))
		return G_SOURCE_CONTINUE;
	if (n <= 0)
	{
		/* the end of a scripted run (or the terminal went away) */
		decode_input(tui, TRUE);
		tui->input_source = 0;
		g_main_loop_quit(tui->loop);
		return G_SOURCE_REMOVE;
	}
	g_string_append_len(tui->input, buffer, n);
	g_clear_handle_id(&tui->esc_timeout, g_source_remove);
	decode_input(tui, FALSE);
	if (tui->input->len > 0)
		tui->esc_timeout = g_timeout_add(ESC_TIMEOUT_MS, on_esc_timeout, tui);
	return G_SOURCE_CONTINUE;
}

/* -- the mouse ------------------------------------------------------------- */

static void
mouse_event(
	Tui      *tui,
	gint      button,
	gint      x,
	gint      y,
	gboolean  press
){
	gint64 now = g_get_monotonic_time();
	guint row;

	(void)x;
	if (!press)
		return;
	/* the wheel */
	if (button == 64)
	{
		tui_handle_key(tui, "<up>", 0);
		return;
	}
	if (button == 65)
	{
		tui_handle_key(tui, "<down>", 0);
		return;
	}
	if (button != 0 || tui->expanded || tui->bindings || launch_minibuffer_is_active(tui->minibuffer))
		return;
	/* rows start on the third line (1-based y) */
	if (y < 3)
		return;
	row = tui->top + (guint)(y - 3);
	if (row >= tui->rows->len)
		return;
	tui->selected = row;
	if (row == tui->last_click_row && now - tui->last_click < DOUBLE_CLICK_US)
		launch_commands_run(tui->commands, "launch-item", NULL, NULL);
	tui->last_click = now;
	tui->last_click_row = row;
	tui_queue_redraw(tui);
}

/* -- keys ------------------------------------------------------------------ */

static void
run_command(
	Tui         *tui,
	const gchar *command,
	const gchar *argument
){
	g_autoptr(GError) error = NULL;

	if (!launch_commands_run(tui->commands, command, argument, &error))
		echo(tui, error->message);
	tui_queue_redraw(tui);
}

/* the search line takes printing keys, DEL, RET (keep) and ESC (clear) */
static gboolean
search_key(
	Tui         *tui,
	const gchar *name,
	gunichar     ch
){
	if (g_strcmp0(name, "RET") == 0)
	{
		tui->searching = FALSE;
		tui_queue_redraw(tui);
		return TRUE;
	}
	if (g_strcmp0(name, "ESC") == 0 || g_strcmp0(name, "C-g") == 0)
	{
		tui->searching = FALSE;
		set_search(tui, "");
		return TRUE;
	}
	if (g_strcmp0(name, "DEL") == 0)
	{
		glong len = g_utf8_strlen(tui->search, -1);
		g_autofree gchar *shorter = len > 0 ? g_utf8_substring(tui->search, 0, len - 1) : g_strdup("");

		set_search(tui, shorter);
		return TRUE;
	}
	if (g_strcmp0(name, "<up>") == 0 || g_strcmp0(name, "C-p") == 0)
	{
		if (tui->selected > 0)
			tui->selected--;
		tui_queue_redraw(tui);
		return TRUE;
	}
	if (g_strcmp0(name, "<down>") == 0 || g_strcmp0(name, "C-n") == 0)
	{
		if (tui->selected + 1 < tui->rows->len)
			tui->selected++;
		tui_queue_redraw(tui);
		return TRUE;
	}
	if (ch != 0 && g_unichar_isprint(ch))
	{
		g_autofree gchar *longer = NULL;
		gchar buf[8] = { 0 };

		g_unichar_to_utf8(ch, buf);
		longer = g_strconcat(tui->search, buf, NULL);
		set_search(tui, longer);
		return TRUE;
	}
	return FALSE;
}

static void
tui_handle_key(
	Tui         *tui,
	const gchar *name,
	gunichar     ch
){
	g_autofree gchar *command = NULL;
	LaunchKeymapState state;
	LaunchKeyResult result;

	if (launch_minibuffer_is_active(tui->minibuffer))
	{
		/* arrows move through the candidates like C-n / C-p */
		if (g_strcmp0(name, "<down>") == 0)
			name = "C-n";
		else if (g_strcmp0(name, "<up>") == 0)
			name = "C-p";
		launch_minibuffer_handle_key(tui->minibuffer, name, ch);
		tui_queue_redraw(tui);
		return;
	}
	if (tui->bindings && (g_strcmp0(name, "q") == 0 || g_strcmp0(name, "ESC") == 0 || g_strcmp0(name, "C-g") == 0))
	{
		tui->bindings = FALSE;
		tui_queue_redraw(tui);
		return;
	}
	state = tui->searching ? LAUNCH_KEYMAP_INSERT : LAUNCH_KEYMAP_NORMAL;
	if (tui->searching && *launch_keymap_get_pending(tui->keymap) == '\0' && search_key(tui, name, ch))
		return;
	result = launch_keymap_feed(tui->keymap, state, name, &command);
	switch (result)
	{
	case LAUNCH_KEY_COMMAND:
		run_command(tui, command, NULL);
		break;
	case LAUNCH_KEY_PENDING:
		tui_queue_redraw(tui);
		break;
	case LAUNCH_KEY_CANCELLED:
		echo(tui, "Quit");
		break;
	case LAUNCH_KEY_UNDEFINED:
		{
			g_autofree gchar *text = g_strdup_printf("%s is undefined", name);

			echo(tui, text);
		}
		break;
	case LAUNCH_KEY_PASS:
	default:
		/* Escape leaves the detail page and help; typing searches in emacs */
		if (g_strcmp0(name, "ESC") == 0 || g_strcmp0(name, "C-g") == 0)
		{
			tui->expanded = FALSE;
			tui->bindings = FALSE;
			tui_queue_redraw(tui);
		}
		else if (ch != 0 && g_unichar_isalnum(ch) && launch_keymap_get_profile(tui->keymap) == LAUNCH_KEYMAP_EMACS)
		{
			gchar buf[8] = { 0 };

			g_unichar_to_utf8(ch, buf);
			tui->searching = TRUE;
			set_search(tui, buf);
		}
		break;
	}
}

/* -- commands -------------------------------------------------------------- */

#define TUI(p) ((Tui *)(p))
#define COMMAND(fn) static gboolean fn(const gchar *argument, gpointer user_data, GError **error)

static void
move(
	Tui  *tui,
	gint  delta
){
	gint target;

	if (tui->rows->len == 0)
		return;
	target = CLAMP((gint)tui->selected + delta, 0, (gint)tui->rows->len - 1);
	tui->selected = (guint)target;
}

/* a page: the list's height */
static gint
page(
	Tui *tui
){
	return MAX(1, tui->height - 10);
}

COMMAND(cmd_up) { (void)argument; (void)error; move(TUI(user_data), -1); return TRUE; }
COMMAND(cmd_down) { (void)argument; (void)error; move(TUI(user_data), 1); return TRUE; }
COMMAND(cmd_page_up) { (void)argument; (void)error; move(TUI(user_data), -page(TUI(user_data))); return TRUE; }
COMMAND(cmd_page_down) { (void)argument; (void)error; move(TUI(user_data), page(TUI(user_data))); return TRUE; }
COMMAND(cmd_first) { (void)argument; (void)error; TUI(user_data)->selected = 0; return TRUE; }
COMMAND(cmd_last)
{
	(void)argument; (void)error;
	TUI(user_data)->selected = TUI(user_data)->rows->len > 0 ? TUI(user_data)->rows->len - 1 : 0;
	return TRUE;
}

/* launches through the running instance, or here */
static gboolean
launch_item(
	Tui          *tui,
	LaunchItem   *item,
	const gchar  *profile,
	GError      **error
){
	g_autoptr(GError) local = NULL;
	g_autoptr(JsonObject) forwarded = NULL;
	g_autofree gchar *text = NULL;
	gint status = -1;

	if (launch_control_forward_launch(launch_item_get_id(item), profile, FALSE, &forwarded, &status, &local))
	{
		text = g_strdup_printf("Launched %s (the running instance tracks it)", launch_item_get_title(item));
		echo(tui, text);
		return TRUE;
	}
	if (!g_error_matches(local, LAUNCH_ERROR, LAUNCH_ERROR_NO_INSTANCE))
	{
		g_propagate_error(error, g_steal_pointer(&local));
		return FALSE;
	}
	if (launch_service_launch(tui->service, item, profile, error) == NULL)
		return FALSE;
	text = g_strdup_printf("Launched %s", launch_item_get_title(item));
	echo(tui, text);
	return TRUE;
}

COMMAND(cmd_launch)
{
	Tui *tui = TUI(user_data);
	LaunchItem *item = selected_item(tui);
	LaunchMediaEntry *next;

	(void)argument;
	if (item == NULL)
		return TRUE;
	/* continue watching plays the entry shown, not the item's default */
	next = tui->view == VIEW_CONTINUE && tui->continue_entries != NULL
	       ? g_hash_table_lookup(tui->continue_entries, launch_item_get_id(item)) : NULL;
	if (next != NULL)
		return play_media(tui, item, next->kind == LAUNCH_MEDIA_ENTRY_MOVIE ? NULL : next->ref, error);
	return launch_item(tui, item, NULL, error);
}

/* the minibuffer: offer @candidates (taken) for @purpose */
static void
read_minibuffer(
	Tui         *tui,
	const gchar *purpose,
	const gchar *prompt,
	GPtrArray   *candidates,   /* transfer full */
	gboolean     require_match
){
	launch_minibuffer_read(tui->minibuffer, purpose, prompt, candidates, require_match);
	tui_queue_redraw(tui);
}

static GPtrArray *
new_candidates(void)
{
	return g_ptr_array_new_with_free_func((GDestroyNotify)launch_candidate_free);
}

COMMAND(cmd_launch_with_profile)
{
	Tui *tui = TUI(user_data);
	LaunchItem *item = selected_item(tui);
	g_autoptr(GListModel) profiles = NULL;
	g_autoptr(GPtrArray) candidates = new_candidates();
	guint i;

	(void)argument; (void)error;
	if (item == NULL)
		return TRUE;
	profiles = launch_library_list_profiles(tui->library, launch_item_get_id(item));
	for (i = 0; i < g_list_model_get_n_items(profiles); i++)
	{
		g_autoptr(LaunchProfile) profile = g_list_model_get_item(profiles, i);

		g_ptr_array_add(candidates, launch_candidate_new(launch_profile_get_id(profile), launch_profile_get_name(profile),
		                                                 launch_profile_get_is_default(profile) ? "default" : NULL));
	}
	read_minibuffer(tui, "launch-with-profile", "Profile: ", g_steal_pointer(&candidates), TRUE);
	return TRUE;
}

COMMAND(cmd_stop)
{
	Tui *tui = TUI(user_data);
	LaunchItem *item = selected_item(tui);
	LaunchSession *session;

	(void)argument;
	if (item == NULL)
		return TRUE;
	session = launch_service_find_session(tui->service, launch_item_get_id(item));
	if (session == NULL)
	{
		echo(tui, "Not running here");
		return TRUE;
	}
	return launch_service_stop(tui->service, session, FALSE, error);
}

COMMAND(cmd_open)
{
	Tui *tui = TUI(user_data);

	(void)argument; (void)error;
	tui->expanded = !tui->expanded && selected_item(tui) != NULL;
	/* a show's or album's page lists its episodes or tracks: start now */
	if (tui->expanded && launch_media_manager_owns_item(launch_app_get_media(tui->app), selected_item(tui)))
		load_media(tui, selected_item(tui));
	return TRUE;
}

COMMAND(cmd_back)
{
	Tui *tui = TUI(user_data);

	(void)argument; (void)error;
	if (tui->expanded || tui->bindings)
	{
		tui->expanded = FALSE;
		tui->bindings = FALSE;
	}
	else if (*tui->search != '\0')
		set_search(tui, "");
	else if (tui->view != VIEW_LIBRARY)
		set_view(tui, VIEW_LIBRARY, NULL, "Library");
	return TRUE;
}

static void
item_candidates(
	Tui       *tui,
	GPtrArray *candidates
){
	GListModel *model = G_LIST_MODEL(tui->library);
	guint i;

	for (i = 0; i < g_list_model_get_n_items(model); i++)
	{
		g_autoptr(LaunchItem) item = g_list_model_get_item(model, i);

		g_ptr_array_add(candidates, launch_candidate_new(launch_item_get_id(item), launch_item_get_title(item),
		                                                 launch_item_get_provider(item)));
	}
}

COMMAND(cmd_find)
{
	g_autoptr(GPtrArray) candidates = new_candidates();

	(void)argument; (void)error;
	item_candidates(TUI(user_data), candidates);
	read_minibuffer(TUI(user_data), "find-item", "Find: ", g_steal_pointer(&candidates), TRUE);
	return TRUE;
}

COMMAND(cmd_execute)
{
	Tui *tui = TUI(user_data);
	g_auto(GStrv) names = launch_commands_list(tui->commands);
	g_autoptr(GPtrArray) candidates = new_candidates();
	guint i;

	(void)argument; (void)error;
	for (i = 0; names[i] != NULL; i++)
	{
		g_autofree gchar *keys = launch_keymap_where_is(tui->keymap, LAUNCH_KEYMAP_NORMAL, names[i]);

		g_ptr_array_add(candidates, launch_candidate_new(names[i], names[i], keys));
	}
	read_minibuffer(tui, "execute-command", "M-x ", g_steal_pointer(&candidates), TRUE);
	return TRUE;
}

COMMAND(cmd_search)
{
	(void)argument; (void)error;
	TUI(user_data)->searching = TRUE;
	return TRUE;
}

COMMAND(cmd_switch)
{
	Tui *tui = TUI(user_data);
	g_autoptr(GPtrArray) candidates = new_candidates();
	g_auto(GStrv) tags = launch_library_list_tags(tui->library);
	GListModel *collections = launch_library_get_collections(tui->library);
	GListModel *providers = launch_provider_registry_list(launch_service_get_providers(tui->service));
	guint i;

	(void)argument; (void)error;
	g_ptr_array_add(candidates, launch_candidate_new("view:library", "Library", "view"));
	g_ptr_array_add(candidates, launch_candidate_new("view:favorites", "Favorites", "view"));
	g_ptr_array_add(candidates, launch_candidate_new("view:recent", "Recently played", "view"));
	g_ptr_array_add(candidates, launch_candidate_new("view:running", "Running", "view"));
	/* media servers and their libraries */
	{
		LaunchMediaManager *media = launch_app_get_media(tui->app);
		g_autoptr(GPtrArray) servers = launch_media_manager_list_servers(media, NULL);
		guint s;

		for (s = 0; s < servers->len; s++)
		{
			LaunchMediaServer *server = g_ptr_array_index(servers, s);
			g_autoptr(GPtrArray) libraries = launch_media_manager_list_libraries(media, server->id);
			g_autofree gchar *id = g_strdup_printf("server:%s", server->id);
			guint l;

			g_ptr_array_add(candidates, launch_candidate_new(id, server->name, server->backend));
			for (l = 0; l < libraries->len; l++)
			{
				LaunchMediaLibrary *library = g_ptr_array_index(libraries, l);
				g_autofree gchar *target = g_strdup_printf("library:%s:%s", server->id, library->id);
				g_autofree gchar *label = g_strdup_printf("%s / %s", server->name, library->name);

				g_ptr_array_add(candidates, launch_candidate_new(target, label, "library"));
			}
		}
	}
	for (i = 0; i < g_list_model_get_n_items(collections); i++)
	{
		g_autoptr(LaunchCollection) c = g_list_model_get_item(collections, i);
		g_autofree gchar *id = g_strdup_printf("collection:%s", launch_collection_get_id(c));

		g_ptr_array_add(candidates, launch_candidate_new(id, launch_collection_get_name(c),
		                                                 launch_collection_is_smart(c) ? "smart collection"
		                                                                               : "collection"));
	}
	for (i = 0; i < g_list_model_get_n_items(providers); i++)
	{
		g_autoptr(LaunchProvider) provider = g_list_model_get_item(providers, i);
		g_autofree gchar *id = g_strdup_printf("provider:%s", launch_provider_get_id(provider));

		g_ptr_array_add(candidates, launch_candidate_new(id, launch_provider_get_name(provider), "provider"));
	}
	for (i = 0; tags[i] != NULL; i++)
	{
		g_autofree gchar *id = g_strdup_printf("tag:%s", tags[i]);
		g_autofree gchar *label = g_strdup_printf("#%s", tags[i]);

		g_ptr_array_add(candidates, launch_candidate_new(id, label, "tag"));
	}
	read_minibuffer(tui, "switch-collection", "View: ", g_steal_pointer(&candidates), TRUE);
	return TRUE;
}

/* "view:favorites", "tag:rpg", "collection:ID", "provider:steam" */
static void
switch_to(
	Tui         *tui,
	const gchar *target
){
	if (g_strcmp0(target, "view:favorites") == 0)
		set_view(tui, VIEW_FAVORITES, NULL, "Favorites");
	else if (g_strcmp0(target, "view:recent") == 0)
		set_view(tui, VIEW_RECENT, NULL, "Recently played");
	else if (g_strcmp0(target, "view:running") == 0)
		set_view(tui, VIEW_RUNNING, NULL, "Running");
	else if (g_strcmp0(target, "view:continue") == 0)
		set_view(tui, VIEW_CONTINUE, NULL, "Continue watching");
	else if (g_str_has_prefix(target, "tag:"))
	{
		g_autofree gchar *title = g_strdup_printf("#%s", target + 4);

		set_view(tui, VIEW_TAG, target + 4, title);
	}
	else if (g_str_has_prefix(target, "collection:"))
	{
		LaunchCollection *c = launch_library_get_collection(tui->library, target + 11);

		set_view(tui, VIEW_COLLECTION, target + 11, c != NULL ? launch_collection_get_name(c) : "Collection");
	}
	else if (g_str_has_prefix(target, "provider:"))
	{
		LaunchProvider *p = launch_provider_registry_lookup(launch_service_get_providers(tui->service), target + 9);

		set_view(tui, VIEW_PROVIDER, target + 9, p != NULL ? launch_provider_get_name(p) : target + 9);
	}
	else if (g_str_has_prefix(target, "server:"))
	{
		g_autoptr(LaunchMediaServer) server = launch_media_manager_find_server(launch_app_get_media(tui->app),
		                                                                       target + 7);

		set_view(tui, VIEW_SERVER, server != NULL ? server->id : target + 7,
		         server != NULL ? server->name : "Media server");
	}
	else if (g_str_has_prefix(target, "library:") && strchr(target + 8, ':') != NULL)
	{
		const gchar *rest = target + strlen("library:");
		const gchar *colon = strchr(rest, ':');
		g_autofree gchar *server_id = g_strndup(rest, (gsize)(colon - rest));
		LaunchMediaManager *media = launch_app_get_media(tui->app);
		g_autoptr(LaunchMediaServer) server = launch_media_manager_find_server(media, server_id);
		g_autoptr(LaunchMediaLibrary) library = launch_media_manager_find_library(media, server_id, colon + 1);
		g_autofree gchar *arg = NULL;
		g_autofree gchar *title = NULL;

		/* by id or name: the view keeps the ids */
		arg = g_strdup_printf("%s:%s", server != NULL ? server->id : server_id,
		                      library != NULL ? library->id : colon + 1);
		title = g_strdup_printf("%s / %s", server != NULL ? server->name : server_id,
		                        library != NULL ? library->name : colon + 1);
		set_view(tui, VIEW_MEDIA_LIBRARY, arg, title);
	}
	else
		set_view(tui, VIEW_LIBRARY, NULL, "Library");
}

/* the views in order, for next-view / previous-view */
static void
cycle_view(
	Tui  *tui,
	gint  step
){
	g_autoptr(GPtrArray) targets = g_ptr_array_new_with_free_func(g_free);
	g_auto(GStrv) tags = launch_library_list_tags(tui->library);
	GListModel *collections = launch_library_get_collections(tui->library);
	g_autofree gchar *current = NULL;
	guint i;
	gint at = 0;

	g_ptr_array_add(targets, g_strdup("view:library"));
	g_ptr_array_add(targets, g_strdup("view:favorites"));
	g_ptr_array_add(targets, g_strdup("view:recent"));
	g_ptr_array_add(targets, g_strdup("view:running"));
	{
		g_autoptr(GPtrArray) servers = launch_media_manager_list_servers(launch_app_get_media(tui->app), NULL);

		if (servers->len > 0)
			g_ptr_array_add(targets, g_strdup("view:continue"));
	}
	for (i = 0; i < g_list_model_get_n_items(collections); i++)
	{
		g_autoptr(LaunchCollection) c = g_list_model_get_item(collections, i);

		g_ptr_array_add(targets, g_strdup_printf("collection:%s", launch_collection_get_id(c)));
	}
	for (i = 0; tags[i] != NULL; i++)
		g_ptr_array_add(targets, g_strdup_printf("tag:%s", tags[i]));
	switch (tui->view)
	{
	case VIEW_FAVORITES: current = g_strdup("view:favorites"); break;
	case VIEW_RECENT: current = g_strdup("view:recent"); break;
	case VIEW_RUNNING: current = g_strdup("view:running"); break;
	case VIEW_CONTINUE: current = g_strdup("view:continue"); break;
	case VIEW_COLLECTION: current = g_strdup_printf("collection:%s", tui->view_arg); break;
	case VIEW_TAG: current = g_strdup_printf("tag:%s", tui->view_arg); break;
	case VIEW_LIBRARY:
	case VIEW_QUERY:
	case VIEW_PROVIDER:
	case VIEW_SERVER:
	case VIEW_MEDIA_LIBRARY:
	default: current = g_strdup("view:library"); break;
	}
	for (i = 0; i < targets->len; i++)
	{
		if (g_strcmp0(g_ptr_array_index(targets, i), current) == 0)
			at = (gint)i;
	}
	at = ((at + step) % (gint)targets->len + (gint)targets->len) % (gint)targets->len;
	switch_to(tui, g_ptr_array_index(targets, at));
}

COMMAND(cmd_library) { (void)argument; (void)error; switch_to(TUI(user_data), "view:library"); return TRUE; }
COMMAND(cmd_favorites) { (void)argument; (void)error; switch_to(TUI(user_data), "view:favorites"); return TRUE; }
COMMAND(cmd_recent) { (void)argument; (void)error; switch_to(TUI(user_data), "view:recent"); return TRUE; }
COMMAND(cmd_continue) { (void)argument; (void)error; switch_to(TUI(user_data), "view:continue"); return TRUE; }

/* play-episode: the selected show's episodes (or album's tracks) to choose from */
COMMAND(cmd_play_episode)
{
	Tui *tui = TUI(user_data);
	LaunchItem *item = selected_item(tui);
	g_autoptr(GPtrArray) candidates = NULL;
	guint i;

	(void)argument; (void)error;
	if (item == NULL || !launch_media_manager_owns_item(launch_app_get_media(tui->app), item))
	{
		echo(tui, "Not a show or album on a media server");
		return TRUE;
	}
	load_media(tui, item);
	if (tui->media_children == NULL || tui->media_seasons != NULL)
	{
		echo(tui, "Loading episodes… (try again)");
		return TRUE;
	}
	candidates = g_ptr_array_new_with_free_func((GDestroyNotify)launch_candidate_free);
	for (i = 0; i < tui->media_children->len; i++)
	{
		LaunchMediaEntry *e = g_ptr_array_index(tui->media_children, i);
		g_autofree gchar *label = launch_media_entry_get_label(e);

		if (e->kind == LAUNCH_MEDIA_ENTRY_SEASON)
			continue;
		g_ptr_array_add(candidates, launch_candidate_new(e->ref, label,
		                                                 e->played ? "watched" : (e->position > 0 ? "in progress" : NULL)));
	}
	read_minibuffer(tui, "play-episode", "Play: ", g_steal_pointer(&candidates), TRUE);
	return TRUE;
}

static void
on_watched_set(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GError) error = NULL;
	Tui *tui = user_data;
	gboolean ok;

	ok = launch_media_manager_set_played_finish(LAUNCH_MEDIA_MANAGER(source), result, &error);
	if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		return;
	tui->media_pending--;
	echo(tui, ok ? "Updated on the server" : error->message);
	g_clear_pointer(&tui->media_for, g_free);
	tui_refilter(tui);
}

/* toggle-watched: marks the selected media item watched, or unwatched */
COMMAND(cmd_toggle_watched)
{
	Tui *tui = TUI(user_data);
	LaunchItem *item = selected_item(tui);
	g_autofree gchar *played = NULL;

	(void)argument; (void)error;
	if (item == NULL || !launch_media_manager_owns_item(launch_app_get_media(tui->app), item))
	{
		echo(tui, "Not on a media server");
		return TRUE;
	}
	played = launch_library_get_metadata(tui->library, launch_item_get_id(item), "media_played");
	tui->media_pending++;
	launch_media_manager_set_played_async(launch_app_get_media(tui->app), item, NULL, g_strcmp0(played, "true") != 0,
	                                      tui->cancellable, on_watched_set, tui);
	return TRUE;
}
COMMAND(cmd_running) { (void)argument; (void)error; switch_to(TUI(user_data), "view:running"); return TRUE; }
COMMAND(cmd_next_view) { (void)argument; (void)error; cycle_view(TUI(user_data), 1); return TRUE; }
COMMAND(cmd_previous_view) { (void)argument; (void)error; cycle_view(TUI(user_data), -1); return TRUE; }

COMMAND(cmd_toggle_favorite)
{
	Tui *tui = TUI(user_data);
	LaunchItem *item = selected_item(tui);

	(void)argument;
	if (item == NULL)
		return TRUE;
	launch_item_set_favorite(item, !launch_item_get_favorite(item));
	return launch_library_save_item(tui->library, item, error);
}

COMMAND(cmd_toggle_hidden)
{
	Tui *tui = TUI(user_data);
	LaunchItem *item = selected_item(tui);

	(void)argument;
	if (item == NULL)
		return TRUE;
	launch_item_set_hidden(item, !launch_item_get_hidden(item));
	return launch_library_save_item(tui->library, item, error);
}

COMMAND(cmd_tag)
{
	Tui *tui = TUI(user_data);
	g_auto(GStrv) tags = launch_library_list_tags(tui->library);
	g_autoptr(GPtrArray) candidates = new_candidates();
	guint i;

	(void)argument; (void)error;
	if (selected_item(tui) == NULL)
		return TRUE;
	for (i = 0; tags[i] != NULL; i++)
		g_ptr_array_add(candidates, launch_candidate_new(tags[i], tags[i],
		                                                 launch_item_has_tag(selected_item(tui), tags[i]) ? "remove"
		                                                                                                 : NULL));
	read_minibuffer(tui, "tag-item", "Tag (again removes): ", g_steal_pointer(&candidates), FALSE);
	return TRUE;
}

COMMAND(cmd_note)
{
	(void)argument; (void)error;
	if (selected_item(TUI(user_data)) != NULL)
		read_minibuffer(TUI(user_data), "add-note", "Note: ", NULL, FALSE);
	return TRUE;
}

COMMAND(cmd_link)
{
	(void)argument; (void)error;
	if (selected_item(TUI(user_data)) != NULL)
		read_minibuffer(TUI(user_data), "add-link", "Link URL: ", NULL, FALSE);
	return TRUE;
}

COMMAND(cmd_query)
{
	(void)argument; (void)error;
	read_minibuffer(TUI(user_data), "query", "LQL: items | ", NULL, FALSE);
	return TRUE;
}

COMMAND(cmd_new_collection)
{
	(void)argument; (void)error;
	read_minibuffer(TUI(user_data), "new-collection", "New collection: ", NULL, FALSE);
	return TRUE;
}

COMMAND(cmd_add_to_collection)
{
	Tui *tui = TUI(user_data);
	GListModel *collections = launch_library_get_collections(tui->library);
	g_autoptr(GPtrArray) candidates = new_candidates();
	guint i;

	(void)argument; (void)error;
	for (i = 0; i < g_list_model_get_n_items(collections); i++)
	{
		g_autoptr(LaunchCollection) c = g_list_model_get_item(collections, i);

		if (!launch_collection_is_smart(c))
			g_ptr_array_add(candidates, launch_candidate_new(launch_collection_get_id(c), launch_collection_get_name(c),
			                                                 NULL));
	}
	if (selected_item(tui) != NULL)
		read_minibuffer(tui, "add-to-collection", "Add to: ", g_steal_pointer(&candidates), TRUE);
	return TRUE;
}

static void
on_scanned(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	Tui *tui = user_data;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *text = NULL;
	guint added = 0;
	guint updated = 0;

	if (!launch_service_scan_finish(LAUNCH_SERVICE(source), result, &added, &updated, &error))
		text = g_strdup_printf("Scan failed: %s", error->message);
	else
		text = g_strdup_printf("Scan: %u new, %u updated", added, updated);
	echo(tui, text);
}

COMMAND(cmd_scan)
{
	(void)argument; (void)error;
	echo(TUI(user_data), "Scanning…");
	launch_service_scan_async(TUI(user_data)->service, NULL, NULL, on_scanned, user_data);
	return TRUE;
}

static void
on_fetched(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *text = NULL;
	guint changes = 0;

	if (!launch_service_fetch_metadata_finish(LAUNCH_SERVICE(source), result, &changes, NULL, &error))
		text = g_strdup_printf("Metadata: %s", error->message);
	else if (changes == 0)
		text = g_strdup("No new metadata found");
	else
		text = g_strdup_printf("Fetched %u new detail%s", changes, changes == 1 ? "" : "s");
	echo(user_data, text);
}

COMMAND(cmd_fetch)
{
	Tui *tui = TUI(user_data);
	LaunchItem *item = selected_item(tui);

	(void)argument; (void)error;
	if (item == NULL)
		return TRUE;
	echo(tui, "Fetching metadata…");
	launch_service_fetch_metadata_async(tui->service, item, NULL, FALSE, NULL, on_fetched, tui);
	return TRUE;
}

COMMAND(cmd_refresh)
{
	(void)argument; (void)error;
	tui_refilter(TUI(user_data));
	return TRUE;
}

COMMAND(cmd_bindings)
{
	(void)argument; (void)error;
	TUI(user_data)->bindings = !TUI(user_data)->bindings;
	return TRUE;
}

COMMAND(cmd_next_theme)
{
	Tui *tui = TUI(user_data);

	(void)argument;
	if (!launch_config_set_string(tui->config, "ui.theme", launch_theme_next(tui->config->ui.theme), error))
		return FALSE;
	load_palette(tui);
	echo(tui, tui->config->ui.theme);
	return TRUE;
}

/* random-item: something to play from the rows on show, the never played first */
COMMAND(cmd_random)
{
	Tui *tui = TUI(user_data);
	g_autoptr(GListStore) from = g_list_store_new(LAUNCH_TYPE_ITEM);
	g_autoptr(LaunchItem) picked = NULL;
	g_autofree gchar *text = NULL;
	guint i;

	(void)argument; (void)error;
	for (i = 0; i < tui->rows->len; i++)
		g_list_store_append(from, g_ptr_array_index(tui->rows, i));
	picked = launch_library_pick_random(tui->library, G_LIST_MODEL(from), TRUE);
	if (picked == NULL)
	{
		echo(tui, "Nothing here to pick from");
		return TRUE;
	}
	for (i = 0; i < tui->rows->len; i++)
		if (g_ptr_array_index(tui->rows, i) == (gpointer)picked)
			tui->selected = i;
	text = g_strdup_printf("How about %s? (RET launches it)", launch_item_get_title(picked));
	echo(tui, text);
	tui_queue_redraw(tui);
	return TRUE;
}

COMMAND(cmd_not_here)
{
	(void)argument; (void)error;
	echo(TUI(user_data), "Only in the GTK client");
	return TRUE;
}

/* the marked items, or the selected one when none is marked */
static GPtrArray *
target_items(
	Tui *tui
){
	GPtrArray *items = g_ptr_array_new_with_free_func(g_object_unref);
	GListModel *model = G_LIST_MODEL(tui->library);
	guint i;

	for (i = 0; i < g_list_model_get_n_items(model) && g_hash_table_size(tui->marks) > 0; i++)
	{
		g_autoptr(LaunchItem) item = g_list_model_get_item(model, i);

		if (g_hash_table_contains(tui->marks, launch_item_get_id(item)))
			g_ptr_array_add(items, g_object_ref(item));
	}
	if (items->len == 0 && selected_item(tui) != NULL)
		g_ptr_array_add(items, g_object_ref(selected_item(tui)));
	return items;
}

COMMAND(cmd_toggle_mark)
{
	Tui *tui = TUI(user_data);
	LaunchItem *item = selected_item(tui);

	(void)argument; (void)error;
	if (item == NULL)
		return TRUE;
	if (!g_hash_table_remove(tui->marks, launch_item_get_id(item)))
		g_hash_table_add(tui->marks, g_strdup(launch_item_get_id(item)));
	move(tui, 1);
	return TRUE;
}

COMMAND(cmd_clear_marks)
{
	(void)argument; (void)error;
	g_hash_table_remove_all(TUI(user_data)->marks);
	return TRUE;
}

static void
on_tui_backed_up(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	Tui *tui = user_data;
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) results = launch_saves_backup_finish(LAUNCH_SAVES(source), result, &error);
	guint made = 0;
	guint none = 0;
	guint i;

	if (results == NULL)
	{
		echo(tui, error->message);
		return;
	}
	for (i = 0; i < results->len; i++)
	{
		LaunchSaveResult *r = g_ptr_array_index(results, i);

		made += r->status == LAUNCH_SAVE_CREATED;
		none += r->status == LAUNCH_SAVE_NO_SAVES;
		if (r->status == LAUNCH_SAVE_FAILED)
		{
			g_autofree gchar *text = g_strdup_printf("%s: %s", r->title, r->message);

			echo(tui, text);
			return;
		}
	}
	{
		g_autofree gchar *text = g_strdup_printf("Backed up %u game%s%s", made, made == 1 ? "" : "s",
		                                         none > 0 ? " (some had no saves)" : "");

		echo(tui, text);
	}
	/* the page lists backups: show the new one */
	g_clear_pointer(&tui->saves_for, g_free);
	tui_queue_redraw(tui);
}

COMMAND(cmd_backup_saves)
{
	Tui *tui = TUI(user_data);
	g_autoptr(GPtrArray) items = target_items(tui);

	(void)argument; (void)error;
	if (items->len == 0)
		return TRUE;
	echo(tui, "Backing up saves…");
	launch_saves_backup_async(launch_app_get_saves(tui->app), items, "manual", LAUNCH_SAVES_NONE, NULL,
	                          on_tui_backed_up, tui);
	g_hash_table_remove_all(tui->marks);
	return TRUE;
}

COMMAND(cmd_restore_saves)
{
	Tui *tui = TUI(user_data);
	g_autoptr(GPtrArray) items = target_items(tui);
	g_autoptr(GPtrArray) answers = new_candidates();
	g_autofree gchar *prompt = NULL;

	(void)argument; (void)error;
	if (items->len == 0)
		return TRUE;
	prompt = items->len == 1
	         ? g_strdup_printf("Restore the newest backup of %s (current saves are backed up first)? ",
	                           launch_item_get_title(g_ptr_array_index(items, 0)))
	         : g_strdup_printf("Restore the newest backups of %u games (current saves are backed up first)? ", items->len);
	g_ptr_array_add(answers, launch_candidate_new("no", "no", NULL));
	g_ptr_array_add(answers, launch_candidate_new("yes", "yes", NULL));
	read_minibuffer(tui, "restore-saves", prompt, g_steal_pointer(&answers), TRUE);
	return TRUE;
}

COMMAND(cmd_quit)
{
	(void)argument; (void)error;
	g_main_loop_quit(TUI(user_data)->loop);
	return TRUE;
}

static void
register_commands(
	Tui *tui
){
	static const struct { const gchar *name; const gchar *description; LaunchCommandFunc func; } table[] = {
		{ "item-up", "Select the previous item", cmd_up },
		{ "item-down", "Select the next item", cmd_down },
		{ "item-left", "Select the previous item", cmd_up },
		{ "item-right", "Select the next item", cmd_down },
		{ "page-up", "A page up", cmd_page_up },
		{ "page-down", "A page down", cmd_page_down },
		{ "first-item", "Select the first item", cmd_first },
		{ "last-item", "Select the last item", cmd_last },
		{ "launch-item", "Launch the selected item", cmd_launch },
		{ "launch-with-profile", "Launch the selected item with a profile", cmd_launch_with_profile },
		{ "stop-session", "Stop the selected item's session", cmd_stop },
		{ "open-item", "Show or hide the selected item's page", cmd_open },
		{ "go-back", "Go back", cmd_back },
		{ "find-item", "Find an item by name", cmd_find },
		{ "execute-command", "Run a command by name", cmd_execute },
		{ "focus-search", "Search the library (| for LQL)", cmd_search },
		{ "switch-collection", "Show a view, collection, provider or tag", cmd_switch },
		{ "show-library", "Show the whole library", cmd_library },
		{ "show-favorites", "Show favourites", cmd_favorites },
		{ "show-recent", "Show recently played", cmd_recent },
		{ "show-running", "Show running items", cmd_running },
		{ "show-continue", "Show what to continue watching (media servers)", cmd_continue },
		{ "play-episode", "Play an episode or track of the selected show or album", cmd_play_episode },
		{ "toggle-watched", "Mark the selected media item watched or unwatched", cmd_toggle_watched },
		{ "next-view", "Show the next view, collection or tag", cmd_next_view },
		{ "previous-view", "Show the previous view, collection or tag", cmd_previous_view },
		{ "toggle-favorite", "Mark or unmark the selected item as a favourite", cmd_toggle_favorite },
		{ "toggle-hidden", "Hide or show the selected item", cmd_toggle_hidden },
		{ "tag-item", "Add or remove a tag", cmd_tag },
		{ "add-note", "Add a note to the selected item", cmd_note },
		{ "add-link", "Add a link to the selected item", cmd_link },
		{ "query", "Show the items an LQL query returns", cmd_query },
		{ "new-collection", "Create a collection", cmd_new_collection },
		{ "add-to-collection", "Add the selected item to a collection", cmd_add_to_collection },
		{ "scan-library", "Scan providers for new items", cmd_scan },
		{ "fetch-metadata", "Fetch metadata and artwork", cmd_fetch },
		{ "refresh", "Reload the library", cmd_refresh },
		{ "describe-bindings", "List commands and their keys", cmd_bindings },
		{ "next-theme", "Switch to the next colour theme", cmd_next_theme },
		{ "random-item", "Pick something to play (the backlog and the never played first)", cmd_random },
		{ "add-item", "Only in the GTK client (librelaunch add)", cmd_not_here },
		{ "edit-item", "Only in the GTK client (librelaunch edit)", cmd_not_here },
		{ "remove-item", "Only in the GTK client (librelaunch remove)", cmd_not_here },
		{ "item-menu", "Only in the GTK client", cmd_not_here },
		{ "toggle-view", "Only in the GTK client", cmd_not_here },
		{ "toggle-sidebar", "Only in the GTK client", cmd_not_here },
		{ "zoom-in", "Only in the GTK client", cmd_not_here },
		{ "zoom-out", "Only in the GTK client", cmd_not_here },
		{ "preferences", "Only in the GTK client (edit config.yaml)", cmd_not_here },
		{ "toggle-mark", "Mark or unmark the selected item (for backup-saves, restore-saves)", cmd_toggle_mark },
		{ "clear-marks", "Unmark every item", cmd_clear_marks },
		{ "backup-saves", "Back up the saves of the marked items (or the selected one)", cmd_backup_saves },
		{ "restore-saves", "Restore the newest save backup of the marked items (or the selected one)",
		  cmd_restore_saves },
		{ "quit", "Quit", cmd_quit }
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(table); i++)
		launch_commands_register(tui->commands, table[i].name, table[i].description, table[i].func, tui, NULL);
	/* terminal keys the profiles leave free */
	launch_keymap_bind(tui->keymap, LAUNCH_KEYMAP_NORMAL, "<next>", "page-down");
	launch_keymap_bind(tui->keymap, LAUNCH_KEYMAP_NORMAL, "<prior>", "page-up");
	launch_keymap_bind(tui->keymap, LAUNCH_KEYMAP_NORMAL, "<home>", "first-item");
	launch_keymap_bind(tui->keymap, LAUNCH_KEYMAP_NORMAL, "<end>", "last-item");
	launch_keymap_bind(tui->keymap, LAUNCH_KEYMAP_NORMAL, "?", "describe-bindings");
	launch_keymap_bind(tui->keymap, LAUNCH_KEYMAP_NORMAL,
	                   launch_keymap_get_profile(tui->keymap) == LAUNCH_KEYMAP_EMACS ? "M-m" : "m", "toggle-mark");
	launch_keymap_bind(tui->keymap, LAUNCH_KEYMAP_NORMAL,
	                   launch_keymap_get_profile(tui->keymap) == LAUNCH_KEYMAP_EMACS ? "M-M" : "M", "clear-marks");
	if (launch_keymap_get_profile(tui->keymap) != LAUNCH_KEYMAP_EMACS)
	{
		launch_keymap_bind(tui->keymap, LAUNCH_KEYMAP_NORMAL, "C-d", "page-down");
		launch_keymap_bind(tui->keymap, LAUNCH_KEYMAP_NORMAL, "C-u", "page-up");
		launch_keymap_bind(tui->keymap, LAUNCH_KEYMAP_NORMAL, "Z Z", "quit");
	}
	else
	{
		launch_keymap_bind(tui->keymap, LAUNCH_KEYMAP_NORMAL, "C-v", "page-down");
		launch_keymap_bind(tui->keymap, LAUNCH_KEYMAP_NORMAL, "M-v", "page-up");
	}
}

/* what the minibuffer returned */
static void
on_accepted(
	LaunchMinibuffer *minibuffer,
	const gchar      *purpose,
	const gchar      *value,
	gpointer          user_data
){
	Tui *tui = user_data;
	LaunchItem *item = selected_item(tui);
	g_autoptr(GError) error = NULL;
	gboolean ok = TRUE;

	(void)minibuffer;
	if (g_strcmp0(purpose, "find-item") == 0)
	{
		LaunchItem *found = launch_library_get_item_by_id(tui->library, value);
		guint i;

		if (found != NULL && !g_ptr_array_find(tui->rows, found, NULL))
		{
			set_search(tui, "");
			set_view(tui, VIEW_LIBRARY, NULL, "Library");
		}
		for (i = 0; found != NULL && i < tui->rows->len; i++)
		{
			if (g_ptr_array_index(tui->rows, i) == found)
				tui->selected = i;
		}
	}
	else if (g_strcmp0(purpose, "execute-command") == 0)
		run_command(tui, value, NULL);
	else if (g_strcmp0(purpose, "switch-collection") == 0)
		switch_to(tui, value);
	else if (g_strcmp0(purpose, "launch-with-profile") == 0 && item != NULL)
		ok = launch_item(tui, item, value, &error);
	else if (g_strcmp0(purpose, "tag-item") == 0 && item != NULL && *value != '\0')
		ok = launch_item_has_tag(item, value)
		     ? launch_library_remove_tag(tui->library, launch_item_get_id(item), value, &error)
		     : launch_library_add_tag(tui->library, launch_item_get_id(item), value, &error);
	else if (g_strcmp0(purpose, "add-note") == 0 && item != NULL && *value != '\0')
	{
		g_autoptr(LaunchNote) note = launch_library_add_note(tui->library, launch_item_get_id(item), value, &error);

		ok = note != NULL;
		if (ok)
			echo(tui, "Note added");
	}
	else if (g_strcmp0(purpose, "add-link") == 0 && item != NULL && *value != '\0')
	{
		g_autoptr(LaunchLink) link = launch_library_add_link(tui->library, launch_item_get_id(item), value, NULL, NULL,
		                                                     &error);

		ok = link != NULL;
		if (ok)
			echo(tui, "Link added");
	}
	else if (g_strcmp0(purpose, "query") == 0 && *value != '\0')
	{
		g_autofree gchar *query = g_strdup_printf("items | %s", value);

		set_view(tui, VIEW_QUERY, query, value);
	}
	else if (g_strcmp0(purpose, "new-collection") == 0 && *value != '\0')
	{
		g_autoptr(LaunchCollection) c = launch_collection_new(value, NULL);

		ok = launch_library_save_collection(tui->library, c, &error);
	}
	else if (g_strcmp0(purpose, "restore-saves") == 0 && g_strcmp0(value, "yes") == 0)
	{
		g_autoptr(GPtrArray) items = target_items(tui);
		guint restored = 0;
		guint n;

		for (n = 0; n < items->len; n++)
		{
			g_autoptr(GError) local = NULL;

			if (launch_saves_restore(launch_app_get_saves(tui->app), g_ptr_array_index(items, n), 0, TRUE, NULL, &local))
				restored++;
			else
			{
				g_autofree gchar *text = g_strdup_printf("%s: %s",
				                                         launch_item_get_title(g_ptr_array_index(items, n)), local->message);

				echo(tui, text);
			}
		}
		if (restored == items->len)
		{
			g_autofree gchar *text = g_strdup_printf("Restored %u game%s (the previous saves were backed up)", restored,
			                                         restored == 1 ? "" : "s");

			echo(tui, text);
		}
		g_hash_table_remove_all(tui->marks);
		g_clear_pointer(&tui->saves_for, g_free);
	}
	else if (g_strcmp0(purpose, "play-episode") == 0 && item != NULL)
		ok = play_media(tui, item, value, &error);
	else if (g_strcmp0(purpose, "add-to-collection") == 0 && item != NULL)
		ok = launch_library_add_to_collection(tui->library, value, launch_item_get_id(item), &error);
	if (!ok)
		echo(tui, error->message);
	tui_queue_redraw(tui);
}

static void
on_minibuffer_changed(
	LaunchMinibuffer *minibuffer,
	gpointer          user_data
){
	(void)minibuffer;
	tui_queue_redraw(user_data);
}

/* -- the library and sessions changing ------------------------------------- */

static void
on_items_changed(
	GListModel *model,
	guint       position,
	guint       removed,
	guint       added,
	gpointer    user_data
){
	(void)model;
	(void)position;
	(void)removed;
	(void)added;
	tui_refilter(user_data);
}

static void
on_item_changed(
	LaunchLibrary *library,
	LaunchItem    *item,
	gpointer       user_data
){
	(void)library;
	(void)item;
	tui_refilter(user_data);
}

static void
on_session(
	LaunchService *service,
	LaunchSession *session,
	gpointer       user_data
){
	Tui *tui = user_data;

	(void)service;
	if (launch_session_get_state(session) != LAUNCH_SESSION_RUNNING && launch_session_get_item(session) != NULL)
	{
		g_autofree gchar *text = g_strdup_printf("%s exited (%d)", launch_item_get_title(launch_session_get_item(session)),
		                                         launch_session_get_exit_status(session));

		echo(tui, text);
	}
	tui_refilter(tui);
}

static void
on_gamepad_command(
	LaunchGamepad *gamepad,
	const gchar   *command,
	const gchar   *button,
	gpointer       user_data
){
	Tui *tui = user_data;

	(void)gamepad;
	if (launch_minibuffer_is_active(tui->minibuffer))
	{
		if (g_strcmp0(button, "dpad-up") == 0)
			tui_handle_key(tui, "C-p", 0);
		else if (g_strcmp0(button, "dpad-down") == 0)
			tui_handle_key(tui, "C-n", 0);
		else if (g_strcmp0(button, "south") == 0)
			tui_handle_key(tui, "RET", 0);
		else if (g_strcmp0(button, "east") == 0)
			tui_handle_key(tui, "C-g", 0);
		return;
	}
	run_command(tui, command, NULL);
}

static gboolean
on_quit_signal(
	gpointer user_data
){
	g_main_loop_quit(((Tui *)user_data)->loop);
	return G_SOURCE_CONTINUE;
}

static gboolean
on_winch(
	gpointer user_data
){
	Tui *tui = user_data;

	read_size(tui);
	if (tui->interactive)
		write_all(tui->out_fd, "\033[2J", 4);
	tui_queue_redraw(tui);
	return G_SOURCE_CONTINUE;
}

/* the running timers tick once a second */
static gboolean
on_tick(
	gpointer user_data
){
	Tui *tui = user_data;

	if (g_list_model_get_n_items(launch_service_get_sessions(tui->service)) > 0)
		tui_queue_redraw(tui);
	return G_SOURCE_CONTINUE;
}

/* -- the frontend ------------------------------------------------------------ */

#define LAUNCH_TYPE_TUI_FRONTEND (launch_tui_frontend_get_type ())
G_DECLARE_FINAL_TYPE(LaunchTuiFrontend, launch_tui_frontend, LAUNCH, TUI_FRONTEND, LaunchFrontend)

struct _LaunchTuiFrontend
{
	LaunchFrontend parent_instance;
};

G_DEFINE_FINAL_TYPE(LaunchTuiFrontend, launch_tui_frontend, LAUNCH_TYPE_FRONTEND)

static const gchar *
tui_get_name(
	LaunchFrontend *frontend
){
	(void)frontend;
	return "tui";
}

static const gchar *
tui_get_description(
	LaunchFrontend *frontend
){
	(void)frontend;
	return "the library in a terminal: keys, mouse, minibuffer, gamepad";
}

static gboolean
tui_get_explicit_only(
	LaunchFrontend *frontend
){
	(void)frontend;
	return TRUE;
}

static gboolean
tui_is_available(
	LaunchFrontend  *frontend,
	GError         **error
){
	(void)frontend;
	if (!isatty(STDIN_FILENO) && g_getenv("LAUNCH_TUI_SNAPSHOT") == NULL)
	{
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_SUPPORTED, "the terminal UI needs a terminal");
		return FALSE;
	}
	return TRUE;
}

static void
tui_free(
	Tui *tui
){
	g_signal_handlers_disconnect_by_data(tui->library, tui);
	g_signal_handlers_disconnect_by_data(tui->service, tui);
	if (tui->gamepad != NULL)
	{
		g_signal_handlers_disconnect_by_data(tui->gamepad, tui);
		launch_gamepad_stop(tui->gamepad);
	}
	g_clear_object(&tui->gamepad);
	g_clear_handle_id(&tui->esc_timeout, g_source_remove);
	g_clear_handle_id(&tui->redraw_source, g_source_remove);
	g_clear_handle_id(&tui->echo_timeout, g_source_remove);
	g_clear_object(&tui->keymap);
	g_clear_object(&tui->commands);
	g_clear_object(&tui->minibuffer);
	g_clear_pointer(&tui->loop, g_main_loop_unref);
	g_ptr_array_unref(tui->rows);
	g_string_free(tui->input, TRUE);
	g_clear_pointer(&tui->view_ids, g_hash_table_unref);
	g_clear_pointer(&tui->search_ids, g_hash_table_unref);
	g_free(tui->view_arg);
	g_free(tui->view_title);
	g_free(tui->search);
	g_free(tui->search_error);
	g_free(tui->echo);
	g_free(tui->snapshot);
	g_hash_table_unref(tui->marks);
	g_cancellable_cancel(tui->cancellable);
	g_object_unref(tui->cancellable);
	g_free(tui->saves_for);
	g_clear_pointer(&tui->save_paths, g_ptr_array_unref);
	g_clear_pointer(&tui->continue_order, g_hash_table_unref);
	g_clear_pointer(&tui->continue_entries, g_hash_table_unref);
	g_free(tui->media_for);
	g_clear_pointer(&tui->media_children, g_ptr_array_unref);
	g_clear_pointer(&tui->media_seasons, g_hash_table_unref);
	g_free(tui->media_error);
	g_free(tui);
}

static gint
tui_run(
	LaunchFrontend  *frontend,
	LaunchApp       *app,
	gint             argc,
	gchar          **argv
){
	g_autoptr(GError) error = NULL;
	Tui *tui;
	gint profile;
	guint i;
	guint sources[4];
	gint status;

	(void)frontend;
	(void)argc;
	(void)argv;
	if (!launch_app_startup(app, &error))
	{
		g_printerr("librelaunch: %s\n", error->message);
		return 1;
	}
	tui = g_new0(Tui, 1);
	tui->app = app;
	tui->config = launch_app_get_config(app);
	tui->library = launch_app_get_library(app);
	tui->service = launch_app_get_service(app);
	tui->in_fd = STDIN_FILENO;
	tui->out_fd = STDOUT_FILENO;
	tui->interactive = isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
	tui->snapshot = g_strdup(g_getenv("LAUNCH_TUI_SNAPSHOT"));
	tui->rows = g_ptr_array_new_with_free_func(g_object_unref);
	tui->marks = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	tui->cancellable = g_cancellable_new();
	tui->input = g_string_new(NULL);
	tui->search = g_strdup("");
	tui->view_title = g_strdup("Library");
	tui->width = 100;
	tui->height = 30;
	if (tui->interactive)
		read_size(tui);
	else if (g_getenv("LAUNCH_TUI_SIZE") != NULL)
		sscanf(g_getenv("LAUNCH_TUI_SIZE"), "%dx%d", &tui->width, &tui->height);
	tui->width = MAX(tui->width, 40);
	tui->height = MAX(tui->height, 10);
	load_palette(tui);

	/* keys, commands and the minibuffer, as in the GTK window */
	profile = LAUNCH_KEYMAP_DOOM;
	launch_enum_from_nick(LAUNCH_TYPE_KEYMAP_PROFILE, tui->config->keys.profile, &profile);
	tui->keymap = launch_keymap_new(profile);
	for (i = 0; tui->config->keys.bindings[i] != NULL; i++)
	{
		g_autoptr(GError) local = NULL;

		if (!launch_keymap_bind_from_string(tui->keymap, tui->config->keys.bindings[i], &local))
			g_warning("%s", local->message);
	}
	tui->commands = launch_commands_new();
	register_commands(tui);
	tui->minibuffer = launch_minibuffer_new();
	g_signal_connect(tui->minibuffer, "accepted", G_CALLBACK(on_accepted), tui);
	g_signal_connect(tui->minibuffer, "changed", G_CALLBACK(on_minibuffer_changed), tui);
	g_signal_connect(tui->library, "items-changed", G_CALLBACK(on_items_changed), tui);
	g_signal_connect(tui->library, "item-changed", G_CALLBACK(on_item_changed), tui);
	g_signal_connect(tui->service, "session-started", G_CALLBACK(on_session), tui);
	g_signal_connect(tui->service, "session-ended", G_CALLBACK(on_session), tui);
	if (tui->interactive && tui->config->gamepad.enabled)
	{
		tui->gamepad = launch_gamepad_new();
		launch_gamepad_set_bindings(tui->gamepad, (const gchar * const *)tui->config->gamepad.bindings);
		launch_gamepad_set_deadzone(tui->gamepad, tui->config->gamepad.deadzone);
		g_signal_connect(tui->gamepad, "command", G_CALLBACK(on_gamepad_command), tui);
		launch_gamepad_start(tui->gamepad, NULL);
	}
	tui->loop = g_main_loop_new(NULL, FALSE);
	tui_refilter(tui);

	if (tui->interactive && !terminal_enter(tui))
	{
		g_printerr("librelaunch: cannot put the terminal in raw mode\n");
		tui_free(tui);
		return 1;
	}
	if (!tui->interactive && tui->snapshot == NULL)
	{
		g_printerr("librelaunch: the terminal UI needs a terminal\n");
		tui_free(tui);
		return 1;
	}
	g_unix_set_fd_nonblocking(tui->in_fd, TRUE, NULL);
	tui->input_source = g_unix_fd_add(tui->in_fd, G_IO_IN | G_IO_HUP | G_IO_ERR, on_input, tui);
	sources[0] = g_unix_signal_add(SIGINT, on_quit_signal, tui);
	sources[1] = g_unix_signal_add(SIGTERM, on_quit_signal, tui);
	sources[2] = g_unix_signal_add(SIGWINCH, on_winch, tui);
	sources[3] = g_timeout_add_seconds(1, on_tick, tui);
	tui_redraw(tui);

	g_main_loop_run(tui->loop);
	/* a scripted run waits for media requests it started (the frame shows them) */
	if (tui->snapshot != NULL)
	{
		gint64 until = g_get_monotonic_time() + 15 * G_USEC_PER_SEC;

		/* a frame first: what it shows starts its requests */
		g_string_free(render(tui, FALSE), TRUE);

		while (tui->media_pending > 0 && g_get_monotonic_time() < until)
			g_main_context_iteration(NULL, TRUE);
	}

	for (i = 0; i < G_N_ELEMENTS(sources); i++)
		g_source_remove(sources[i]);
	g_clear_handle_id(&tui->input_source, g_source_remove);
	terminal_leave(tui);
	g_unix_set_fd_nonblocking(tui->in_fd, FALSE, NULL);
	status = 0;
	if (tui->snapshot != NULL)
	{
		g_autoptr(GString) frame = render(tui, FALSE);

		if (!g_file_set_contents(tui->snapshot, frame->str, (gssize)frame->len, &error))
		{
			g_printerr("librelaunch: %s\n", error->message);
			status = 1;
		}
	}
	tui_free(tui);
	return status;
}

static void
launch_tui_frontend_class_init(
	LaunchTuiFrontendClass *klass
){
	LaunchFrontendClass *frontend_class = LAUNCH_FRONTEND_CLASS(klass);

	frontend_class->get_name = tui_get_name;
	frontend_class->get_description = tui_get_description;
	frontend_class->get_explicit_only = tui_get_explicit_only;
	frontend_class->is_available = tui_is_available;
	frontend_class->run = tui_run;
}

static void
launch_tui_frontend_init(
	LaunchTuiFrontend *self
){
	(void)self;
}

/**
 * launch_tui_frontend_new:
 *
 * Returns: (transfer full): the terminal frontend
 */
LaunchFrontend *
launch_tui_frontend_new(
	void
){
	return g_object_new(LAUNCH_TYPE_TUI_FRONTEND, NULL);
}
