/* test-metadata.c - metadata sources, merging, applying, art, secrets
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A libsoup server on 127.0.0.1 answers for every source
 * ($LAUNCH_INFO_BASE_URL points them at it): the Steam store and CDN,
 * SteamGridDB, Twitch and IGDB, ScreenScraper, libretro-thumbnails and
 * Wikipedia.  Nothing leaves the machine.
 */

#include <libsoup/soup.h>
#include <sys/stat.h>

#include "launch-test-util.h"

/* a 1x1 PNG */
static const guint8 png[] = {
	0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
	0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1f, 0x15, 0xc4,
	0x89, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0xf8, 0xcf, 0xc0, 0xf0,
	0x1f, 0x00, 0x05, 0x00, 0x01, 0xff, 0x89, 0x99, 0x3d, 0x1d, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45,
	0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
};

static gchar *server_base = NULL;
static gint token_requests = 0;
static gchar *last_screenscraper_query = NULL;

static void
reply(
	SoupServerMessage *msg,
	guint              status,
	const gchar       *type,
	const gchar       *body,
	gsize              length
){
	soup_server_message_set_status(msg, status, NULL);
	if (body != NULL)
		soup_server_message_set_response(msg, type, SOUP_MEMORY_COPY, body, length);
}

static void
json(
	SoupServerMessage *msg,
	const gchar       *body
){
	reply(msg, 200, "application/json", body, strlen(body));
}

