/* test-library.c - LaunchLibrary: items, records, search, conflicts
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include <sqlite3.h>
#include "launch-test-util.h"

typedef struct
{
	gchar         *dir;
	gchar         *path;
	LaunchLibrary *library;
} Fixture;

static void
fixture_setup(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;

	(void)data;
	f->dir = launch_test_tmpdir();
	f->path = g_build_filename(f->dir, "library.db", NULL);
	f->library = launch_library_open(f->path, &error);
	g_assert_no_error(error);
	g_assert_nonnull(f->library);
}

static void
fixture_teardown(
	Fixture       *f,
	gconstpointer  data
){
	(void)data;
	g_clear_object(&f->library);
	launch_test_rmdir(f->dir);
	g_free(f->dir);
	g_free(f->path);
}

/* adds a path item and returns the canonical object (borrowed) */
static LaunchItem *
add(
	LaunchLibrary *library,
	const gchar   *title,
	const gchar   *ref
){
	g_autoptr(LaunchItem) item = NULL;
	g_autoptr(GError) error = NULL;

	item = launch_item_new(title, LAUNCH_ITEM_KIND_GAME, "path", ref);
	g_assert_true(launch_library_add_item(library, item, NULL, &error));
	g_assert_no_error(error);
	return launch_library_get_item_by_id(library, launch_item_get_id(item));
}

/* counts items-changed emissions */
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
	(*(guint *)user_data)++;
}

/* items get ids, timestamps and a default profile; the model is sorted */
static void
test_add_and_model(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(LaunchProfile) profile = NULL;
	g_autoptr(GError) error = NULL;
	LaunchItem *witcher;
	LaunchItem *alpha;
	LaunchItem *zork;
	guint changes;

	(void)data;
	changes = 0;
	g_signal_connect(f->library, "items-changed", G_CALLBACK(on_items_changed), &changes);
	zork = add(f->library, "Zork", "/games/zork");
	witcher = add(f->library, "The Witcher 3", "/games/w3");
	alpha = add(f->library, "Alpha Centauri", "/games/ac");
	g_assert_cmpuint(changes, ==, 3);

	g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(f->library)), ==, 3);
	{
		g_autoptr(LaunchItem) first = g_list_model_get_item(G_LIST_MODEL(f->library), 0);
		g_autoptr(LaunchItem) second = g_list_model_get_item(G_LIST_MODEL(f->library), 1);

		g_assert_true(first == alpha);
		g_assert_true(second == witcher); /* sorted as "witcher 3" */
	}
	g_assert_cmpstr(launch_item_get_sort_title(witcher), ==, "witcher 3");
	g_assert_nonnull(launch_item_get_id(zork));
	g_assert_cmpint(launch_item_get_version(zork), ==, 1);
	g_assert_cmpint(launch_item_get_added(zork), >, 0);

	profile = launch_library_get_default_profile(f->library, launch_item_get_id(zork));
	g_assert_nonnull(profile);
	g_assert_cmpstr(launch_profile_get_name(profile), ==, "Default");
	g_assert_true(launch_profile_get_is_default(profile));

	/* (provider, provider_ref) is unique */
	{
		g_autoptr(LaunchItem) dup = launch_item_new("Zork again", LAUNCH_ITEM_KIND_GAME, "path", "/games/zork");

		g_assert_false(launch_library_add_item(f->library, dup, NULL, &error));
		g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFLICT);
		g_clear_error(&error);
		g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(f->library)), ==, 3);
	}
	g_assert_true(launch_library_find_item(f->library, "path", "/games/ac") == alpha);

	/* empty titles are refused */
	{
		g_autoptr(LaunchItem) bad = launch_item_new("", LAUNCH_ITEM_KIND_APP, "path", NULL);

		g_assert_false(launch_library_add_item(f->library, bad, NULL, &error));
		g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
	}
}

/* saves persist, re-sort the model, and survive a reopen */
static void
test_save_and_reopen(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchLibrary) again = NULL;
	LaunchItem *item;
	LaunchItem *reloaded;

	(void)data;
	item = add(f->library, "Quake", "/games/quake");
	add(f->library, "Doom", "/games/doom");

	launch_item_set_title(item, "Aaa Quake");
	launch_item_set_favorite(item, TRUE);
	launch_item_set_rating(item, 99); /* clamped */
	launch_item_set_status(item, LAUNCH_ITEM_STATUS_PLAYING);
	g_assert_true(launch_library_save_item(f->library, item, &error));
	g_assert_no_error(error);
	g_assert_cmpint(launch_item_get_version(item), ==, 2);
	g_assert_true(launch_item_is_user_field(item, "title"));
	{
		g_autoptr(LaunchItem) first = g_list_model_get_item(G_LIST_MODEL(f->library), 0);

		g_assert_true(first == item);
	}

	again = launch_library_open(f->path, &error);
	g_assert_no_error(error);
	reloaded = launch_library_find_item(again, "path", "/games/quake");
	g_assert_nonnull(reloaded);
	g_assert_cmpstr(launch_item_get_title(reloaded), ==, "Aaa Quake");
	g_assert_true(launch_item_get_favorite(reloaded));
	g_assert_cmpuint(launch_item_get_rating(reloaded), ==, LAUNCH_ITEM_RATING_MAX);
	g_assert_cmpint(launch_item_get_status(reloaded), ==, LAUNCH_ITEM_STATUS_PLAYING);
	g_assert_true(g_strv_contains(launch_item_get_user_fields(reloaded), "title"));
}

