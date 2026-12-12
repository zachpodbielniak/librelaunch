/* test-query.c - LQL over the library, smart collections, export/import
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "launch-test-util.h"

/* a library with three tagged items; returns it */
static LaunchLibrary *
make_library(
	const gchar *path
){
	g_autoptr(GError) error = NULL;
	LaunchLibrary *library;
	const gchar *titles[] = { "Hades", "Celeste", "Krita" };
	const gchar *kinds[] = { "game", "game", "app" };
	guint i;

	library = launch_library_open(path, &error);
	g_assert_no_error(error);
	for (i = 0; i < G_N_ELEMENTS(titles); i++)
	{
		g_autoptr(LaunchItem) item = NULL;
		g_autofree gchar *ref = g_strdup_printf("/apps/%s", titles[i]);
		gint kind;

		g_assert_true(launch_enum_from_nick(LAUNCH_TYPE_ITEM_KIND, kinds[i], &kind));
		item = launch_item_new(titles[i], kind, LAUNCH_PROVIDER_PATH, ref);
		g_assert_true(launch_library_add_item(library, item, NULL, &error));
	}
	{
		const gchar *rogue[] = { "roguelike", "action", NULL };
		const gchar *plat[] = { "platformer", NULL };
		LaunchItem *hades = launch_library_lookup(library, "Hades", NULL);

		g_assert_true(launch_library_set_tags(library, launch_item_get_id(hades), rogue, &error));
		g_assert_true(launch_library_set_tags(library, launch_item_get_id(launch_library_lookup(library, "Celeste", NULL)),
		                                      plat, &error));
		launch_item_set_favorite(hades, TRUE);
		launch_item_set_rating(hades, 9);
		g_assert_true(launch_library_save_item(library, hades, &error));
	}
	return library;
}