/* every source's API, by path */
static void
handler(
	SoupServer        *server,
	SoupServerMessage *msg,
	const gchar       *path,
	GHashTable        *query,
	gpointer           user_data
){
	const gchar *auth;

	(void)server;
	(void)user_data;
	auth = soup_message_headers_get_one(soup_server_message_get_request_headers(msg), "Authorization");

	/* images */
	if (g_str_has_prefix(path, "/img/") || g_str_equal(path, "/steam-cdn/steam/apps/620/library_600x900.jpg") ||
	    g_str_equal(path, "/steam-cdn/steam/apps/620/logo.png") ||
	    g_str_has_suffix(path, "/Named_Boxarts/Chrono Trigger (USA).png") ||
	    g_str_has_prefix(path, "/igdb-images/"))
	{
		reply(msg, 200, "image/png", (const gchar *)png, sizeof(png));
		return;
	}
	if (g_str_equal(path, "/img-not-an-image"))
	{
		reply(msg, 200, "text/html", "<html></html>", 13);
		return;
	}

	/* the Steam store */
	/* ProtonDB: 620 has reports, 999 none */
	if (g_str_equal(path, "/protondb/api/v1/reports/summaries/620.json"))
	{
		json(msg, "{\"bestReportedTier\":\"platinum\",\"confidence\":\"strong\",\"score\":0.88,"
		          "\"tier\":\"gold\",\"total\":356,\"trendingTier\":\"platinum\"}");
		return;
	}
	if (g_str_has_prefix(path, "/protondb/"))
	{
		reply(msg, 404, NULL, NULL, 0);
		return;
	}
	/* Steam's device verdicts, with a device this librelaunch has never heard of */
	if (g_str_equal(path, "/steam-compat/saleaction/ajaxgetdeckappcompatibilityreport"))
	{
		json(msg, "{\"success\":1,\"results\":{\"appid\":620,\"resolved_category\":3,\"resolved_items\":["
		          "{\"display_type\":4,\"loc_token\":\"#SteamDeckVerified_TestResult_DefaultControllerConfigFullyFunctional\"}],"
		          "\"steamos_resolved_category\":2,\"steamos_resolved_items\":[{\"display_type\":3,"
		          "\"loc_token\":\"#SteamOS_TestResult_GameStartupFunctional\"}],"
		          "\"machine_resolved_category\":1,\"machine_resolved_items\":[],"
		          "\"frame_resolved_category\":null,\"frame_resolved_items\":null,"
		          "\"visor_resolved_category\":3,\"visor_resolved_items\":[]}}");
		return;
	}
	if (g_str_equal(path, "/steam/api/appdetails"))
	{
		g_autofree gchar *body = g_strdup_printf(
			"{\"620\":{\"success\":true,\"data\":{\"name\":\"Portal 2\","
			"\"short_description\":\"A puzzle game.\",\"developers\":[\"Valve\"],\"publishers\":[\"Valve\"],"
			"\"genres\":[{\"id\":\"1\",\"description\":\"Puzzle\"},{\"id\":\"2\",\"description\":\"Action\"}],"
			"\"release_date\":{\"coming_soon\":false,\"date\":\"18 Apr, 2011\"},\"website\":\"https://example.org/portal2\","
			"\"metacritic\":{\"score\":95},"
			"\"screenshots\":[{\"id\":0,\"path_full\":\"%s/img/shot1.png\"}]}}}", server_base);

		json(msg, body);
		return;
	}

	/* SteamGridDB, with its key */
	if (g_str_has_prefix(path, "/steamgriddb/"))
	{
		if (g_strcmp0(auth, "Bearer sgdb-test-key") != 0)
		{
			reply(msg, 401, "application/json", "{\"success\":false}", 17);
			return;
		}
		if (g_str_equal(path, "/steamgriddb/api/v2/games/steam/620"))
			json(msg, "{\"success\":true,\"data\":{\"id\":99,\"name\":\"Portal 2\"}}");
		else if (g_str_has_prefix(path, "/steamgriddb/api/v2/search/autocomplete/"))
			json(msg, g_str_has_suffix(path, "/Nothing%20Like%20It") || g_str_has_suffix(path, "/Nothing Like It") ? "{\"success\":true,\"data\":[]}"
			                                                          : "{\"success\":true,\"data\":[{\"id\":99}]}");
		else if (g_str_equal(path, "/steamgriddb/api/v2/grids/game/99"))
		{
			g_autofree gchar *body = g_strdup_printf(
				"{\"success\":true,\"data\":[{\"url\":\"%s/img/grid.png\",\"thumb\":\"%s/img/grid-thumb.png\","
				"\"width\":600,\"height\":900,\"style\":\"alternate\",\"author\":{\"name\":\"alice\"}},"
				"{\"url\":\"%s/img/grid2.png\",\"width\":342,\"height\":482}]}",
				server_base, server_base, server_base);

			json(msg, body);
		}
		else
			json(msg, "{\"success\":true,\"data\":[]}");
		return;
	}

	/* Twitch and IGDB */
	if (g_str_equal(path, "/twitch/oauth2/token"))
	{
		g_atomic_int_inc(&token_requests);
		json(msg, "{\"access_token\":\"igdb-token\",\"expires_in\":5000,\"token_type\":\"bearer\"}");
		return;
	}
	if (g_str_equal(path, "/igdb/v4/games"))
	{
		if (g_strcmp0(auth, "Bearer igdb-token") != 0)
		{
			reply(msg, 401, "application/json", "[]", 2);
			return;
		}
		json(msg, "[{\"id\":1,\"name\":\"Hollow Knight\",\"summary\":\"Bugs.\",\"first_release_date\":1488499200,"
		          "\"genres\":[{\"name\":\"Platform\"}],\"involved_companies\":[{\"developer\":true,\"publisher\":true,"
		          "\"company\":{\"name\":\"Team Cherry\"}}],\"cover\":{\"image_id\":\"co1rgi\"},"
		          "\"websites\":[{\"category\":1,\"url\":\"https://example.org/hk\"}]}]");
		return;
	}

	/* ScreenScraper */
	if (g_str_equal(path, "/screenscraper/api2/jeuInfos.php"))
	{
		g_autofree gchar *body = NULL;

		g_free(last_screenscraper_query);
		last_screenscraper_query = g_strdup(g_uri_get_query(soup_server_message_get_uri(msg)));
		body = g_strdup_printf("{\"response\":{\"jeu\":{\"noms\":[{\"region\":\"us\",\"text\":\"Chrono Trigger\"}],"
		                       "\"synopsis\":[{\"langue\":\"fr\",\"text\":\"Le temps.\"},{\"langue\":\"en\",\"text\":\"Time travel.\"}],"
		                       "\"developpeur\":{\"text\":\"Square\"},\"joueurs\":{\"text\":\"1\"},"
		                       "\"genres\":[{\"noms\":[{\"langue\":\"en\",\"text\":\"Role playing game\"}]}],"
		                       "\"medias\":[{\"type\":\"box-2D\",\"region\":\"us\",\"url\":\"%s/img/box.png\"}]}}}",
		                       server_base);
		json(msg, body);
		return;
	}

	/* Wikipedia: no "(video game)" page; a disambiguation for "Mercury" */
	if (g_str_has_prefix(path, "/wikipedia/api/rest_v1/page/summary/"))
	{
		const gchar *title = path + strlen("/wikipedia/api/rest_v1/page/summary/");

		if (g_str_equal(title, "Deepwell"))
			json(msg, "{\"type\":\"standard\",\"title\":\"Deepwell\",\"extract\":\"Deepwell is a game.\","
			          "\"description\":\"2026 video game\","
			          "\"content_urls\":{\"desktop\":{\"page\":\"https://en.wikipedia.org/wiki/Deepwell\"}}}");
		else if (g_str_equal(title, "Mercury"))
			json(msg, "{\"type\":\"disambiguation\",\"title\":\"Mercury\",\"extract\":\"Mercury may refer to:\"}");
		else
			reply(msg, 404, "application/json", "{}", 2);
		return;
	}
	(void)query;
	reply(msg, 404, "text/plain", "missing", 7);
}

/* -- fixture -------------------------------------------------------------- */

typedef struct
{
	gchar         *dir;
	LaunchConfig  *config;
	LaunchLibrary *library;
	LaunchService *service;
	GMainLoop     *loop;
} Fixture;

static void
fixture_setup(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *db = NULL;

	(void)data;
	f->dir = launch_test_tmpdir();
	db = g_build_filename(f->dir, "library.db", NULL);
	f->config = launch_config_new();
	f->library = launch_library_open(db, &error);
	g_assert_no_error(error);
	f->service = launch_service_new(f->config, f->library);
	f->loop = g_main_loop_new(NULL, FALSE);
}

static void
fixture_teardown(
	Fixture       *f,
	gconstpointer  data
){
	(void)data;
	g_clear_object(&f->service);
	g_clear_object(&f->library);
	g_clear_object(&f->config);
	g_main_loop_unref(f->loop);
	launch_test_rmdir(f->dir);
	g_free(f->dir);
}