/* two processes editing the same item: the second save is a conflict */
static void
test_optimistic_conflict(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchLibrary) other = NULL;
	LaunchItem *mine;
	LaunchItem *theirs;

	(void)data;
	mine = add(f->library, "Thief", "/games/thief");
	other = launch_library_open(f->path, &error);
	g_assert_no_error(error);
	theirs = launch_library_get_item_by_id(other, launch_item_get_id(mine));

	launch_item_set_description(theirs, "edited by the CLI");
	g_assert_true(launch_library_save_item(other, theirs, &error));

	launch_item_set_description(mine, "edited by the GUI");
	g_assert_false(launch_library_save_item(f->library, mine, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFLICT);
	/* the losing side now shows the winner's value */
	g_assert_cmpstr(launch_item_get_description(mine), ==, "edited by the CLI");
	g_clear_error(&error);

	/* and can edit again from there */
	launch_item_set_description(mine, "second try");
	g_assert_true(launch_library_save_item(f->library, mine, &error));
	g_assert_no_error(error);

	/* reload_if_changed picks the change up on the other side */
	g_assert_true(launch_library_reload_if_changed(other, &error));
	g_assert_cmpstr(launch_item_get_description(theirs), ==, "second try");
}

/* one items-changed emission */
typedef struct
{
	guint position;
	guint removed;
	guint added;
} Change;

static void
on_items_changed_record(
	GListModel *model,
	guint       position,
	guint       removed,
	guint       added,
	gpointer    user_data
){
	Change change;

	(void)model;
	change.position = position;
	change.removed = removed;
	change.added = added;
	g_array_append_val((GArray *)user_data, change);
}

static void
on_item_count(
	LaunchLibrary *library,
	LaunchItem    *item,
	gpointer       user_data
){
	(void)library;
	(void)item;
	(*(guint *)user_data)++;
}

static void
assert_change(
	GArray *changes,
	guint   index,
	guint   position,
	guint   removed,
	guint   added
){
	Change *change;

	g_assert_cmpuint(index, <, changes->len);
	change = &g_array_index(changes, Change, index);
	g_assert_cmpuint(change->position, ==, position);
	g_assert_cmpuint(change->removed, ==, removed);
	g_assert_cmpuint(change->added, ==, added);
}

static const gchar *
title_at(
	LaunchLibrary *library,
	guint          position
){
	g_autoptr(LaunchItem) item = g_list_model_get_item(G_LIST_MODEL(library), position);

	return launch_item_get_title(item);
}

/* another process's writes reach the model as the rows they touched (a
 * window re-sorts only those), with item signals; a row that moved falls
 * back to a whole replacement; the provider index follows every change */
static void
test_outside_reload(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchLibrary) other = NULL;
	g_autoptr(GArray) changes = g_array_new(FALSE, FALSE, sizeof(Change));
	LaunchItem *alpha;
	LaunchItem *charlie;
	LaunchItem *delta;
	LaunchItem *theirs;
	guint n_added = 0;
	guint n_removed = 0;
	guint n_changed = 0;
	gint64 version = 0;

	(void)data;
	alpha = add(f->library, "Alpha", "/games/alpha");
	charlie = add(f->library, "Charlie", "/games/charlie");
	delta = add(f->library, "Delta", "/games/delta");
	g_assert_false(launch_library_is_stale(f->library, NULL));
	other = launch_library_open(f->path, &error);
	g_assert_no_error(error);

	/* the other process: one row added, one removed, one edited in place */
	add(other, "Bravo", "/games/bravo");
	g_assert_true(launch_library_remove_item(other, launch_item_get_id(delta), &error));
	theirs = launch_library_get_item_by_id(other, launch_item_get_id(charlie));
	launch_item_set_favorite(theirs, TRUE);
	g_assert_true(launch_library_save_item(other, theirs, &error));
	g_assert_no_error(error);

	g_assert_true(launch_library_is_stale(f->library, &version));
	g_assert_cmpint(version, !=, 0);
	g_signal_connect(f->library, "items-changed", G_CALLBACK(on_items_changed_record), changes);
	g_signal_connect(f->library, "item-added", G_CALLBACK(on_item_count), &n_added);
	g_signal_connect(f->library, "item-removed", G_CALLBACK(on_item_count), &n_removed);
	g_signal_connect(f->library, "item-changed", G_CALLBACK(on_item_count), &n_changed);
	g_assert_true(launch_library_reload_if_changed(f->library, &error));
	g_assert_no_error(error);
	g_assert_false(launch_library_is_stale(f->library, NULL));

	/* Delta went (position 2), Bravo came (position 1), Charlie changed
	 * where it is now (position 2): never the whole model */
	g_assert_cmpuint(changes->len, ==, 3);
	assert_change(changes, 0, 2, 1, 0);
	assert_change(changes, 1, 1, 0, 1);
	assert_change(changes, 2, 2, 1, 1);
	g_assert_cmpuint(n_added, ==, 1);
	g_assert_cmpuint(n_removed, ==, 1);
	g_assert_cmpuint(n_changed, ==, 1);
	g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(f->library)), ==, 3);
	g_assert_cmpstr(title_at(f->library, 0), ==, "Alpha");
	g_assert_cmpstr(title_at(f->library, 1), ==, "Bravo");
	g_assert_cmpstr(title_at(f->library, 2), ==, "Charlie");
	/* the same objects, updated in place */
	g_assert_true(launch_library_find_item(f->library, "path", "/games/charlie") == charlie);
	g_assert_true(launch_item_get_favorite(charlie));
	g_assert_nonnull(launch_library_find_item(f->library, "path", "/games/bravo"));
	g_assert_null(launch_library_find_item(f->library, "path", "/games/delta"));

	/* nothing written: nothing announced */
	g_array_set_size(changes, 0);
	g_assert_true(launch_library_reload_if_changed(f->library, &error));
	g_assert_cmpuint(changes->len, ==, 0);

	/* a rename moves a row: announced as a whole replacement, still right */
	theirs = launch_library_get_item_by_id(other, launch_item_get_id(alpha));
	launch_item_set_title(theirs, "Zulu");
	g_assert_true(launch_library_save_item(other, theirs, &error));
	g_assert_true(launch_library_reload_if_changed(f->library, &error));
	g_assert_cmpuint(changes->len, ==, 1);
	assert_change(changes, 0, 0, 3, 3);
	g_assert_cmpstr(title_at(f->library, 0), ==, "Bravo");
	g_assert_cmpstr(title_at(f->library, 2), ==, "Zulu");
	g_assert_true(launch_library_find_item(f->library, "path", "/games/alpha") == alpha);
	g_assert_cmpuint(n_changed, ==, 2);
}