static void
test_query_run(
	void
){
	g_autofree gchar *dir = NULL;
	g_autofree gchar *db = NULL;
	g_autoptr(LaunchLibrary) library = NULL;
	g_autoptr(LaunchQueryResult) result = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *json = NULL;
	g_autofree gchar *text = NULL;
	gint column;

	dir = launch_test_tmpdir();
	db = g_build_filename(dir, "lib.db", NULL);
	library = make_library(db);

	result = launch_query_run(library, "items | filter kind == \"game\" | fields title, rating | sort title", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(launch_query_result_get_n_rows(result), ==, 2);
	g_assert_cmpuint(launch_query_result_get_n_columns(result), ==, 2);
	g_assert_cmpstr(launch_query_result_get_column_name(result, 1), ==, "rating");
	text = launch_query_result_get_text(result, 0, 0);
	g_assert_cmpstr(text, ==, "Celeste");
	column = launch_query_result_find_column(result, "rating");
	g_assert_cmpint(column, ==, 1);
	g_assert_cmpint(launch_query_result_find_column(result, "nope"), ==, -1);

	json = launch_query_result_to_json(result);
	g_assert_nonnull(strstr(json, "\"rating\" : 9"));
	g_clear_object(&result);

	result = launch_query_run(library, "tags | sort name", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(launch_query_result_get_n_rows(result), ==, 3);
	g_clear_object(&result);

	/* syntax errors are reported, not crashes */
	g_assert_null(launch_query_run(library, "items | frobnicate", &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
	g_clear_error(&error);
	g_assert_null(launch_query_run(library, "", &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
	g_clear_object(&library);
	launch_test_rmdir(dir);
}

static void
test_smart_collection(
	void
){
	g_autofree gchar *dir = NULL;
	g_autofree gchar *db = NULL;
	g_autoptr(LaunchLibrary) library = NULL;
	g_autoptr(LaunchCollection) smart = NULL;
	g_autoptr(LaunchCollection) broken = NULL;
	g_autoptr(GListModel) items = NULL;
	g_autoptr(GError) error = NULL;

	dir = launch_test_tmpdir();
	db = g_build_filename(dir, "lib.db", NULL);
	library = make_library(db);

	smart = launch_collection_new("Roguelikes", "items | filter \"roguelike\" in tags");
	g_assert_true(launch_library_save_collection(library, smart, &error));
	items = launch_library_list_collection_items(library, launch_collection_get_id(smart), &error);
	g_assert_no_error(error);
	g_assert_cmpuint(g_list_model_get_n_items(items), ==, 1);
	{
		g_autoptr(LaunchItem) first = g_list_model_get_item(items, 0);

		g_assert_cmpstr(launch_item_get_title(first), ==, "Hades");
		/* the canonical object, not a copy */
		g_assert_true(first == launch_library_lookup(library, "Hades", NULL));
	}

	/* a query without ids cannot define a collection */
	broken = launch_collection_new("Broken", "tags | fields name");
	g_assert_true(launch_library_save_collection(library, broken, &error));
	g_assert_null(launch_library_list_collection_items(library, launch_collection_get_id(broken), &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
	g_clear_object(&library);
	launch_test_rmdir(dir);
}

/* export -> import into an empty library -> export again: same content;
 * importing twice adds nothing */
static void
test_export_import(
	void
){
	g_autofree gchar *dir = NULL;
	g_autofree gchar *db_a = NULL;
	g_autofree gchar *db_b = NULL;
	g_autoptr(LaunchLibrary) a = NULL;
	g_autoptr(LaunchLibrary) b = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchProfile) profile = NULL;
	g_autoptr(LaunchCollection) manual = NULL;
	g_autoptr(LaunchNote) note = NULL;
	g_autoptr(LaunchLink) link = NULL;
	g_autofree gchar *exported = NULL;
	g_autoptr(GListModel) members = NULL;
	const gchar *wrappers[] = { "gamemode", NULL };
	LaunchItem *hades;
	LaunchItem *copy;
	guint added;
	guint updated;

	dir = launch_test_tmpdir();
	db_a = g_build_filename(dir, "a.db", NULL);
	db_b = g_build_filename(dir, "b.db", NULL);
	a = make_library(db_a);
	hades = launch_library_lookup(a, "Hades", NULL);
	profile = launch_profile_new("fast");
	launch_profile_set_wrappers(profile, wrappers);
	g_assert_true(launch_library_save_profile(a, launch_item_get_id(hades), profile, &error));
	g_assert_true(launch_library_set_default_profile(a, launch_profile_get_id(profile), &error));
	note = launch_library_add_note(a, launch_item_get_id(hades), "* Run 12\nbeat Hades", &error);
	link = launch_library_add_link(a, launch_item_get_id(hades), "https://example.org/hades", "wiki", "wiki", &error);
	g_assert_true(launch_library_set_metadata(a, launch_item_get_id(hades), "developer", "Supergiant", NULL, &error));
	manual = launch_collection_new("Picks", NULL);
	g_assert_true(launch_library_save_collection(a, manual, &error));
	g_assert_true(launch_library_add_to_collection(a, launch_collection_get_id(manual), launch_item_get_id(hades),
	                                               &error));

	exported = launch_library_export(a, &error);
	g_assert_no_error(error);
	g_assert_nonnull(strstr(exported, "format: librelaunch-library"));

	b = launch_library_open(db_b, &error);
	g_assert_true(launch_library_import(b, exported, &added, &updated, &error));
	g_assert_no_error(error);
	g_assert_cmpuint(added, ==, 3);
	g_assert_cmpuint(updated, ==, 0);

	copy = launch_library_lookup(b, "Hades", NULL);
	g_assert_nonnull(copy);
	g_assert_true(launch_item_get_favorite(copy));
	g_assert_cmpuint(launch_item_get_rating(copy), ==, 9);
	g_assert_true(launch_item_has_tag(copy, "roguelike"));
	{
		g_autoptr(LaunchProfile) def = launch_library_get_default_profile(b, launch_item_get_id(copy));
		g_autoptr(GPtrArray) notes = launch_library_list_notes(b, launch_item_get_id(copy));
		g_autoptr(GPtrArray) links = launch_library_list_links(b, launch_item_get_id(copy));
		g_autofree gchar *dev = launch_library_get_metadata(b, launch_item_get_id(copy), "developer");

		g_assert_cmpstr(launch_profile_get_name(def), ==, "fast");
		g_assert_cmpstr(launch_profile_get_wrappers(def)[0], ==, "gamemode");
		g_assert_cmpuint(notes->len, ==, 1);
		g_assert_cmpuint(links->len, ==, 1);
		g_assert_cmpstr(dev, ==, "Supergiant");
	}
	members = launch_library_list_collection_items(b, launch_collection_get_id(launch_library_get_collection(b, "Picks")),
	                                               &error);
	g_assert_cmpuint(g_list_model_get_n_items(members), ==, 1);

	/* again: nothing new */
	g_assert_true(launch_library_import(b, exported, &added, &updated, &error));
	g_assert_cmpuint(added, ==, 0);
	{
		g_autoptr(GPtrArray) notes = launch_library_list_notes(b, launch_item_get_id(copy));
		g_autoptr(GListModel) profiles = launch_library_list_profiles(b, launch_item_get_id(copy));

		g_assert_cmpuint(notes->len, ==, 1);
		g_assert_cmpuint(g_list_model_get_n_items(profiles), ==, 2);
	}

	/* something that is not an export */
	g_assert_false(launch_library_import(b, "format: other\n", NULL, NULL, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
	g_clear_object(&a);
	g_clear_object(&b);
	launch_test_rmdir(dir);
}

gint
main(
	gint    argc,
	gchar **argv
){
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/query/run", test_query_run);
	g_test_add_func("/query/smart-collection", test_smart_collection);
	g_test_add_func("/query/export-import", test_export_import);
	return g_test_run();
}