typedef struct
{
	GMainLoop *loop;
	guint      changes;
	gchar    **warnings;
	GError    *error;
} FetchWait;

static void
on_fetched(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	FetchWait *wait = user_data;

	launch_service_fetch_metadata_finish(LAUNCH_SERVICE(source), result, &wait->changes, &wait->warnings, &wait->error);
	g_main_loop_quit(wait->loop);
}

/* fetches with @sources (NULL for the config's) and returns the changes */
static guint
fetch(
	Fixture             *f,
	LaunchItem          *item,
	const gchar * const *sources,
	gboolean             force,
	gchar             ***warnings
){
	FetchWait wait;

	memset(&wait, 0, sizeof(wait));
	wait.loop = f->loop;
	launch_service_fetch_metadata_async(f->service, item, sources, force, NULL, on_fetched, &wait);
	g_main_loop_run(f->loop);
	g_assert_no_error(wait.error);
	if (warnings != NULL)
		*warnings = wait.warnings;
	else
		g_strfreev(wait.warnings);
	return wait.changes;
}

static LaunchItem *
add_item(
	Fixture        *f,
	const gchar    *title,
	LaunchItemKind  kind,
	const gchar    *provider,
	const gchar    *ref
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchItem) item = launch_item_new(title, kind, provider, ref);

	g_assert_true(launch_library_add_item(f->library, item, NULL, &error));
	g_assert_no_error(error);
	return launch_library_get_item_by_id(f->library, launch_item_get_id(item));
}

static gboolean
has_link(
	Fixture     *f,
	LaunchItem  *item,
	const gchar *url
){
	g_autoptr(GPtrArray) links = launch_library_list_links(f->library, launch_item_get_id(item));
	guint i;

	for (i = 0; i < links->len; i++)
	{
		if (g_strcmp0(((LaunchLink *)g_ptr_array_index(links, i))->url, url) == 0)
			return TRUE;
	}
	return FALSE;
}

/* -- tests ---------------------------------------------------------------- */

static void
test_steam_store(
	Fixture       *f,
	gconstpointer  data
){
	static const gchar *sources[] = { "steam", NULL };
	g_autoptr(LaunchArtwork) cover = NULL;
	g_autoptr(LaunchArtwork) logo = NULL;
	g_autoptr(LaunchArtwork) hero = NULL;
	g_autofree gchar *developer = NULL;
	g_autofree gchar *genres = NULL;
	g_autofree gchar *score = NULL;
	g_autofree gchar *art_dir = launch_art_cache_get_dir();
	g_autofree gchar *shot = g_strdup_printf("%s/img/shot1.png", server_base);
	LaunchItem *item;

	(void)data;
	item = add_item(f, "Portal 2", LAUNCH_ITEM_KIND_GAME, LAUNCH_PROVIDER_STEAM, "620");
	g_assert_cmpuint(fetch(f, item, sources, FALSE, NULL), >, 0);
	g_assert_cmpstr(launch_item_get_description(item), ==, "A puzzle game.");
	/* a source's description is not a user edit */
	g_assert_false(launch_item_is_user_field(item, "description"));
	developer = launch_library_get_metadata(f->library, launch_item_get_id(item), "developer");
	genres = launch_library_get_metadata(f->library, launch_item_get_id(item), "genres");
	score = launch_library_get_metadata(f->library, launch_item_get_id(item), "metacritic");
	g_assert_cmpstr(developer, ==, "Valve");
	g_assert_cmpstr(genres, ==, "Puzzle, Action");
	g_assert_cmpstr(score, ==, "95");
	cover = launch_library_get_artwork(f->library, launch_item_get_id(item), LAUNCH_ARTWORK_COVER);
	g_assert_nonnull(cover);
	g_assert_true(g_str_has_prefix(cover->path, art_dir));
	g_assert_true(g_file_test(cover->path, G_FILE_TEST_IS_REGULAR));
	g_assert_cmpstr(cover->source, ==, "steam");
	logo = launch_library_get_artwork(f->library, launch_item_get_id(item), LAUNCH_ARTWORK_LOGO);
	g_assert_nonnull(logo);
	/* the hero was a 404: nothing recorded */
	hero = launch_library_get_artwork(f->library, launch_item_get_id(item), LAUNCH_ARTWORK_HERO);
	g_assert_null(hero);
	g_assert_true(has_link(f, item, "https://example.org/portal2"));
	g_assert_true(has_link(f, item, "https://store.steampowered.com/app/620/"));
	g_assert_true(has_link(f, item, shot));

	/* fetching again changes nothing */
	g_assert_cmpuint(fetch(f, item, sources, FALSE, NULL), ==, 0);
}