/* one records-changed emission: "ITEM-ID what" */
static void
on_records_record(
	LaunchLibrary *library,
	const gchar   *item_id,
	const gchar   *what,
	gpointer       user_data
){
	(void)library;
	g_ptr_array_add(user_data, g_strdup_printf("%s %s", item_id, what));
}

static gboolean
has_line(
	GPtrArray   *lines,
	const gchar *line
){
	guint i;

	for (i = 0; i < lines->len; i++)
	{
		if (g_strcmp0(g_ptr_array_index(lines, i), line) == 0)
			return TRUE;
	}
	return FALSE;
}

/* artwork and metadata another process wrote (a CLI scan attaching
 * covers) arrive as records-changed after the reload, so views redraw */
static void
test_outside_records(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchLibrary) other = NULL;
	g_autoptr(GPtrArray) lines = g_ptr_array_new_with_free_func(g_free);
	g_autofree gchar *artwork_line = NULL;
	g_autofree gchar *metadata_line = NULL;
	LaunchItem *alpha;
	LaunchItem *bravo;

	(void)data;
	alpha = add(f->library, "Alpha", "/games/alpha");
	bravo = add(f->library, "Bravo", "/games/bravo");
	other = launch_library_open(f->path, &error);
	g_assert_no_error(error);
	g_signal_connect(f->library, "records-changed", G_CALLBACK(on_records_record), lines);

	g_assert_true(launch_library_set_artwork(other, launch_item_get_id(alpha), LAUNCH_ARTWORK_COVER, "/tmp/cover.jpg",
	                                         NULL, "steam", &error));
	g_assert_true(launch_library_set_metadata(other, launch_item_get_id(bravo), "year", "1998", "steam", &error));
	g_assert_true(launch_library_reload_if_changed(f->library, &error));
	g_assert_no_error(error);
	artwork_line = g_strdup_printf("%s artwork", launch_item_get_id(alpha));
	metadata_line = g_strdup_printf("%s metadata", launch_item_get_id(bravo));
	g_assert_true(has_line(lines, artwork_line));
	g_assert_true(has_line(lines, metadata_line));

	/* nothing written since: nothing announced */
	g_ptr_array_set_size(lines, 0);
	g_assert_true(launch_library_reload_if_changed(f->library, &error));
	g_assert_cmpuint(lines->len, ==, 0);
}

/* a copy can be edited and saved without touching the shared object */
static void
test_copy_edit(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(LaunchItem) copy = NULL;
	g_autoptr(GError) error = NULL;
	LaunchItem *item;

	(void)data;
	item = add(f->library, "Myst", "/games/myst");
	copy = launch_item_copy(item);
	launch_item_set_title(copy, "Riven");
	g_assert_cmpstr(launch_item_get_title(item), ==, "Myst");
	g_assert_true(launch_library_save_item(f->library, copy, &error));
	g_assert_cmpstr(launch_item_get_title(item), ==, "Riven");
	g_assert_cmpint(launch_item_get_version(item), ==, launch_item_get_version(copy));
}