/* ProtonDB's tier and every Steam device verdict, a new device included */
static void
test_compat(
	Fixture       *f,
	gconstpointer  data
){
	static const gchar *sources[] = { "protondb", "steam-compat", NULL };
	LaunchItem *portal = add_item(f, "Portal 2", LAUNCH_ITEM_KIND_GAME, LAUNCH_PROVIDER_STEAM, "620");
	LaunchItem *unrated = add_item(f, "Unrated", LAUNCH_ITEM_KIND_GAME, LAUNCH_PROVIDER_STEAM, "999");
	LaunchItem *native = add_item(f, "Native", LAUNCH_ITEM_KIND_GAME, LAUNCH_PROVIDER_PATH, "/bin/true");
	const gchar *id;
	g_autofree gchar *tier = NULL;
	g_autofree gchar *trending = NULL;
	g_autofree gchar *reports = NULL;
	g_autofree gchar *deck = NULL;
	g_autofree gchar *deck_notes = NULL;
	g_autofree gchar *steamos = NULL;
	g_autofree gchar *machine = NULL;
	g_autofree gchar *frame = NULL;
	g_autofree gchar *visor = NULL;
	g_autofree gchar *visor_name = NULL;

	(void)data;
	g_assert_cmpuint(fetch(f, portal, sources, FALSE, NULL), >, 0);
	id = launch_item_get_id(portal);
	tier = launch_library_get_metadata(f->library, id, "protondb_tier");
	trending = launch_library_get_metadata(f->library, id, "protondb_trending");
	reports = launch_library_get_metadata(f->library, id, "protondb_reports");
	g_assert_cmpstr(tier, ==, "gold");
	g_assert_cmpstr(trending, ==, "platinum");
	g_assert_cmpstr(reports, ==, "356");
	g_assert_true(has_link(f, portal, "https://www.protondb.com/app/620"));

	deck = launch_library_get_metadata(f->library, id, "deck_compat");
	deck_notes = launch_library_get_metadata(f->library, id, "deck_compat_notes");
	steamos = launch_library_get_metadata(f->library, id, "steamos_compat");
	machine = launch_library_get_metadata(f->library, id, "machine_compat");
	frame = launch_library_get_metadata(f->library, id, "frame_compat");
	visor = launch_library_get_metadata(f->library, id, "visor_compat");
	g_assert_cmpstr(deck, ==, "verified");
	g_assert_cmpstr(deck_notes, ==, "✓ Default controller config fully functional");
	g_assert_cmpstr(steamos, ==, "playable");
	g_assert_cmpstr(machine, ==, "unsupported");
	/* not rated for the Frame yet: nothing stored */
	g_assert_null(frame);
	/* a device added later needs no code */
	g_assert_cmpstr(visor, ==, "verified");
	visor_name = launch_compat_device_name("visor");
	g_assert_cmpstr(visor_name, ==, "Visor");
	g_assert_cmpstr(launch_compat_category_label(0), ==, "unknown");

	/* ProtonDB without reports is no error; the Steam endpoint answers the same for any id here */
	fetch(f, unrated, sources, FALSE, NULL);
	{
		g_autofree gchar *none = launch_library_get_metadata(f->library, launch_item_get_id(unrated), "protondb_tier");

		g_assert_null(none);
	}
	/* not a Steam item: neither source is asked */
	g_assert_cmpuint(fetch(f, native, sources, FALSE, NULL), ==, 0);

	/* the LQL columns */
	{
		g_autoptr(GError) error = NULL;
		g_autoptr(GListModel) items = launch_query_items(f->library, "items | filter deck == \"verified\" and protondb == \"gold\"",
		                                                 &error);

		g_assert_no_error(error);
		g_assert_cmpuint(g_list_model_get_n_items(items), ==, 1);
	}
}

static void
test_user_edits_win(
	Fixture       *f,
	gconstpointer  data
){
	static const gchar *sources[] = { "steam", NULL };
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchItem) copy = NULL;
	g_autofree gchar *developer = NULL;
	LaunchItem *item;

	(void)data;
	item = add_item(f, "Portal 2", LAUNCH_ITEM_KIND_GAME, LAUNCH_PROVIDER_STEAM, "620");
	copy = launch_item_copy(item);
	launch_item_set_description(copy, "My own words.");
	g_assert_true(launch_library_save_item(f->library, copy, &error));
	g_assert_true(launch_library_set_metadata(f->library, launch_item_get_id(item), "developer", "Me", NULL, &error));
	g_assert_no_error(error);

	/* even forced, a source never replaces what you set */
	fetch(f, item, sources, TRUE, NULL);
	g_assert_cmpstr(launch_item_get_description(item), ==, "My own words.");
	developer = launch_library_get_metadata(f->library, launch_item_get_id(item), "developer");
	g_assert_cmpstr(developer, ==, "Me");
}

static void
test_priority_and_secrets(
	Fixture       *f,
	gconstpointer  data
){
	static const gchar *both[] = { "steamgriddb", "steam", NULL };
	g_autoptr(LaunchArtwork) cover = NULL;
	g_auto(GStrv) warnings = NULL;
	LaunchItem *item;

	(void)data;
	item = add_item(f, "Portal 2", LAUNCH_ITEM_KIND_GAME, LAUNCH_PROVIDER_STEAM, "620");

	/* the first source to know a thing wins: SteamGridDB's grid is the cover */
	g_setenv("LAUNCH_SECRET_STEAMGRIDDB", "sgdb-test-key", TRUE);
	fetch(f, item, both, FALSE, NULL);
	cover = launch_library_get_artwork(f->library, launch_item_get_id(item), LAUNCH_ARTWORK_COVER);
	g_assert_nonnull(cover);
	g_assert_cmpstr(cover->source, ==, "steamgriddb");
	g_assert_cmpstr(launch_item_get_description(item), ==, "A puzzle game.");

	/* without its key a named source is reported, the others still answer */
	g_unsetenv("LAUNCH_SECRET_STEAMGRIDDB");
	fetch(f, item, both, TRUE, &warnings);
	g_assert_nonnull(warnings);
	g_assert_nonnull(warnings[0]);
	g_assert_nonnull(strstr(warnings[0], "steamgriddb"));
}

typedef struct
{
	GMainLoop  *loop;
	GPtrArray  *choices;
	gchar     **warnings;
	gchar      *path;
	GError     *error;
} ChoiceWait;

static void
on_choices(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	ChoiceWait *wait = user_data;

	wait->choices = launch_metadata_fetcher_list_artwork_finish(LAUNCH_METADATA_FETCHER(source), result, &wait->warnings,
	                                                            &wait->error);
	g_main_loop_quit(wait->loop);
}

static void
on_downloaded(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	ChoiceWait *wait = user_data;

	wait->path = launch_metadata_fetcher_download_finish(LAUNCH_METADATA_FETCHER(source), result, &wait->error);
	g_main_loop_quit(wait->loop);
}

/* the choices of @kind for @item (searching @search) */
static GPtrArray *
list_choices(
	Fixture            *f,
	LaunchItem         *item,
	LaunchArtworkKind   kind,
	const gchar        *search,
	gchar            ***warnings
){
	ChoiceWait wait;

	memset(&wait, 0, sizeof(wait));
	wait.loop = f->loop;
	launch_metadata_fetcher_list_artwork_async(launch_service_get_metadata(f->service), item, kind, search, NULL,
	                                           on_choices, &wait);
	g_main_loop_run(f->loop);
	g_assert_no_error(wait.error);
	g_assert_nonnull(wait.choices);
	if (warnings != NULL)
		*warnings = wait.warnings;
	else
		g_strfreev(wait.warnings);
	return wait.choices;
}

/*
 * artwork choices: every SteamGridDB grid (thumb, size, author) then the
 * Steam CDN's covers; a search by another title loses the Steam ones;
 * no key is a warning, not a failure; a choice downloads to a file
 */
static void
test_artwork_choices(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GPtrArray) choices = NULL;
	g_auto(GStrv) warnings = NULL;
	LaunchArtworkChoice *choice;
	ChoiceWait wait;
	LaunchItem *item;

	(void)data;
	item = add_item(f, "Portal 2", LAUNCH_ITEM_KIND_GAME, LAUNCH_PROVIDER_STEAM, "620");
	g_setenv("LAUNCH_SECRET_STEAMGRIDDB", "sgdb-test-key", TRUE);

	choices = list_choices(f, item, LAUNCH_ARTWORK_COVER, NULL, NULL);
	g_assert_cmpuint(choices->len, ==, 4);
	choice = g_ptr_array_index(choices, 0);
	g_assert_cmpstr(choice->source, ==, "steamgriddb");
	g_assert_true(g_str_has_suffix(choice->url, "/img/grid.png"));
	g_assert_true(g_str_has_suffix(choice->thumb, "/img/grid-thumb.png"));
	g_assert_cmpint(choice->width, ==, 600);
	g_assert_cmpint(choice->height, ==, 900);
	g_assert_cmpstr(choice->label, ==, "by alice · alternate");
	choice = g_ptr_array_index(choices, 1);
	g_assert_null(choice->thumb);
	g_assert_null(choice->label);
	choice = g_ptr_array_index(choices, 2);
	g_assert_cmpstr(choice->source, ==, "steam");
	g_assert_true(g_str_has_suffix(choice->url, "/steam/apps/620/library_600x900_2x.jpg"));
	g_clear_pointer(&choices, g_ptr_array_unref);

	/* another title: SteamGridDB searches it; the Steam CDN has no id to use */
	choices = list_choices(f, item, LAUNCH_ARTWORK_COVER, "Portal Two", NULL);
	g_assert_cmpuint(choices->len, ==, 2);
	g_clear_pointer(&choices, g_ptr_array_unref);
	choices = list_choices(f, item, LAUNCH_ARTWORK_COVER, "Nothing Like It", NULL);
	g_assert_cmpuint(choices->len, ==, 0);
	g_clear_pointer(&choices, g_ptr_array_unref);

	/* heroes: SteamGridDB has none here, Steam has one */
	choices = list_choices(f, item, LAUNCH_ARTWORK_HERO, NULL, NULL);
	g_assert_cmpuint(choices->len, ==, 1);
	g_clear_pointer(&choices, g_ptr_array_unref);

	/* no key: a warning naming the source, Steam still answers */
	g_unsetenv("LAUNCH_SECRET_STEAMGRIDDB");
	choices = list_choices(f, item, LAUNCH_ARTWORK_COVER, NULL, &warnings);
	g_assert_cmpuint(choices->len, ==, 2);
	g_assert_nonnull(warnings[0]);
	{
		g_autofree gchar *lower = g_ascii_strdown(warnings[0], -1);

		g_assert_nonnull(strstr(lower, "steamgriddb"));
	}

	/* a choice into the cache */
	memset(&wait, 0, sizeof(wait));
	wait.loop = f->loop;
	choice = g_ptr_array_index(choices, 1);
	launch_metadata_fetcher_download_async(launch_service_get_metadata(f->service), choice->url, NULL, on_downloaded,
	                                       &wait);
	g_main_loop_run(f->loop);
	g_assert_no_error(wait.error);
	g_assert_true(g_file_test(wait.path, G_FILE_TEST_IS_REGULAR));
	g_free(wait.path);
}