/* tags normalize, show on the item, and unused tags disappear */
static void
test_tags(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_auto(GStrv) all = NULL;
	const gchar *tags[] = { " rpg ", "RPG", "", "open world", NULL };
	LaunchItem *item;

	(void)data;
	item = add(f->library, "Morrowind", "/games/mw");
	g_assert_true(launch_library_set_tags(f->library, launch_item_get_id(item), tags, &error));
	g_assert_no_error(error);
	g_assert_cmpuint(g_strv_length((gchar **)launch_item_get_tags(item)), ==, 2);
	g_assert_cmpstr(launch_item_get_tags(item)[0], ==, "open world");
	g_assert_true(launch_item_has_tag(item, "Rpg"));

	g_assert_true(launch_library_add_tag(f->library, launch_item_get_id(item), "favorite-ish", &error));
	g_assert_true(launch_library_remove_tag(f->library, launch_item_get_id(item), "RPG", &error));
	g_assert_false(launch_item_has_tag(item, "rpg"));
	all = launch_library_list_tags(f->library);
	g_assert_cmpuint(g_strv_length(all), ==, 2);
	g_assert_false(g_strv_contains((const gchar * const *)all, "rpg"));

	g_assert_false(launch_library_set_tags(f->library, "no-such-id", tags, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND);
}

/* full-text search over titles, descriptions, tags and notes */
static void
test_search(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GListModel) hits = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchNote) note = NULL;
	const gchar *tags[] = { "roguelike", NULL };
	LaunchItem *hades;
	LaunchItem *hl;

	(void)data;
	hl = add(f->library, "Half-Life 2", "/games/hl2");
	hades = add(f->library, "Hades", "/games/hades");
	add(f->library, "Celeste", "/games/celeste");
	g_assert_true(launch_library_set_tags(f->library, launch_item_get_id(hades), tags, &error));
	note = launch_library_add_note(f->library, launch_item_get_id(hl), "beat Nova Prospekt on hard", &error);
	g_assert_no_error(error);

	hits = launch_library_search(f->library, "half lif", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(g_list_model_get_n_items(hits), ==, 1);
	g_clear_object(&hits);

	hits = launch_library_search(f->library, "rogue", &error);
	g_assert_cmpuint(g_list_model_get_n_items(hits), ==, 1);
	g_clear_object(&hits);

	hits = launch_library_search(f->library, "prospekt", &error);
	g_assert_cmpuint(g_list_model_get_n_items(hits), ==, 1);
	g_clear_object(&hits);

	/* FTS syntax in the text is searched for, never interpreted */
	hits = launch_library_search(f->library, "\" OR NEAR( *", &error);
	g_assert_no_error(error);
	g_clear_object(&hits);

	hits = launch_library_search(f->library, "", &error);
	g_assert_cmpuint(g_list_model_get_n_items(hits), ==, 3);
}