static void
test_igdb(
	Fixture       *f,
	gconstpointer  data
){
	static const gchar *sources[] = { "igdb", NULL };
	g_autofree gchar *developer = NULL;
	g_autofree gchar *released = NULL;
	g_autoptr(LaunchArtwork) cover = NULL;
	LaunchItem *item;
	LaunchItem *other;

	(void)data;
	g_setenv("LAUNCH_SECRET_IGDB_CLIENT_ID", "client", TRUE);
	g_setenv("LAUNCH_SECRET_IGDB_CLIENT_SECRET", "secret", TRUE);
	item = add_item(f, "Hollow Knight", LAUNCH_ITEM_KIND_GAME, LAUNCH_PROVIDER_PATH, "/bin/true");
	other = add_item(f, "Hollow Knight Again", LAUNCH_ITEM_KIND_GAME, LAUNCH_PROVIDER_PATH, "/bin/false");
	token_requests = 0;
	fetch(f, item, sources, FALSE, NULL);
	fetch(f, other, sources, FALSE, NULL);
	/* one token for both: it is cached until it expires */
	g_assert_cmpint(g_atomic_int_get(&token_requests), ==, 1);
	g_assert_cmpstr(launch_item_get_description(item), ==, "Bugs.");
	developer = launch_library_get_metadata(f->library, launch_item_get_id(item), "developer");
	released = launch_library_get_metadata(f->library, launch_item_get_id(item), "release_date");
	g_assert_cmpstr(developer, ==, "Team Cherry");
	g_assert_cmpstr(released, ==, "2017-03-03");
	cover = launch_library_get_artwork(f->library, launch_item_get_id(item), LAUNCH_ARTWORK_COVER);
	g_assert_nonnull(cover);
	g_assert_true(has_link(f, item, "https://example.org/hk"));
	g_unsetenv("LAUNCH_SECRET_IGDB_CLIENT_ID");
	g_unsetenv("LAUNCH_SECRET_IGDB_CLIENT_SECRET");
}

static void
test_roms(
	Fixture       *f,
	gconstpointer  data
){
	static const gchar *screenscraper[] = { "screenscraper", NULL };
	static const gchar *libretro[] = { "libretro-thumbnails", NULL };
	g_autofree gchar *rom = g_build_filename(f->dir, "Chrono Trigger (USA).sfc", NULL);
	g_autofree gchar *ref = NULL;
	g_autofree gchar *players = NULL;
	g_autoptr(LaunchArtwork) cover = NULL;
	g_autoptr(LaunchArtwork) libretro_cover = NULL;
	LaunchItem *item;
	LaunchItem *second;

	(void)data;
	g_assert_true(g_file_set_contents(rom, "rom bytes", -1, NULL));
	ref = g_strdup_printf("snes:%s", rom);
	item = add_item(f, "Chrono Trigger", LAUNCH_ITEM_KIND_ROM, LAUNCH_PROVIDER_EMULATOR, ref);

	g_setenv("LAUNCH_SECRET_SCREENSCRAPER_DEVID", "dev", TRUE);
	g_setenv("LAUNCH_SECRET_SCREENSCRAPER_DEVPASSWORD", "pw", TRUE);
	fetch(f, item, screenscraper, FALSE, NULL);
	/* matched by system, name, size and CRC32 */
	g_assert_nonnull(strstr(last_screenscraper_query, "systemeid=4"));
	g_assert_nonnull(strstr(last_screenscraper_query, "romtaille=9"));
	g_assert_nonnull(strstr(last_screenscraper_query, "crc="));
	g_assert_cmpstr(launch_item_get_description(item), ==, "Time travel.");
	players = launch_library_get_metadata(f->library, launch_item_get_id(item), "players");
	g_assert_cmpstr(players, ==, "1");
	cover = launch_library_get_artwork(f->library, launch_item_get_id(item), LAUNCH_ARTWORK_COVER);
	g_assert_nonnull(cover);
	g_unsetenv("LAUNCH_SECRET_SCREENSCRAPER_DEVID");
	g_unsetenv("LAUNCH_SECRET_SCREENSCRAPER_DEVPASSWORD");

	/* libretro-thumbnails: the box art by the ROM's name */
	{
		g_autofree gchar *rom2 = g_build_filename(f->dir, "snes", "Chrono Trigger (USA).sfc", NULL);
		g_autofree gchar *dir2 = g_path_get_dirname(rom2);
		g_autofree gchar *ref2 = NULL;

		g_assert_cmpint(g_mkdir_with_parents(dir2, 0700), ==, 0);
		g_assert_true(g_file_set_contents(rom2, "rom", -1, NULL));
		ref2 = g_strdup_printf("snes:%s", rom2);
		second = add_item(f, "Chrono Trigger 2", LAUNCH_ITEM_KIND_ROM, LAUNCH_PROVIDER_EMULATOR, ref2);
	}
	fetch(f, second, libretro, FALSE, NULL);
	libretro_cover = launch_library_get_artwork(f->library, launch_item_get_id(second), LAUNCH_ARTWORK_COVER);
	g_assert_nonnull(libretro_cover);
	g_assert_cmpstr(libretro_cover->source, ==, "libretro-thumbnails");
}

static void
test_wikipedia(
	Fixture       *f,
	gconstpointer  data
){
	static const gchar *sources[] = { "wikipedia", NULL };
	LaunchItem *game;
	LaunchItem *ambiguous;

	(void)data;
	/* "Deepwell (video game)" is missing: "Deepwell" is used */
	game = add_item(f, "Deepwell", LAUNCH_ITEM_KIND_GAME, LAUNCH_PROVIDER_PATH, "/bin/true");
	fetch(f, game, sources, FALSE, NULL);
	g_assert_cmpstr(launch_item_get_description(game), ==, "Deepwell is a game.");
	g_assert_true(has_link(f, game, "https://en.wikipedia.org/wiki/Deepwell"));

	/* a disambiguation page is no answer */
	ambiguous = add_item(f, "Mercury", LAUNCH_ITEM_KIND_APP, LAUNCH_PROVIDER_PATH, "/bin/false");
	g_assert_cmpuint(fetch(f, ambiguous, sources, FALSE, NULL), ==, 0);
	g_assert_cmpstr(launch_item_get_description(ambiguous), ==, "");
}

static void
test_appstream(
	Fixture       *f,
	gconstpointer  data
){
	static const gchar *sources[] = { "appstream", NULL };
	g_autofree gchar *dir = g_build_filename(g_get_user_data_dir(), "metainfo", NULL);
	g_autofree gchar *path = g_build_filename(dir, "org.example.Paint.metainfo.xml", NULL);
	g_autofree gchar *developer = NULL;
	g_autofree gchar *license = NULL;
	LaunchItem *item;

	(void)data;
	g_assert_cmpint(g_mkdir_with_parents(dir, 0700), ==, 0);
	g_assert_true(g_file_set_contents(path,
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
		"<component type=\"desktop-application\">\n"
		"  <id>org.example.Paint</id>\n"
		"  <name>Paint</name>\n  <name xml:lang=\"de\">Malen</name>\n"
		"  <summary>Draw things</summary>\n"
		"  <project_license>GPL-3.0-or-later</project_license>\n"
		"  <developer id=\"org.example\"><name>Example Devs</name></developer>\n"
		"  <description><p>Paint is for drawing.</p><p xml:lang=\"de\">Zum Malen.</p>"
		"<ul><li>Layers</li></ul></description>\n"
		"  <url type=\"homepage\">https://example.org/paint</url>\n"
		"  <screenshots><screenshot type=\"default\"><image>https://example.org/paint.png</image></screenshot>"
		"</screenshots>\n"
		"</component>\n", -1, NULL));
	item = add_item(f, "Paint", LAUNCH_ITEM_KIND_APP, LAUNCH_PROVIDER_SYSTEM, "org.example.Paint.desktop");
	fetch(f, item, sources, FALSE, NULL);
	g_assert_cmpstr(launch_item_get_description(item), ==, "Paint is for drawing.\n\n- Layers");
	developer = launch_library_get_metadata(f->library, launch_item_get_id(item), "developer");
	license = launch_library_get_metadata(f->library, launch_item_get_id(item), "license");
	g_assert_cmpstr(developer, ==, "Example Devs");
	g_assert_cmpstr(license, ==, "GPL-3.0-or-later");
	g_assert_true(has_link(f, item, "https://example.org/paint"));
}

/* metadata.auto_fetch: a new item gets its metadata on its own */
static void
on_auto(
	LaunchService *service,
	LaunchItem    *item,
	guint          changes,
	gpointer       user_data
){
	(void)service;
	(void)item;
	(void)changes;
	g_main_loop_quit(user_data);
}

static void
test_auto_fetch(
	Fixture       *f,
	gconstpointer  data
){
	static const gchar *sources[] = { "wikipedia", NULL };
	g_autoptr(GError) error = NULL;
	LaunchItem *item;

	(void)data;
	g_assert_true(launch_config_set_boolean(f->config, "metadata.auto_fetch", TRUE, &error));
	g_assert_true(launch_config_set_string_list(f->config, "metadata.sources", sources, &error));
	g_assert_no_error(error);
	g_signal_connect(f->service, "metadata-fetched", G_CALLBACK(on_auto), f->loop);
	item = add_item(f, "Deepwell", LAUNCH_ITEM_KIND_GAME, LAUNCH_PROVIDER_PATH, "/bin/true");
	g_main_loop_run(f->loop);
	g_assert_cmpstr(launch_item_get_description(item), ==, "Deepwell is a game.");
}

/* -- the art cache and secrets ------------------------------------------- */

static gboolean
quit_idle(
	gpointer user_data
){
	g_main_loop_quit(user_data);
	return G_SOURCE_REMOVE;
}