/* profiles: validation, default handling, version conflicts */
static void
test_profiles(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(LaunchProfile) gamescope = NULL;
	g_autoptr(LaunchProfile) bad = NULL;
	g_autoptr(LaunchProfile) stale = NULL;
	g_autoptr(LaunchProfile) fresh = NULL;
	g_autoptr(LaunchProfile) found = NULL;
	g_autoptr(GListModel) profiles = NULL;
	g_autoptr(GError) error = NULL;
	const gchar *wrappers[] = { "gamemode", "gamescope -W 2560 -H 1440 -f", NULL };
	const gchar *env[] = { "DXVK_HUD=fps", NULL };
	const gchar *bad_env[] = { "NOEQUALS", NULL };
	LaunchItem *item;
	LaunchItem *emulator;
	const gchar *id;

	(void)data;
	item = add(f->library, "Elden Ring", "/games/er");
	emulator = add(f->library, "RetroArch", "/usr/bin/retroarch");
	id = launch_item_get_id(item);

	gamescope = launch_profile_new("gamescope 1440p");
	launch_profile_set_wrappers(gamescope, wrappers);
	launch_profile_set_env(gamescope, env);
	launch_profile_set_command(gamescope, "/games/er/start.sh --skip-intro 'with space'");
	g_assert_true(launch_library_save_profile(f->library, id, gamescope, &error));
	g_assert_no_error(error);
	g_assert_nonnull(launch_profile_get_id(gamescope));
	g_assert_false(launch_profile_get_is_default(gamescope));

	profiles = launch_library_list_profiles(f->library, id);
	g_assert_cmpuint(g_list_model_get_n_items(profiles), ==, 2);

	found = launch_library_find_profile(f->library, id, "GAMESCOPE 1440P", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(launch_profile_get_wrappers(found)[1], ==, "gamescope -W 2560 -H 1440 -f");
	g_assert_cmpstr(launch_profile_get_env(found)[0], ==, "DXVK_HUD=fps");

	/* invalid profiles are refused */
	bad = launch_profile_new("broken");
	launch_profile_set_command(bad, "unterminated 'quote");
	g_assert_false(launch_library_save_profile(f->library, id, bad, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
	g_clear_error(&error);
	launch_profile_set_command(bad, "");
	launch_profile_set_env(bad, bad_env);
	g_assert_false(launch_library_save_profile(f->library, id, bad, &error));
	g_clear_error(&error);
	launch_profile_set_env(bad, NULL);
	launch_profile_set_via_item(bad, id); /* itself */
	g_assert_false(launch_library_save_profile(f->library, id, bad, &error));
	g_clear_error(&error);
	launch_profile_set_via_item(bad, launch_item_get_id(emulator));
	g_assert_true(launch_library_save_profile(f->library, id, bad, &error));

	/* a stale copy loses */
	stale = launch_library_get_profile(f->library, launch_profile_get_id(gamescope));
	fresh = launch_library_get_profile(f->library, launch_profile_get_id(gamescope));
	launch_profile_set_name(fresh, "gamescope 4K");
	g_assert_true(launch_library_save_profile(f->library, id, fresh, &error));
	launch_profile_set_name(stale, "something else");
	g_assert_false(launch_library_save_profile(f->library, id, stale, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFLICT);
	g_clear_error(&error);

	/* default switching and removal */
	g_assert_true(launch_library_set_default_profile(f->library, launch_profile_get_id(fresh), &error));
	{
		g_autoptr(LaunchProfile) def = launch_library_get_default_profile(f->library, id);

		g_assert_cmpstr(launch_profile_get_id(def), ==, launch_profile_get_id(fresh));
	}
	g_assert_true(launch_library_remove_profile(f->library, launch_profile_get_id(fresh), &error));
	{
		g_autoptr(LaunchProfile) def = launch_library_get_default_profile(f->library, id);

		g_assert_nonnull(def);
		g_assert_true(launch_profile_get_is_default(def));
	}
	g_assert_true(launch_library_remove_profile(f->library, launch_profile_get_id(bad), &error));
	{
		g_autoptr(LaunchProfile) last = launch_library_get_default_profile(f->library, id);

		g_assert_false(launch_library_remove_profile(f->library, launch_profile_get_id(last), &error));
		g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
	}
}

/* records-changed is detailed by record kind */
static void
on_records(
	LaunchLibrary *library,
	const gchar   *item_id,
	const gchar   *what,
	gpointer       user_data
){
	(void)library;
	(void)item_id;
	g_ptr_array_add(user_data, g_strdup(what));
}

/* notes, links, metadata, artwork */
static void
test_records(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GPtrArray) events = NULL;
	g_autoptr(GPtrArray) notes = NULL;
	g_autoptr(GPtrArray) links = NULL;
	g_autoptr(GPtrArray) meta = NULL;
	g_autoptr(LaunchNote) note = NULL;
	g_autoptr(LaunchLink) link = NULL;
	g_autoptr(LaunchArtwork) art = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *dev = NULL;
	g_autofree gchar *id = NULL;
	LaunchItem *item;

	(void)data;
	item = add(f->library, "Outer Wilds", "/games/ow");
	/* a copy: the id string dies with the item when it is removed below */
	id = g_strdup(launch_item_get_id(item));
	events = g_ptr_array_new_with_free_func(g_free);
	g_signal_connect(f->library, "records-changed::notes", G_CALLBACK(on_records), events);

	note = launch_library_add_note(f->library, id, "* Ending\nfound the eye", &error);
	g_assert_no_error(error);
	g_assert_true(launch_library_update_note(f->library, note->id, "* Ending\nfinished", &error));
	notes = launch_library_list_notes(f->library, id);
	g_assert_cmpuint(notes->len, ==, 1);
	g_assert_cmpstr(((LaunchNote *)g_ptr_array_index(notes, 0))->text, ==, "* Ending\nfinished");
	g_assert_true(launch_library_remove_note(f->library, note->id, &error));
	g_assert_cmpuint(events->len, ==, 3);
	g_assert_null(launch_library_add_note(f->library, id, "", &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
	g_clear_error(&error);

	link = launch_library_add_link(f->library, id, "https://www.mobiusdigitalgames.com/", "official", "store", &error);
	g_assert_no_error(error);
	g_assert_null(launch_library_add_link(f->library, id, "javascript:alert(1)", NULL, NULL, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
	g_clear_error(&error);
	links = launch_library_list_links(f->library, id);
	g_assert_cmpuint(links->len, ==, 1);
	g_assert_cmpstr(((LaunchLink *)g_ptr_array_index(links, 0))->kind, ==, "store");

	/* a user value survives a source's update; a source replaces a source */
	g_assert_true(launch_library_set_metadata(f->library, id, "developer", "Mobius", NULL, &error));
	g_assert_true(launch_library_set_metadata(f->library, id, "developer", "Someone Else", "igdb", &error));
	dev = launch_library_get_metadata(f->library, id, "developer");
	g_assert_cmpstr(dev, ==, "Mobius");
	g_assert_true(launch_library_set_metadata(f->library, id, "genres", "adventure", "igdb", &error));
	g_assert_true(launch_library_set_metadata(f->library, id, "genres", "puzzle", "steam", &error));
	meta = launch_library_list_metadata(f->library, id);
	g_assert_cmpuint(meta->len, ==, 2);
	g_assert_cmpstr(((LaunchMetadataEntry *)g_ptr_array_index(meta, 1))->value, ==, "puzzle");
	g_assert_false(launch_library_set_metadata(f->library, id, "Bad Key!", "x", NULL, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
	g_clear_error(&error);

	g_assert_true(launch_library_set_artwork(f->library, id, LAUNCH_ARTWORK_COVER, "/tmp/cover.png", NULL,
	                                         "steam", &error));
	art = launch_library_get_artwork(f->library, id, LAUNCH_ARTWORK_COVER);
	g_assert_nonnull(art);
	g_assert_cmpstr(art->path, ==, "/tmp/cover.png");
	g_assert_cmpstr(art->source, ==, "steam");
	g_assert_null(launch_library_get_artwork(f->library, id, LAUNCH_ARTWORK_HERO));

	/* removing the item removes its records */
	g_assert_true(launch_library_remove_item(f->library, id, &error));
	g_assert_null(launch_library_get_item_by_id(f->library, id));
	g_clear_pointer(&links, g_ptr_array_unref);
	links = launch_library_list_links(f->library, id);
	g_assert_cmpuint(links->len, ==, 0);
}

/* manual and smart collections */
static void
test_collections(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(LaunchCollection) favs = NULL;
	g_autoptr(LaunchCollection) smart = NULL;
	g_autoptr(LaunchCollection) dup = NULL;
	g_autoptr(GListModel) members = NULL;
	g_autoptr(GError) error = NULL;
	LaunchItem *a;
	LaunchItem *b;

	(void)data;
	a = add(f->library, "Factorio", "/games/factorio");
	b = add(f->library, "Satisfactory", "/games/sat");

	favs = launch_collection_new("Factory games", NULL);
	g_assert_true(launch_library_save_collection(f->library, favs, &error));
	g_assert_nonnull(launch_collection_get_id(favs));
	g_assert_true(launch_library_add_to_collection(f->library, launch_collection_get_id(favs),
	                                               launch_item_get_id(b), &error));
	g_assert_true(launch_library_add_to_collection(f->library, launch_collection_get_id(favs),
	                                               launch_item_get_id(a), &error));
	members = launch_library_list_collection_items(f->library, launch_collection_get_id(favs), &error);
	g_assert_no_error(error);
	g_assert_cmpuint(g_list_model_get_n_items(members), ==, 2);
	{
		g_autoptr(LaunchItem) first = g_list_model_get_item(members, 0);
		g_assert_true(first == b); /* insertion order */
	}

	smart = launch_collection_new("Unplayed", "items | filter playtime == 0");
	g_assert_true(launch_library_save_collection(f->library, smart, &error));
	g_assert_true(launch_collection_is_smart(smart));
	g_assert_false(launch_library_add_to_collection(f->library, launch_collection_get_id(smart),
	                                                launch_item_get_id(a), &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
	g_clear_error(&error);

	dup = launch_collection_new("factory GAMES", NULL);
	g_assert_true(launch_library_get_collection(f->library, "Factory games") != NULL);
	g_assert_cmpuint(g_list_model_get_n_items(launch_library_get_collections(f->library)), ==, 2);
	launch_collection_set_name(dup, "Factory games");
	g_assert_false(launch_library_save_collection(f->library, dup, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFLICT);
	g_clear_error(&error);

	g_assert_true(launch_library_remove_collection(f->library, launch_collection_get_id(favs), &error));
	g_assert_cmpuint(g_list_model_get_n_items(launch_library_get_collections(f->library)), ==, 1);
	g_assert_nonnull(launch_library_get_item_by_id(f->library, launch_item_get_id(a)));
}

/* what people type resolves to one item or a clear error */
static void
test_lookup(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	LaunchItem *a;

	(void)data;
	a = add(f->library, "Portal", "/games/portal");
	add(f->library, "Portal", "/games/portal-copy");
	add(f->library, "Portal 2", "/games/portal2");

	g_assert_true(launch_library_lookup(f->library, launch_item_get_id(a), &error) == a);
	g_assert_null(launch_library_lookup(f->library, "portal", &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFLICT);
	g_assert_nonnull(strstr(error->message, "ambiguous"));
	g_clear_error(&error);
	g_assert_nonnull(launch_library_lookup(f->library, "PORTAL 2", &error));
	g_assert_null(launch_library_lookup(f->library, "Portal 3", &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND);
}

/* LaunchApp opens the configured database */
static void
test_app_startup(
	void
){
	g_autoptr(LaunchConfig) config = NULL;
	g_autoptr(LaunchApp) app = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *dir = NULL;
	g_autofree gchar *db = NULL;

	dir = launch_test_tmpdir();
	db = g_build_filename(dir, "sub", "lib.db", NULL);
	config = launch_config_new();
	g_assert_true(launch_config_set_string(config, "library.database", db, &error));
	app = launch_app_new(config);
	g_assert_null(launch_app_get_library(app));
	g_assert_true(launch_app_startup(app, &error));
	g_assert_no_error(error);
	g_assert_cmpstr(launch_library_get_path(launch_app_get_library(app)), ==, db);
	g_assert_true(g_file_test(db, G_FILE_TEST_EXISTS));
	g_assert_true(launch_app_startup(app, &error));
	g_clear_object(&app);
	launch_test_rmdir(dir);
}

/* plays @item once (a session begun and ended) */
static void
play(
	LaunchLibrary *library,
	LaunchItem    *item
){
	g_autoptr(GError) error = NULL;
	gint64 session;

	session = launch_library_begin_session(library, launch_item_get_id(item), NULL, NULL, 0, NULL, &error);
	g_assert_no_error(error);
	g_assert_true(launch_library_end_session(library, session, 0, &error));
	g_assert_no_error(error);
}

/*
 * recent: played items only, newest first, never hidden or media ones,
 * cut to the limit
 */
static void
test_recent(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GPtrArray) recent = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchItem) movie = NULL;
	LaunchItem *older;
	LaunchItem *newer;
	LaunchItem *hidden;
	LaunchItem *film;

	(void)data;
	older = add(f->library, "Older", "/bin/true");
	newer = add(f->library, "Newer", "/bin/false");
	hidden = add(f->library, "Hidden", "/bin/sh");
	add(f->library, "Never", "/bin/ls");
	movie = launch_item_new("Film", LAUNCH_ITEM_KIND_MOVIE, "jellyfin", "srv:1");
	g_assert_true(launch_library_add_item(f->library, movie, NULL, &error));
	film = launch_library_get_item_by_id(f->library, launch_item_get_id(movie));

	play(f->library, older);
	play(f->library, hidden);
	play(f->library, film);
	launch_item_set_hidden(hidden, TRUE);
	g_assert_true(launch_library_save_item(f->library, hidden, &error));
	/* last_played has whole seconds: the newer play is a second later */
	g_usleep(G_USEC_PER_SEC + 50000);
	play(f->library, newer);

	recent = launch_library_list_recent(f->library, 0);
	g_assert_cmpuint(recent->len, ==, 2);
	g_assert_true(g_ptr_array_index(recent, 0) == newer);
	g_assert_true(g_ptr_array_index(recent, 1) == older);
	g_clear_pointer(&recent, g_ptr_array_unref);
	recent = launch_library_list_recent(f->library, 1);
	g_assert_cmpuint(recent->len, ==, 1);
	g_assert_true(g_ptr_array_index(recent, 0) == newer);
}

/*
 * pick_random: the backlog first, then the never played, then anything;
 * never hidden; media only when nothing else; NULL from nothing
 */
static void
test_pick_random(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GListStore) empty = g_list_store_new(LAUNCH_TYPE_ITEM);
	g_autoptr(GListStore) only_media = g_list_store_new(LAUNCH_TYPE_ITEM);
	g_autoptr(LaunchItem) movie = NULL;
	g_autoptr(GError) error = NULL;
	LaunchItem *played;
	LaunchItem *fresh;
	LaunchItem *backlog;
	LaunchItem *hidden;
	guint i;

	(void)data;
	played = add(f->library, "Played", "/bin/true");
	fresh = add(f->library, "Fresh", "/bin/false");
	backlog = add(f->library, "Backlog", "/bin/sh");
	hidden = add(f->library, "Hidden", "/bin/ls");
	play(f->library, played);
	launch_item_set_status(backlog, LAUNCH_ITEM_STATUS_BACKLOG);
	g_assert_true(launch_library_save_item(f->library, backlog, &error));
	launch_item_set_hidden(hidden, TRUE);
	g_assert_true(launch_library_save_item(f->library, hidden, &error));

	g_random_set_seed(42);
	for (i = 0; i < 20; i++)
	{
		g_autoptr(LaunchItem) a = launch_library_pick_random(f->library, NULL, TRUE);
		g_autoptr(LaunchItem) b = NULL;

		g_assert_true(a == backlog);
		/* without the preference: anything but the hidden one */
		b = launch_library_pick_random(f->library, NULL, FALSE);
		g_assert_true(b == played || b == fresh || b == backlog);
	}

	/* the backlog played: the never played comes next, then anything */
	play(f->library, backlog);
	for (i = 0; i < 10; i++)
	{
		g_autoptr(LaunchItem) a = launch_library_pick_random(f->library, NULL, TRUE);

		g_assert_true(a == fresh);
	}
	play(f->library, fresh);
	for (i = 0; i < 10; i++)
	{
		g_autoptr(LaunchItem) a = launch_library_pick_random(f->library, NULL, TRUE);

		g_assert_true(a == played || a == fresh || a == backlog);
	}

	/* from a model; media only when nothing else is there */
	g_assert_null(launch_library_pick_random(f->library, G_LIST_MODEL(empty), TRUE));
	movie = launch_item_new("Film", LAUNCH_ITEM_KIND_MOVIE, "jellyfin", "srv:1");
	g_assert_true(launch_library_add_item(f->library, movie, NULL, &error));
	for (i = 0; i < 10; i++)
	{
		g_autoptr(LaunchItem) a = launch_library_pick_random(f->library, NULL, FALSE);

		g_assert_true(launch_item_get_kind(a) != LAUNCH_ITEM_KIND_MOVIE);
	}
	g_list_store_append(only_media, launch_library_get_item_by_id(f->library, launch_item_get_id(movie)));
	{
		g_autoptr(LaunchItem) a = launch_library_pick_random(f->library, G_LIST_MODEL(only_media), TRUE);

		g_assert_nonnull(a);
		g_assert_cmpint(launch_item_get_kind(a), ==, LAUNCH_ITEM_KIND_MOVIE);
	}
}

/* a session with fixed times, written as another process would */
static void
insert_session(
	Fixture     *f,
	LaunchItem  *item,
	gint64       started,
	gint64       ended
){
	sqlite3 *db = NULL;
	g_autofree gchar *sql = g_strdup_printf("INSERT INTO sessions (item_id, started_at, ended_at, exit_status) "
	                                        "VALUES ('%s', %" G_GINT64_FORMAT ", %" G_GINT64_FORMAT ", 0)",
	                                        launch_item_get_id(item), started, ended);

	g_assert_cmpint(sqlite3_open(f->path, &db), ==, SQLITE_OK);
	g_assert_cmpint(sqlite3_exec(db, sql, NULL, NULL, NULL), ==, SQLITE_OK);
	sqlite3_close(db);
}

/*
 * stats: ended sessions of the period only, summed per item (most
 * first), per week (every week, oldest first; a session in the week it
 * started) and per day; the org text carries the same
 */
static void
test_stats(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	g_autoptr(GDateTime) today = NULL;
	g_autoptr(GDateTime) monday = NULL;
	g_autoptr(LaunchStats) stats = NULL;
	g_autoptr(LaunchStats) copy = NULL;
	g_autofree gchar *monday_key = NULL;
	g_autofree gchar *org = NULL;
	LaunchStatsEntry *entry;
	LaunchItem *a;
	LaunchItem *b;
	gint64 m;

	(void)data;
	today = g_date_time_new_local(g_date_time_get_year(now), g_date_time_get_month(now),
	                              g_date_time_get_day_of_month(now), 0, 0, 0);
	monday = g_date_time_add_days(today, 1 - g_date_time_get_day_of_week(today));
	monday_key = g_date_time_format(monday, "%Y-%m-%d");
	m = g_date_time_to_unix(monday);
	a = add(f->library, "Alpha | Game", "/bin/true");
	b = add(f->library, "Beta", "/bin/false");

	insert_session(f, a, m + 3600, m + 3600 + 7200);                         /* this week, 2h */
	insert_session(f, a, m - 7 * 86400 + 3600, m - 7 * 86400 + 3600 + 1800); /* last week, 30m */
	insert_session(f, b, m + 7200, m + 7200 + 600);                          /* this week, 10m */
	insert_session(f, b, m + 9000, 0);                                       /* still running */
	insert_session(f, a, m - 20 * 7 * 86400, m - 20 * 7 * 86400 + 999);      /* before the period */

	stats = launch_library_get_stats(f->library, 12);
	g_assert_cmpint(stats->seconds, ==, 9600);
	g_assert_cmpuint(stats->sessions, ==, 3);
	g_assert_cmpuint(stats->days, ==, 2);
	g_assert_cmpuint(stats->items->len, ==, 2);
	entry = g_ptr_array_index(stats->items, 0);
	g_assert_cmpstr(entry->key, ==, launch_item_get_id(a));
	g_assert_cmpint(entry->seconds, ==, 9000);
	g_assert_cmpuint(entry->sessions, ==, 2);
	entry = g_ptr_array_index(stats->items, 1);
	g_assert_cmpstr(entry->key, ==, launch_item_get_id(b));
	g_assert_cmpint(entry->seconds, ==, 600);
	g_assert_cmpuint(stats->weeks->len, ==, 12);
	entry = g_ptr_array_index(stats->weeks, 11);
	g_assert_cmpstr(entry->key, ==, monday_key);
	g_assert_cmpint(entry->seconds, ==, 7800);
	g_assert_cmpuint(entry->sessions, ==, 2);
	entry = g_ptr_array_index(stats->weeks, 10);
	g_assert_cmpint(entry->seconds, ==, 1800);
	entry = g_ptr_array_index(stats->weeks, 0);
	g_assert_cmpint(entry->seconds, ==, 0);

	/* copies are deep */
	copy = launch_stats_copy(stats);
	g_assert_true(copy->items != stats->items);
	g_assert_cmpuint(copy->weeks->len, ==, 12);

	/* org: the summary, items by title ('|' kept out of the table), weeks */
	org = launch_stats_to_org(stats, f->library, 1);
	g_assert_true(g_str_has_prefix(org, "* Playtime ["));
	g_assert_nonnull(strstr(org, "2h 40m over 3 sessions on 2 days."));
	g_assert_nonnull(strstr(org, "| Alpha / Game | 2h 30m | 2 |"));
	g_assert_null(strstr(org, "| Beta |"));
	g_assert_nonnull(strstr(org, "| 2h 10m | 2 |"));

	/* one week: this one only */
	g_clear_pointer(&stats, launch_stats_free);
	stats = launch_library_get_stats(f->library, 1);
	g_assert_cmpuint(stats->weeks->len, ==, 1);
	g_assert_cmpint(stats->seconds, ==, 7800);
	g_assert_cmpint(stats->since, ==, m);
}

gint
main(
	gint    argc,
	gchar **argv
){
	g_test_init(&argc, &argv, NULL);
#define ADD(path, fn) g_test_add(path, Fixture, NULL, fixture_setup, fn, fixture_teardown)
	ADD("/library/add-and-model", test_add_and_model);
	ADD("/library/save-and-reopen", test_save_and_reopen);
	ADD("/library/optimistic-conflict", test_optimistic_conflict);
	ADD("/library/outside-reload", test_outside_reload);
	ADD("/library/outside-records", test_outside_records);
	ADD("/library/copy-edit", test_copy_edit);
	ADD("/library/tags", test_tags);
	ADD("/library/search", test_search);
	ADD("/library/profiles", test_profiles);
	ADD("/library/records", test_records);
	ADD("/library/collections", test_collections);
	ADD("/library/lookup", test_lookup);
	ADD("/library/recent", test_recent);
	ADD("/library/pick-random", test_pick_random);
	ADD("/library/stats", test_stats);
#undef ADD
	g_test_add_func("/library/app-startup", test_app_startup);
	return g_test_run();
}