static gpointer
art_thread(
	gpointer user_data
){
	g_autoptr(SoupSession) session = soup_session_new();
	g_autoptr(GError) error = NULL;
	g_autofree gchar *image = g_strdup_printf("%s/img/cached.png", server_base);
	g_autofree gchar *html = g_strdup_printf("%s/img-not-an-image", server_base);
	g_autofree gchar *first = NULL;
	g_autofree gchar *second = NULL;
	g_autofree gchar *refused = NULL;
	g_autofree gchar *not_image = NULL;

	first = launch_art_cache_fetch(G_OBJECT(session), image, NULL, &error);
	g_assert_no_error(error);
	g_assert_true(g_str_has_suffix(first, ".png"));
	second = launch_art_cache_fetch(G_OBJECT(session), image, NULL, &error);
	g_assert_cmpstr(first, ==, second);
	refused = launch_art_cache_fetch(G_OBJECT(session), "ftp://example.org/a.png", NULL, &error);
	g_assert_null(refused);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
	g_clear_error(&error);
	not_image = launch_art_cache_fetch(G_OBJECT(session), html, NULL, &error);
	g_assert_null(not_image);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NETWORK);
	g_idle_add(quit_idle, user_data);
	return NULL;
}

static void
test_art_cache(
	Fixture       *f,
	gconstpointer  data
){
	GThread *thread;

	(void)data;
	thread = g_thread_new("art", art_thread, f->loop);
	g_main_loop_run(f->loop);
	g_thread_join(thread);
}

static void
test_secrets(
	void
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *path = launch_secret_get_file();
	g_autofree gchar *where = NULL;
	g_autofree gchar *value = NULL;
	g_autofree gchar *env_value = NULL;
	g_autofree gchar *unsafe = NULL;
	g_autofree gchar *after = NULL;
	struct stat st;

	/* no keyring in the test environment: the 0600 file */
	g_assert_true(launch_secret_store("test_key", "s3cret value", &where, &error));
	g_assert_no_error(error);
	g_assert_cmpstr(where, ==, "file");
	g_assert_cmpint(stat(path, &st), ==, 0);
	g_assert_cmpint(st.st_mode & 0777, ==, 0600);
	g_clear_pointer(&where, g_free);
	value = launch_secret_lookup("test_key", &where);
	g_assert_cmpstr(value, ==, "s3cret value");
	g_assert_cmpstr(where, ==, "file");

	/* the environment wins */
	g_setenv("LAUNCH_SECRET_TEST_KEY", "from env", TRUE);
	env_value = launch_secret_lookup("test_key", NULL);
	g_assert_cmpstr(env_value, ==, "from env");
	g_unsetenv("LAUNCH_SECRET_TEST_KEY");

	/* a file others can read is ignored */
	g_assert_cmpint(chmod(path, 0644), ==, 0);
	g_test_expect_message("Launch", G_LOG_LEVEL_WARNING, "*others can read it*");
	unsafe = launch_secret_lookup("test_key", NULL);
	g_test_assert_expected_messages();
	g_assert_null(unsafe);
	g_assert_cmpint(chmod(path, 0600), ==, 0);

	g_assert_true(launch_secret_delete("test_key", &error));
	after = launch_secret_lookup("test_key", NULL);
	g_assert_null(after);
	g_assert_false(launch_secret_store("Bad Name!", "x", NULL, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
}

int
main(
	int    argc,
	char **argv
){
	g_autoptr(SoupServer) server = NULL;
	g_autoptr(GError) error = NULL;
	GSList *uris;
	gint status;

	/* the system proxy resolver wants GSettings schemas the hermetic test
	 * environment does not have; a local server needs no proxy anyway */
	g_setenv("GIO_USE_PROXY_RESOLVER", "dummy", TRUE);
	g_test_init(&argc, &argv, NULL);
	server = soup_server_new(NULL, NULL);
	soup_server_add_handler(server, NULL, handler, NULL, NULL);
	if (!soup_server_listen_local(server, 0, SOUP_SERVER_LISTEN_IPV4_ONLY, &error))
		g_error("cannot listen: %s", error->message);
	uris = soup_server_get_uris(server);
	server_base = g_strdup_printf("http://127.0.0.1:%d", g_uri_get_port(uris->data));
	g_slist_free_full(uris, (GDestroyNotify)g_uri_unref);
	g_setenv("LAUNCH_INFO_BASE_URL", server_base, TRUE);

	g_test_add_func("/metadata/secrets", test_secrets);
#define ADD(path, func) g_test_add(path, Fixture, NULL, fixture_setup, func, fixture_teardown)
	ADD("/metadata/steam-store", test_steam_store);
	ADD("/metadata/compat", test_compat);
	ADD("/metadata/user-edits-win", test_user_edits_win);
	ADD("/metadata/priority-and-secrets", test_priority_and_secrets);
	ADD("/metadata/artwork-choices", test_artwork_choices);
	ADD("/metadata/igdb", test_igdb);
	ADD("/metadata/roms", test_roms);
	ADD("/metadata/wikipedia", test_wikipedia);
	ADD("/metadata/appstream", test_appstream);
	ADD("/metadata/auto-fetch", test_auto_fetch);
	ADD("/metadata/art-cache", test_art_cache);
#undef ADD
	status = g_test_run();
	g_free(server_base);
	g_free(last_screenscraper_query);
	return status;
}
