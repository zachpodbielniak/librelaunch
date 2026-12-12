/* test-media.c - media servers: Jellyfin, Plex, sync, browsing, playback
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The fake servers (media-fakes.h) stand in for everything remote.
 *
 * Playback runs tests/helpers/fake-mpv (named mpv through a symlink), which
 * speaks mpv's JSON IPC from a script.  Every request the fakes see is
 * recorded, so the tests check what was asked, not only what came back.
 * Nothing leaves the machine.
 */

#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <glib/gstdio.h>
#include "media-fakes.h"

/* -- fixture -------------------------------------------------------------------- */

typedef struct
{
	gchar              *dir;
	gchar              *db;
	LaunchConfig       *config;
	LaunchLibrary      *library;
	LaunchService      *service;
	LaunchMediaManager *media;
	GMainLoop          *loop;
} Fixture;

static void
fixture_setup(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;

	(void)data;
	fakes_reset();

	f->dir = launch_test_tmpdir();
	f->db = g_build_filename(f->dir, "library.db", NULL);
	f->config = launch_config_new();
	f->library = launch_library_open(f->db, &error);
	g_assert_no_error(error);
	f->service = launch_service_new(f->config, f->library);
	launch_service_set_uses_scopes(f->service, FALSE);
	f->media = launch_media_manager_new(f->config, f->library, f->service);
	f->loop = g_main_loop_new(NULL, FALSE);
}

static void
fixture_teardown(
	Fixture       *f,
	gconstpointer  data
){
	(void)data;
	/* let finished work (a sync after playback) deliver its callbacks
	 * before the objects go */
	{
		guint i;

		for (i = 0; i < 40; i++)
		{
			while (g_main_context_iteration(NULL, FALSE))
				;
			g_usleep(10000);
		}
	}
	g_clear_object(&f->media);
	g_clear_object(&f->service);
	g_clear_object(&f->library);
	g_clear_object(&f->config);
	g_main_loop_unref(f->loop);
	launch_test_rmdir(f->dir);
	g_free(f->dir);
	g_free(f->db);
}

/* a server signed in by password (Jellyfin) or token (Plex), added to
 * @media (the fixture's, or an app's) */
static gchar *
add_server_to(
	LaunchMediaManager *media,
	const gchar        *backend,
	const gchar        *where,
	const gchar        *name
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchMediaServer) server = NULL;
	g_autoptr(LaunchMediaLogin) login = NULL;
	g_autofree gchar *url = g_strdup_printf("%s/%s", fake.base, where);
	g_autofree gchar *token = NULL;

	server = launch_media_manager_new_server(media, backend, name, url, &error);
	g_assert_no_error(error);
	if (g_strcmp0(backend, "jellyfin") == 0)
		login = launch_media_login_new(LAUNCH_MEDIA_LOGIN_PASSWORD, "zach", "secret");
	else
		login = launch_media_login_new(LAUNCH_MEDIA_LOGIN_TOKEN, NULL, PLEX_TOKEN);
	g_assert_true(launch_media_manager_login_begin(media, server, login, NULL, &error));
	g_assert_cmpint(launch_media_manager_login_finish(media, server, login, &token, NULL, &error), ==,
	                LAUNCH_MEDIA_LOGIN_DONE);
	g_assert_no_error(error);
	g_assert_true(launch_media_manager_add_server(media, server, token, &error));
	g_assert_no_error(error);
	return g_strdup(server->id);
}

/* a server added to the fixture's manager */
static gchar *
add_server(
	Fixture     *f,
	const gchar *backend,
	const gchar *where,
	const gchar *name
){
	return add_server_to(f->media, backend, where, name);
}

/* the library item of a server's entry */
static LaunchItem *
media_item(
	Fixture     *f,
	const gchar *backend,
	const gchar *server_id,
	const gchar *ref
){
	g_autofree gchar *full = g_strdup_printf("%s:%s", server_id, ref);

	return launch_library_find_item(f->library, backend, full);
}

static gchar *
read_text(
	const gchar *path
){
	gchar *text = NULL;

	g_file_get_contents(path, &text, NULL, NULL);
	return text != NULL ? text : g_strdup("");
}

/* -- records ------------------------------------------------------------------- */

static void
test_types(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(LaunchMediaServer) server = NULL;
	g_autoptr(LaunchMediaEntry) episode = NULL;
	g_autoptr(LaunchMediaEntry) copy = NULL;
	g_autofree gchar *label = NULL;
	g_autofree gchar *sid = NULL;
	g_autofree gchar *ref = NULL;
	gint value;

	(void)f;
	(void)data;
	server = launch_media_server_new("jellyfin", "Home", "https://media.example.org/");
	g_assert_cmpstr(server->url, ==, "https://media.example.org");
	g_assert_true(server->enabled);
	g_assert_true(server->verify_tls);

	episode = launch_media_entry_new("e2", LAUNCH_MEDIA_ENTRY_EPISODE, "The Long Haul");
	episode->series_title = g_strdup("Lantern Run");
	episode->parent_index = 1;
	episode->index = 2;
	label = launch_media_entry_get_label(episode);
	g_assert_cmpstr(label, ==, "Lantern Run · S01E02 · The Long Haul");
	copy = launch_media_entry_copy(episode);
	g_assert_cmpstr(copy->series_title, ==, "Lantern Run");

	g_assert_true(launch_media_parse_ref("1a2b3c4d:abc:def", &sid, &ref));
	g_assert_cmpstr(sid, ==, "1a2b3c4d");
	g_assert_cmpstr(ref, ==, "abc:def");
	g_assert_false(launch_media_parse_ref("nocolon", NULL, NULL));
	g_assert_false(launch_media_parse_ref(":x", NULL, NULL));

	g_assert_true(launch_enum_from_nick(LAUNCH_TYPE_ITEM_KIND, "movie", &value));
	g_assert_cmpint(value, ==, LAUNCH_ITEM_KIND_MOVIE);
	g_assert_cmpstr(launch_enum_to_nick(LAUNCH_TYPE_ITEM_KIND, LAUNCH_ITEM_KIND_SHOW), ==, "show");
	g_assert_cmpstr(launch_enum_to_nick(LAUNCH_TYPE_ITEM_KIND, LAUNCH_ITEM_KIND_ALBUM), ==, "album");
	g_assert_cmpstr(launch_enum_to_nick(LAUNCH_TYPE_ERROR, LAUNCH_ERROR_AUTH), ==, "auth");
	g_assert_cmpstr(launch_enum_to_nick(LAUNCH_TYPE_MEDIA_LOGIN_METHOD, LAUNCH_MEDIA_LOGIN_QUICK_CONNECT), ==,
	                "quick-connect");
}

/* the backends are providers; a second backend with the same id is refused */
static void
test_backends(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GPtrArray) backends = NULL;
	g_autoptr(GError) error = NULL;
	LaunchProviderRegistry *registry;

	(void)data;
	backends = launch_media_manager_list_backends(f->media);
	g_assert_cmpuint(backends->len, ==, 2);
	g_assert_cmpstr(launch_media_backend_get_id(g_ptr_array_index(backends, 0)), ==, "jellyfin");
	g_assert_cmpstr(launch_media_backend_get_name(g_ptr_array_index(backends, 1)), ==, "Plex");
	g_assert_true(launch_media_backend_get_capabilities(g_ptr_array_index(backends, 0)) &
	              LAUNCH_MEDIA_CAN_QUICK_CONNECT);
	g_assert_true(launch_media_backend_get_capabilities(g_ptr_array_index(backends, 1)) & LAUNCH_MEDIA_CAN_PIN);
	registry = launch_service_get_providers(f->service);
	g_assert_nonnull(launch_provider_registry_lookup(registry, "jellyfin"));
	g_assert_nonnull(launch_provider_registry_lookup(registry, "plex"));
	g_assert_false(launch_media_manager_add_backend(f->media, g_ptr_array_index(backends, 0), &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFLICT);

	/* media.disabled turns a backend's scans off */
	g_assert_true(launch_service_is_provider_enabled(f->service, "plex"));
	g_clear_error(&error);
	g_assert_true(launch_config_set_from_text(f->config, "media.disabled", "plex", &error));
	g_assert_no_error(error);
	g_assert_false(launch_service_is_provider_enabled(f->service, "plex"));
	g_assert_true(launch_service_is_provider_enabled(f->service, "jellyfin"));
}

/* servers: added with the token in the secret store only, found, removed */
static void
test_servers(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *one = NULL;
	g_autofree gchar *two = NULL;
	g_autofree gchar *secret_name = NULL;
	g_autofree gchar *secret = NULL;
	g_autofree gchar *db_text = NULL;
	g_autoptr(GPtrArray) servers = NULL;
	g_autoptr(LaunchMediaServer) found = NULL;
	g_autoptr(LaunchMediaServer) bad = NULL;
	guint removed;

	(void)data;
	one = add_server(f, "jellyfin", "jf1", "Living room");
	two = add_server(f, "jellyfin", "jf2", "");
	g_assert_cmpuint(strlen(one), ==, 8);
	g_assert_cmpstr(one, !=, two);

	servers = launch_media_manager_list_servers(f->media, "jellyfin");
	g_assert_cmpuint(servers->len, ==, 2);
	/* an empty name became the server's own; user and server ids were kept */
	found = launch_media_manager_find_server(f->media, "home jf2");
	g_assert_nonnull(found);
	g_assert_cmpstr(found->id, ==, two);
	g_assert_cmpstr(found->user_name, ==, "zach");
	g_assert_cmpstr(found->user_id, ==, "u1");
	g_assert_cmpstr(found->machine_id, ==, "srv-jf2");
	g_assert_cmpuint(strlen(found->device_id), ==, 32);

	/* the token is a secret, never in the database */
	secret_name = g_strdup_printf("media-%s", one);
	secret = launch_secret_lookup(secret_name, NULL);
	g_assert_cmpstr(secret, ==, JF_TOKEN);
	db_text = read_text(f->db);
	g_assert_null(g_strstr_len(db_text, -1, JF_TOKEN));

	/* disable; the test reaches the server */
	launch_media_server_free(g_steal_pointer(&found));
	found = launch_media_manager_get_server(f->media, one);
	found->enabled = FALSE;
	g_assert_true(launch_media_manager_update_server(f->media, found, &error));
	launch_media_server_free(g_steal_pointer(&found));
	found = launch_media_manager_get_server(f->media, one);
	g_assert_false(found->enabled);
	{
		g_autofree gchar *info = launch_media_manager_test_server(f->media, "Living room", NULL, &error);

		g_assert_no_error(error);
		g_assert_cmpstr(info, ==, "Jellyfin 12.4.0 on Home jf1, signed in as zach");
	}

	/* bad input */
	bad = launch_media_manager_new_server(f->media, "emby", "x", "https://x", &error);
	g_assert_null(bad);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND);
	g_clear_error(&error);
	bad = launch_media_manager_new_server(f->media, "plex", "x", "ftp://x", &error);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
	g_clear_error(&error);

	/* removing takes the token along */
	g_assert_true(launch_media_manager_remove_server(f->media, one, &removed, &error));
	g_assert_no_error(error);
	g_assert_cmpuint(removed, ==, 0);
	g_free(secret);
	secret = launch_secret_lookup(secret_name, NULL);
	g_assert_null(secret);
	g_assert_false(launch_media_manager_remove_server(f->media, one, NULL, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND);
}

/* Jellyfin sign-in: password, a wrong one, an API key, Quick Connect */
static void
test_jellyfin_login(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *url = g_strdup_printf("%s/jf1", fake.base);
	g_autofree gchar *token = NULL;
	g_autoptr(LaunchMediaServer) target = NULL;
	g_autoptr(LaunchMediaLogin) login = NULL;
	LaunchMediaLoginStatus status;
	guint polls = 0;

	(void)data;
	target = launch_media_manager_new_server(f->media, "jellyfin", NULL, url, &error);

	/* a wrong password is an AUTH error */
	login = launch_media_login_new(LAUNCH_MEDIA_LOGIN_PASSWORD, "zach", "wrong");
	g_assert_cmpint(launch_media_manager_login_finish(f->media, target, login, &token, NULL, &error), ==,
	                LAUNCH_MEDIA_LOGIN_FAILED);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_AUTH);
	g_assert_null(token);
	g_clear_error(&error);
	launch_media_login_free(g_steal_pointer(&login));

	/* an API key acts for the user named */
	login = launch_media_login_new(LAUNCH_MEDIA_LOGIN_TOKEN, "Zach", JF_APIKEY);
	g_assert_cmpint(launch_media_manager_login_finish(f->media, target, login, &token, NULL, &error), ==,
	                LAUNCH_MEDIA_LOGIN_DONE);
	g_assert_no_error(error);
	g_assert_cmpstr(token, ==, JF_APIKEY);
	g_assert_cmpstr(target->user_id, ==, "u1");
	g_clear_pointer(&token, g_free);
	launch_media_login_free(g_steal_pointer(&login));
	/* several users and none named: say so */
	login = launch_media_login_new(LAUNCH_MEDIA_LOGIN_TOKEN, NULL, JF_APIKEY);
	g_assert_cmpint(launch_media_manager_login_finish(f->media, target, login, &token, NULL, &error), ==,
	                LAUNCH_MEDIA_LOGIN_FAILED);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
	g_clear_error(&error);
	launch_media_login_free(g_steal_pointer(&login));

	/* Quick Connect: a code, two "not yet", then the token */
	g_mutex_lock(&fakes.lock);
	fakes.quick_polls = 2;
	g_mutex_unlock(&fakes.lock);
	login = launch_media_login_new(LAUNCH_MEDIA_LOGIN_QUICK_CONNECT, NULL, NULL);
	g_assert_true(launch_media_manager_login_begin(f->media, target, login, NULL, &error));
	g_assert_no_error(error);
	g_assert_cmpstr(login->code, ==, "424242");
	g_assert_cmpstr(login->link, ==, url);
	g_assert_cmpint(login->expires, >, 0);
	do
	{
		status = launch_media_manager_login_finish(f->media, target, login, &token, NULL, &error);
		polls++;
	}
	while (status == LAUNCH_MEDIA_LOGIN_PENDING && polls < 10);
	g_assert_no_error(error);
	g_assert_cmpint(status, ==, LAUNCH_MEDIA_LOGIN_DONE);
	g_assert_cmpuint(polls, ==, 3);
	g_assert_cmpstr(token, ==, JF_TOKEN);
	g_assert_cmpstr(target->name, ==, "Home jf1");
}

/* Plex: the plex.tv PIN, discovery, and the address that answers */
static void
test_plex_login(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchMediaServer) target = NULL;
	g_autoptr(LaunchMediaLogin) login = NULL;
	g_autoptr(GPtrArray) found = NULL;
	g_autofree gchar *account = NULL;
	g_autofree gchar *expected = NULL;
	LaunchMediaDiscovered *den;
	LaunchMediaLoginStatus status;
	guint polls = 0;

	(void)data;
	target = launch_media_manager_new_server(f->media, "plex", NULL, NULL, &error);
	g_assert_no_error(error);
	g_mutex_lock(&fakes.lock);
	fakes.pin_polls = 1;
	g_mutex_unlock(&fakes.lock);

	login = launch_media_login_new(LAUNCH_MEDIA_LOGIN_PIN, NULL, NULL);
	g_assert_true(launch_media_manager_login_begin(f->media, target, login, NULL, &error));
	g_assert_no_error(error);
	g_assert_cmpstr(login->handle, ==, "4242");
	g_assert_true(g_str_has_prefix(login->link, "https://app.plex.tv/auth#?clientID="));
	g_assert_nonnull(strstr(login->link, target->device_id));
	g_assert_nonnull(strstr(login->link, "code=longstrongcode"));
	g_assert_cmpuint(count_requests("POST /plex-tv/api/v2/pins", "strong=true", NULL), ==, 1);
	do
	{
		status = launch_media_manager_login_finish(f->media, target, login, &account, NULL, &error);
		polls++;
	}
	while (status == LAUNCH_MEDIA_LOGIN_PENDING && polls < 10);
	g_assert_cmpint(status, ==, LAUNCH_MEDIA_LOGIN_DONE);
	g_assert_cmpuint(polls, ==, 2);
	g_assert_cmpstr(account, ==, PLEX_ACCOUNT);

	/* only servers are offered, each with its own token, local first */
	found = launch_media_manager_discover(f->media, target, account, NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(found->len, ==, 1);
	den = g_ptr_array_index(found, 0);
	g_assert_cmpstr(den->name, ==, "Plex Den");
	g_assert_cmpstr(den->token, ==, PLEX_TOKEN);
	g_assert_true(den->owned);
	g_assert_cmpuint(g_strv_length(den->uris), ==, 4);
	g_assert_true(g_str_has_suffix(den->uris[0], "/plex-dead"));
	g_assert_true(g_str_has_suffix(den->uris[1], "/plex1"));
	g_assert_true(g_str_has_suffix(den->uris[2], "/plex-remote-dead"));
	g_assert_cmpstr(den->uris[3], ==, "https://relay.invalid:443");

	/* the dead local address is skipped; the relay is never tried */
	g_assert_true(launch_media_manager_choose_address(f->media, target, den, NULL, &error));
	g_assert_no_error(error);
	expected = g_strdup_printf("%s/plex1", fake.base);
	g_assert_cmpstr(target->url, ==, expected);
	g_assert_cmpstr(target->name, ==, "Plex Den");
	g_assert_cmpstr(target->machine_id, ==, "mach1");
	g_assert_true(launch_media_manager_add_server(f->media, target, den->token, &error));
	g_assert_no_error(error);
	{
		g_autofree gchar *info = launch_media_manager_test_server(f->media, target->id, NULL, &error);

		g_assert_cmpstr(info, ==, "Plex 1.41.3 on Plex Den");
	}
	/* a token that does not open the server */
	launch_media_login_free(g_steal_pointer(&login));
	login = launch_media_login_new(LAUNCH_MEDIA_LOGIN_TOKEN, NULL, "nope");
	g_assert_cmpint(launch_media_manager_login_finish(f->media, target, login, NULL, NULL, &error), ==,
	                LAUNCH_MEDIA_LOGIN_FAILED);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_AUTH);
}

/* -- sync ----------------------------------------------------------------------- */

static void
test_sync(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *jf1 = NULL;
	g_autofree gchar *jf2 = NULL;
	g_autofree gchar *px = NULL;
	g_autofree gchar *year = NULL;
	g_autofree gchar *position = NULL;
	g_autofree gchar *genres = NULL;
	g_autofree gchar *server_name = NULL;
	g_autoptr(LaunchArtwork) cover = NULL;
	g_autoptr(LaunchArtwork) plex_cover = NULL;
	g_autoptr(LaunchMediaServer) after = NULL;
	LaunchItem *arrival;
	LaunchItem *arrival2;
	LaunchItem *firefly;
	LaunchItem *album;
	LaunchItem *dune;
	guint added;
	guint updated;
	guint removed;
	guint removed_items;

	(void)data;
	jf1 = add_server(f, "jellyfin", "jf1", "Living room");
	jf2 = add_server(f, "jellyfin", "jf2", "Parents");
	px = add_server(f, "plex", "plex1", "Den");
	g_mutex_lock(&fakes.lock);
	fakes.plex_busy = 1;
	g_mutex_unlock(&fakes.lock);

	g_assert_true(launch_media_manager_sync(f->media, NULL, TRUE, NULL, &added, &updated, &removed, &error));
	g_assert_no_error(error);
	/* 3 + (230 fillers + Signal Garden) + 2 */
	g_assert_cmpuint(added, ==, 3 + FILLERS + 1 + 2);
	g_assert_cmpuint(removed, ==, 0);
	/* jf2 was paged: two pages of 200 */
	g_assert_cmpuint(count_requests("/jf2/Items", "startIndex=0", NULL), ==, 1);
	g_assert_cmpuint(count_requests("/jf2/Items", "startIndex=200", NULL), ==, 1);
	/* Plex answered 503 once while "starting" and was asked again */
	g_assert_cmpint(fakes.plex_503s, ==, 1);

	/* the same film on two servers is two items, kept apart by the server id */
	arrival = media_item(f, "jellyfin", jf1, "m1");
	arrival2 = media_item(f, "jellyfin", jf2, "m1");
	g_assert_nonnull(arrival);
	g_assert_nonnull(arrival2);
	g_assert_true(arrival != arrival2);
	g_assert_cmpint(launch_item_get_kind(arrival), ==, LAUNCH_ITEM_KIND_MOVIE);
	firefly = media_item(f, "jellyfin", jf1, "s1");
	g_assert_cmpint(launch_item_get_kind(firefly), ==, LAUNCH_ITEM_KIND_SHOW);
	album = media_item(f, "jellyfin", jf1, "a1");
	g_assert_cmpint(launch_item_get_kind(album), ==, LAUNCH_ITEM_KIND_ALBUM);
	dune = media_item(f, "plex", px, "pm1");
	g_assert_nonnull(dune);
	g_assert_nonnull(media_item(f, "plex", px, "ps1"));
	g_assert_cmpstr(launch_item_get_description(arrival), ==, "Gardeners decode a signal.");

	/* fields, with the provider as their source */
	year = launch_library_get_metadata(f->library, launch_item_get_id(arrival), "year");
	g_assert_cmpstr(year, ==, "2016");
	genres = launch_library_get_metadata(f->library, launch_item_get_id(arrival), "genres");
	g_assert_cmpstr(genres, ==, "Drama, Sci-Fi");
	position = launch_library_get_metadata(f->library, launch_item_get_id(arrival), "media_position");
	g_assert_cmpstr(position, ==, "60000");
	server_name = launch_library_get_metadata(f->library, launch_item_get_id(dune), "server");
	g_assert_cmpstr(server_name, ==, "Den");
	/* in progress: playing */
	g_assert_cmpint(launch_item_get_status(arrival), ==, LAUNCH_ITEM_STATUS_PLAYING);

	/* artwork was downloaded: Plex's with the token header, Jellyfin's without */
	cover = launch_library_get_artwork(f->library, launch_item_get_id(arrival), LAUNCH_ARTWORK_COVER);
	g_assert_nonnull(cover);
	g_assert_true(g_file_test(cover->path, G_FILE_TEST_IS_REGULAR));
	plex_cover = launch_library_get_artwork(f->library, launch_item_get_id(dune), LAUNCH_ARTWORK_COVER);
	g_assert_nonnull(plex_cover);
	g_assert_cmpint(fakes.unauthorized_images, ==, 0);
	g_assert_null(strstr(plex_cover->path, PLEX_TOKEN));

	/* the next sync asks only for changes (both kinds), and the user's own
	 * value of a field is never replaced */
	g_assert_true(launch_library_set_metadata(f->library, launch_item_get_id(arrival), "year", "1999", NULL, &error));
	g_assert_true(launch_media_manager_sync(f->media, NULL, FALSE, NULL, &added, &updated, &removed, &error));
	g_assert_no_error(error);
	g_assert_cmpuint(added, ==, 0);
	/* once per library: jf1 lists Films, Series and Music (its collection
	 * view only regroups them) */
	g_assert_cmpuint(count_requests("/jf1/Items", "minDateLastSaved=", NULL), ==, 3);
	g_assert_cmpuint(count_requests("/jf1/Items", "minDateLastSavedForUser=", NULL), ==, 3);
	g_assert_cmpuint(count_requests("/jf1/Items", "parentId=v-box", NULL), ==, 0);
	g_assert_cmpuint(count_requests("/plex1/library/sections/1/all", "updatedAt%3E%3E=", NULL), ==, 1);
	g_assert_cmpuint(count_requests("/plex1/library/sections/1/all", "lastViewedAt%3E%3E=", NULL), ==, 1);
	g_free(year);
	year = launch_library_get_metadata(f->library, launch_item_get_id(arrival), "year");
	g_assert_cmpstr(year, ==, "1999");
	/* an incremental sync never removes */
	g_assert_nonnull(media_item(f, "jellyfin", jf1, "a1"));
	after = launch_media_manager_get_server(f->media, jf1);
	g_assert_cmpint(after->last_sync, >, 0);

	/* a full sync removes what the server no longer has, only from it */
	g_mutex_lock(&fakes.lock);
	fakes.drop_album = TRUE;
	g_mutex_unlock(&fakes.lock);
	g_assert_true(launch_media_manager_sync(f->media, "Living room", TRUE, NULL, &added, &updated, &removed, &error));
	g_assert_no_error(error);
	g_assert_cmpuint(removed, ==, 1);
	g_assert_null(media_item(f, "jellyfin", jf1, "a1"));
	g_assert_nonnull(media_item(f, "jellyfin", jf2, "m1"));

	/* an unreachable server fails alone; its items stay */
	{
		g_autoptr(LaunchMediaServer) dead = launch_media_manager_get_server(f->media, jf2);

		g_free(dead->url);
		dead->url = g_strdup("http://127.0.0.1:1");
		g_assert_true(launch_media_manager_update_server(f->media, dead, &error));
		g_assert_true(launch_media_manager_sync(f->media, NULL, TRUE, NULL, NULL, NULL, &removed, &error));
		g_assert_no_error(error);
		g_assert_cmpuint(removed, ==, 0);
		g_assert_nonnull(media_item(f, "jellyfin", jf2, "f000"));
		/* alone, it is an error */
		g_assert_false(launch_media_manager_sync(f->media, jf2, FALSE, NULL, NULL, NULL, NULL, &error));
		g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NETWORK);
		g_clear_error(&error);
	}

	/* removing a server removes its items */
	g_assert_true(launch_media_manager_remove_server(f->media, jf2, &removed_items, &error));
	g_assert_cmpuint(removed_items, ==, FILLERS + 1);
	g_assert_null(media_item(f, "jellyfin", jf2, "m1"));
	g_assert_nonnull(media_item(f, "jellyfin", jf1, "m1"));
}

/* the async sync merges on the main context and says so */
static guint synced_signals;

static void
on_synced(
	LaunchMediaManager *media,
	const gchar        *server_id,
	guint               added,
	guint               updated,
	guint               removed,
	gpointer            user_data
){
	(void)media;
	(void)server_id;
	(void)updated;
	(void)removed;
	(void)user_data;
	synced_signals += added > 0;
}

static void
on_sync_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	Fixture *f = user_data;
	g_autoptr(GError) error = NULL;
	guint added = 0;

	g_assert_true(launch_media_manager_sync_finish(LAUNCH_MEDIA_MANAGER(source), result, &added, NULL, NULL, &error));
	g_assert_no_error(error);
	g_assert_cmpuint(added, ==, 5);
	g_main_loop_quit(f->loop);
}

static void
test_sync_async(
	Fixture       *f,
	gconstpointer  data
){
	g_autofree gchar *jf1 = NULL;
	g_autofree gchar *px = NULL;
	g_autoptr(GError) error = NULL;

	(void)data;
	jf1 = add_server(f, "jellyfin", "jf1", "Living room");
	px = add_server(f, "plex", "plex1", "Den");
	synced_signals = 0;
	g_signal_connect(f->media, "synced", G_CALLBACK(on_synced), NULL);
	launch_media_manager_sync_async(f->media, NULL, FALSE, NULL, on_sync_done, f);
	g_main_loop_run(f->loop);
	g_assert_cmpuint(synced_signals, ==, 2);

	/* a backend turned off is not synced (named, it still is) */
	g_assert_true(launch_config_set_from_text(f->config, "media.disabled", "plex", &error));
	g_mutex_lock(&fakes.lock);
	g_ptr_array_set_size(fakes.requests, 0);
	g_mutex_unlock(&fakes.lock);
	g_assert_true(launch_media_manager_sync(f->media, NULL, FALSE, NULL, NULL, NULL, NULL, &error));
	g_assert_cmpuint(count_requests("/plex1/", NULL), ==, 0);
	g_assert_true(launch_media_manager_sync(f->media, "Den", FALSE, NULL, NULL, NULL, NULL, &error));
	g_assert_cmpuint(count_requests("/plex1/", NULL), >, 0);
	/* media off: nothing */
	g_assert_true(launch_config_set_boolean(f->config, "media.enabled", FALSE, &error));
	g_assert_false(launch_media_manager_sync(f->media, NULL, FALSE, NULL, NULL, NULL, NULL, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_SUPPORTED);
}

/* empties the art cache, so the next sync has every picture to download
 * (the tests of one binary share a sandboxed $XDG_CACHE_HOME) */
static void
clear_art_cache(
	void
){
	g_autofree gchar *dir = launch_art_cache_get_dir();
	g_autoptr(GDir) listing = g_dir_open(dir, 0, NULL);
	const gchar *name;

	while (listing != NULL && (name = g_dir_read_name(listing)) != NULL)
	{
		g_autofree gchar *path = g_build_filename(dir, name, NULL);

		g_unlink(path);
	}
}

static guint artwork_steps;

/* every queued picture is in: stop waiting */
static void
on_artwork_fetched(
	LaunchMediaManager *media,
	const gchar        *server_id,
	guint               stored,
	guint               remaining,
	gpointer            user_data
){
	Fixture *f = user_data;

	(void)server_id;
	(void)stored;
	artwork_steps++;
	if (remaining == 0 && !launch_media_manager_is_fetching_artwork(media))
		g_main_loop_quit(f->loop);
}

/* a sync finished: quit (its counts were checked by the caller's data) */
static void
on_sync_quit(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	Fixture *f = user_data;
	g_autoptr(GError) error = NULL;

	g_assert_true(launch_media_manager_sync_finish(LAUNCH_MEDIA_MANAGER(source), result, NULL, NULL, NULL, &error));
	g_assert_no_error(error);
	g_main_loop_quit(f->loop);
}

/* a sync stores its items before any picture has arrived (a library of
 * thousands is browsable in seconds); the artwork follows in the
 * background, and a picture already cached is used at once */
static void
test_sync_artwork_after(
	Fixture       *f,
	gconstpointer  data
){
	g_autofree gchar *jf1 = NULL;
	g_autofree gchar *jf2 = NULL;
	g_autoptr(LaunchArtwork) before = NULL;
	g_autoptr(LaunchArtwork) after = NULL;
	g_autoptr(LaunchArtwork) filler = NULL;
	g_autoptr(LaunchArtwork) again = NULL;
	g_autofree gchar *filler_ref = NULL;
	LaunchItem *arrival;
	guint images;

	(void)data;
	clear_art_cache();
	jf1 = add_server(f, "jellyfin", "jf1", "Living room");
	jf2 = add_server(f, "jellyfin", "jf2", "Parents");
	g_signal_connect(f->media, "artwork-fetched", G_CALLBACK(on_artwork_fetched), f);

	/* the images do not answer: the sync must still finish, with items */
	g_mutex_lock(&fakes.lock);
	fakes.hold_images = TRUE;
	g_mutex_unlock(&fakes.lock);
	launch_media_manager_sync_async(f->media, NULL, TRUE, NULL, on_sync_quit, f);
	g_main_loop_run(f->loop);
	arrival = media_item(f, "jellyfin", jf1, "m1");
	g_assert_nonnull(arrival);
	/* jf2 lists more than one merge slice: all of it is in */
	g_assert_nonnull(media_item(f, "jellyfin", jf2, "f229"));
	before = launch_library_get_artwork(f->library, launch_item_get_id(arrival), LAUNCH_ARTWORK_COVER);
	g_assert_null(before);
	g_assert_true(launch_media_manager_is_fetching_artwork(f->media));

	/* let the pictures through: they arrive in steps, onto the items */
	artwork_steps = 0;
	g_mutex_lock(&fakes.lock);
	fakes.hold_images = FALSE;
	g_cond_broadcast(&fakes.images_released);
	g_mutex_unlock(&fakes.lock);
	g_main_loop_run(f->loop);
	g_assert_false(launch_media_manager_is_fetching_artwork(f->media));
	g_assert_cmpuint(artwork_steps, >, 1);
	after = launch_library_get_artwork(f->library, launch_item_get_id(arrival), LAUNCH_ARTWORK_COVER);
	g_assert_nonnull(after);
	g_assert_true(g_file_test(after->path, G_FILE_TEST_IS_REGULAR));
	filler_ref = g_strdup("f229");
	filler = launch_library_get_artwork(f->library,
	                                    launch_item_get_id(media_item(f, "jellyfin", jf2, filler_ref)),
	                                    LAUNCH_ARTWORK_HERO);
	g_assert_nonnull(filler);

	/* a new item whose pictures are cached gets them in the merge itself:
	 * remove one and sync again, no image is asked for */
	g_assert_true(launch_library_remove_item(f->library, launch_item_get_id(arrival), NULL));
	images = count_requests("/Images/", NULL);
	launch_media_manager_sync_async(f->media, jf1, TRUE, NULL, on_sync_quit, f);
	g_main_loop_run(f->loop);
	arrival = media_item(f, "jellyfin", jf1, "m1");
	g_assert_nonnull(arrival);
	again = launch_library_get_artwork(f->library, launch_item_get_id(arrival), LAUNCH_ARTWORK_COVER);
	g_assert_nonnull(again);
	g_assert_false(launch_media_manager_is_fetching_artwork(f->media));
	g_assert_cmpuint(count_requests("/Images/", NULL), ==, images);
}

/* an entry named with spaces only gets a readable title, not a blank row */
static void
test_sync_blank_title(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *jf1 = NULL;
	LaunchItem *album;

	(void)data;
	jf1 = add_server(f, "jellyfin", "jf1", "Living room");
	g_mutex_lock(&fakes.lock);
	fakes.blank_album = TRUE;
	g_mutex_unlock(&fakes.lock);
	g_assert_true(launch_media_manager_sync(f->media, jf1, TRUE, NULL, NULL, NULL, NULL, &error));
	g_assert_no_error(error);
	album = media_item(f, "jellyfin", jf1, "a1");
	g_assert_nonnull(album);
	g_assert_cmpstr(launch_item_get_title(album), ==, "The Quiet Quartet — untitled album");
}

static guint libraries_changed;

static void
on_libraries_changed(
	LaunchMediaManager *media,
	gpointer            user_data
){
	(void)media;
	(void)user_data;
	libraries_changed++;
}

/* the library of one library row, by name */
static const LaunchMediaLibrary *
library_named(
	GPtrArray   *libraries,
	const gchar *name
){
	guint i;

	for (i = 0; i < libraries->len; i++)
	{
		const LaunchMediaLibrary *library = g_ptr_array_index(libraries, i);

		if (g_strcmp0(library->name, name) == 0)
			return library;
	}
	return NULL;
}

/* a named library's kind, or -1 when there is none */
static gint
kind_named(
	GPtrArray   *libraries,
	const gchar *name
){
	const LaunchMediaLibrary *library = library_named(libraries, name);

	return library != NULL ? (gint)library->kind : -1;
}

/* a named library's item count, or -1 when there is none */
static gint
items_named(
	GPtrArray   *libraries,
	const gchar *name
){
	const LaunchMediaLibrary *library = library_named(libraries, name);

	return library != NULL ? (gint)library->items : -1;
}

/* each server's libraries (Jellyfin views, Plex sections), the library of
 * each item, the "show in All items" switch kept across syncs, and a
 * library the server drops */
static void
test_libraries(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *jf1 = NULL;
	g_autofree gchar *px = NULL;
	g_autofree gchar *library_id = NULL;
	g_autofree gchar *name = NULL;
	g_autoptr(GPtrArray) libraries = NULL;
	g_autoptr(GPtrArray) plex_libraries = NULL;
	g_autoptr(LaunchMediaLibrary) music = NULL;
	g_autoptr(LaunchMediaLibrary) unknown = NULL;
	const LaunchMediaLibrary *films;
	LaunchItem *album;
	LaunchItem *film;

	(void)data;
	jf1 = add_server(f, "jellyfin", "jf1", "Living room");
	px = add_server(f, "plex", "plex1", "Den");
	g_mutex_lock(&fakes.lock);
	fakes.plex_music = TRUE;
	g_mutex_unlock(&fakes.lock);
	libraries_changed = 0;
	g_signal_connect(f->media, "libraries-changed", G_CALLBACK(on_libraries_changed), NULL);
	g_assert_true(launch_media_manager_sync(f->media, NULL, TRUE, NULL, NULL, NULL, NULL, &error));
	g_assert_no_error(error);
	g_assert_cmpuint(libraries_changed, >, 0);

	/* Jellyfin: the views that hold items, in the server's order; the
	 * collection view only regroups them and is left out */
	libraries = launch_media_manager_list_libraries(f->media, jf1);
	g_assert_cmpuint(libraries->len, ==, 3);
	films = g_ptr_array_index(libraries, 0);
	g_assert_cmpstr(films->id, ==, "v-movies");
	g_assert_cmpstr(films->server_id, ==, jf1);
	g_assert_cmpint(films->kind, ==, LAUNCH_MEDIA_LIBRARY_MOVIES);
	g_assert_cmpuint(films->items, ==, 1);
	g_assert_true(films->in_all_items);
	g_assert_cmpint(kind_named(libraries, "Series"), ==, LAUNCH_MEDIA_LIBRARY_SHOWS);
	g_assert_cmpint(kind_named(libraries, "Music"), ==, LAUNCH_MEDIA_LIBRARY_MUSIC);
	g_assert_null(library_named(libraries, "Collections"));
	/* Plex: its sections, photos left out */
	plex_libraries = launch_media_manager_list_libraries(f->media, "Den");
	g_assert_cmpuint(plex_libraries->len, ==, 3);
	g_assert_cmpint(kind_named(plex_libraries, "Music"), ==, LAUNCH_MEDIA_LIBRARY_MUSIC);
	g_assert_cmpint(items_named(plex_libraries, "Music"), ==, 1);

	/* each item knows its library (id and name as metadata) */
	album = media_item(f, "jellyfin", jf1, "a1");
	film = media_item(f, "jellyfin", jf1, "m1");
	library_id = launch_media_manager_get_item_library(f->media, album);
	g_assert_cmpstr(library_id, ==, "v-music");
	name = launch_library_get_metadata(f->library, launch_item_get_id(album), "media_library_name");
	g_assert_cmpstr(name, ==, "Music");
	g_clear_pointer(&library_id, g_free);
	library_id = launch_media_manager_get_item_library(f->media, media_item(f, "plex", px, "pa1"));
	g_assert_cmpstr(library_id, ==, "4");

	/* switched out of All items, by name: only that library's items */
	g_assert_true(launch_media_manager_item_in_all_items(f->media, album));
	libraries_changed = 0;
	g_assert_true(launch_media_manager_set_library_in_all_items(f->media, "Living room", "music", FALSE, &error));
	g_assert_no_error(error);
	g_assert_cmpuint(libraries_changed, ==, 1);
	g_assert_false(launch_media_manager_item_in_all_items(f->media, album));
	g_assert_true(launch_media_manager_item_in_all_items(f->media, film));
	g_assert_true(launch_media_manager_item_in_all_items(f->media, media_item(f, "plex", px, "pa1")));
	music = launch_media_manager_find_library(f->media, jf1, "v-music");
	g_assert_false(music->in_all_items);

	/* unknown names */
	unknown = launch_media_manager_find_library(f->media, jf1, "Podcasts");
	g_assert_null(unknown);
	g_assert_false(launch_media_manager_set_library_in_all_items(f->media, jf1, "Podcasts", FALSE, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND);
	g_clear_error(&error);
	g_assert_false(launch_media_manager_set_library_in_all_items(f->media, "Attic", "Music", FALSE, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND);
	g_clear_error(&error);

	/* a sync keeps your switch */
	g_assert_true(launch_media_manager_sync(f->media, jf1, TRUE, NULL, NULL, NULL, NULL, &error));
	g_clear_pointer(&music, launch_media_library_free);
	music = launch_media_manager_find_library(f->media, jf1, "Music");
	g_assert_nonnull(music);
	g_assert_false(music->in_all_items);
	g_assert_false(launch_media_manager_item_in_all_items(f->media, media_item(f, "jellyfin", jf1, "a1")));

	/* the server drops its music library: gone, and (full sync) its album */
	g_mutex_lock(&fakes.lock);
	fakes.drop_music_view = TRUE;
	g_mutex_unlock(&fakes.lock);
	g_assert_true(launch_media_manager_sync(f->media, jf1, TRUE, NULL, NULL, NULL, NULL, &error));
	g_assert_no_error(error);
	g_clear_pointer(&libraries, g_ptr_array_unref);
	libraries = launch_media_manager_list_libraries(f->media, jf1);
	g_assert_cmpuint(libraries->len, ==, 2);
	g_assert_null(library_named(libraries, "Music"));
	g_assert_null(media_item(f, "jellyfin", jf1, "a1"));

	/* removing the server removes its libraries */
	g_assert_true(launch_media_manager_remove_server(f->media, jf1, NULL, &error));
	g_assert_no_error(error);
	g_clear_pointer(&libraries, g_ptr_array_unref);
	libraries = launch_library_list_media_libraries(f->library, jf1);
	g_assert_cmpuint(libraries->len, ==, 0);
}

/* a server synced before libraries were known (here: one that listed no
 * views) is listed whole once they are, so every item learns its library;
 * after that, syncs are incremental again */
static void
test_libraries_upgrade(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *jf1 = NULL;
	g_autofree gchar *library_id = NULL;

	(void)data;
	jf1 = add_server(f, "jellyfin", "jf1", "Living room");
	g_mutex_lock(&fakes.lock);
	fakes.no_views = TRUE;
	g_mutex_unlock(&fakes.lock);
	g_assert_true(launch_media_manager_sync(f->media, jf1, TRUE, NULL, NULL, NULL, NULL, &error));
	g_assert_no_error(error);
	library_id = launch_media_manager_get_item_library(f->media, media_item(f, "jellyfin", jf1, "m1"));
	g_assert_null(library_id);
	/* listed whole, with no parent */
	g_assert_cmpuint(count_requests("/jf1/Items", "parentId=v-", NULL), ==, 0);

	/* the server has views now: an ordinary (incremental) sync is full once */
	g_mutex_lock(&fakes.lock);
	fakes.no_views = FALSE;
	g_ptr_array_set_size(fakes.requests, 0);
	g_mutex_unlock(&fakes.lock);
	g_assert_true(launch_media_manager_sync(f->media, jf1, FALSE, NULL, NULL, NULL, NULL, &error));
	g_assert_no_error(error);
	g_assert_cmpuint(count_requests("/jf1/Items", "minDateLastSaved", NULL), ==, 0);
	library_id = launch_media_manager_get_item_library(f->media, media_item(f, "jellyfin", jf1, "s1"));
	g_assert_cmpstr(library_id, ==, "v-shows");
	g_clear_pointer(&library_id, g_free);

	/* and incremental from then on */
	g_mutex_lock(&fakes.lock);
	g_ptr_array_set_size(fakes.requests, 0);
	g_mutex_unlock(&fakes.lock);
	g_assert_true(launch_media_manager_sync(f->media, jf1, FALSE, NULL, NULL, NULL, NULL, &error));
	g_assert_cmpuint(count_requests("/jf1/Items", "minDateLastSaved=", NULL), ==, 3);
}

/* what "All items" leaves out: hidden items, kinds, providers, tags, and
 * libraries switched out (launch_app_item_in_all_items) */
static void
test_all_items(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchConfig) config = NULL;
	g_autoptr(LaunchApp) app = NULL;
	g_autoptr(LaunchItem) game = NULL;
	g_autofree gchar *db = NULL;
	g_autofree gchar *jf1 = NULL;
	LaunchMediaManager *media;
	LaunchLibrary *library;
	LaunchItem *album;
	LaunchItem *film;
	LaunchItem *added;
	const gchar *kinds[] = { "album", NULL };
	const gchar *providers[] = { "path", NULL };
	const gchar *tags[] = { "work", NULL };
	const gchar *none[] = { NULL };

	(void)data;
	db = g_build_filename(f->dir, "app.db", NULL);
	config = launch_config_new();
	g_assert_true(launch_config_set_string(config, "library.database", db, &error));
	g_assert_true(launch_config_set_boolean(config, "library.scan_on_start", FALSE, &error));
	app = launch_app_new(config);
	g_assert_true(launch_app_startup(app, &error));
	g_assert_no_error(error);
	media = launch_app_get_media(app);
	library = launch_app_get_library(app);
	jf1 = add_server_to(media, "jellyfin", "jf1", "Living room");
	g_assert_true(launch_media_manager_sync(media, jf1, TRUE, NULL, NULL, NULL, NULL, &error));
	g_assert_no_error(error);
	{
		g_autofree gchar *ref = g_strdup_printf("%s:a1", jf1);
		g_autofree gchar *film_ref = g_strdup_printf("%s:m1", jf1);

		album = launch_library_find_item(library, "jellyfin", ref);
		film = launch_library_find_item(library, "jellyfin", film_ref);
	}
	game = launch_item_new("Quiet Hills", LAUNCH_ITEM_KIND_GAME, "path", "/games/quiet-hills");
	g_assert_true(launch_library_add_item(library, game, NULL, &error));
	added = launch_library_get_item_by_id(library, launch_item_get_id(game));

	/* nothing configured: everything */
	g_assert_true(launch_app_item_in_all_items(app, album));
	g_assert_true(launch_app_item_in_all_items(app, film));
	g_assert_true(launch_app_item_in_all_items(app, added));

	/* a kind */
	g_assert_true(launch_config_set_string_list(config, "all_items.hide_kinds", kinds, &error));
	g_assert_false(launch_app_item_in_all_items(app, album));
	g_assert_true(launch_app_item_in_all_items(app, film));
	g_assert_true(launch_config_set_string_list(config, "all_items.hide_kinds", none, &error));

	/* a provider */
	g_assert_true(launch_config_set_string_list(config, "all_items.hide_providers", providers, &error));
	g_assert_false(launch_app_item_in_all_items(app, added));
	g_assert_true(launch_app_item_in_all_items(app, album));
	g_assert_true(launch_config_set_string_list(config, "all_items.hide_providers", none, &error));

	/* a tag */
	g_assert_true(launch_library_add_tag(library, launch_item_get_id(added), "work", &error));
	g_assert_true(launch_config_set_string_list(config, "all_items.hide_tags", tags, &error));
	g_assert_false(launch_app_item_in_all_items(app, added));
	g_assert_true(launch_config_set_string_list(config, "all_items.hide_tags", none, &error));
	g_assert_true(launch_app_item_in_all_items(app, added));

	/* hidden, unless hidden items are shown */
	launch_item_set_hidden(added, TRUE);
	g_assert_true(launch_library_save_item(library, added, &error));
	g_assert_false(launch_app_item_in_all_items(app, added));
	g_assert_true(launch_config_set_boolean(config, "ui.show_hidden", TRUE, &error));
	g_assert_true(launch_app_item_in_all_items(app, added));

	/* a library switched out */
	g_assert_true(launch_media_manager_set_library_in_all_items(media, jf1, "Music", FALSE, &error));
	g_assert_false(launch_app_item_in_all_items(app, album));
	g_assert_true(launch_app_item_in_all_items(app, film));
	g_assert_no_error(error);
}

static guint queued_done;

static void
on_queued_synced(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	Fixture *f = user_data;
	g_autoptr(GError) error = NULL;

	g_assert_true(launch_media_manager_sync_finish(LAUNCH_MEDIA_MANAGER(source), result, NULL, NULL, NULL, &error));
	g_assert_no_error(error);
	if (++queued_done == 3)
		g_main_loop_quit(f->loop);
}

/* syncs asked for while one runs wait their turn: each runs, one at a
 * time, and every caller hears back */
static void
test_sync_queued(
	Fixture       *f,
	gconstpointer  data
){
	g_autofree gchar *jf1 = NULL;

	(void)data;
	jf1 = add_server(f, "jellyfin", "jf1", "Living room");
	g_mutex_lock(&fakes.lock);
	g_ptr_array_set_size(fakes.requests, 0);
	g_mutex_unlock(&fakes.lock);
	queued_done = 0;
	launch_media_manager_sync_async(f->media, NULL, TRUE, NULL, on_queued_synced, f);
	launch_media_manager_sync_async(f->media, jf1, FALSE, NULL, on_queued_synced, f);
	launch_media_manager_sync_async(f->media, "Living room", TRUE, NULL, on_queued_synced, f);
	g_main_loop_run(f->loop);
	g_assert_cmpuint(queued_done, ==, 3);
	/* three listings of jf1's three libraries (the incremental one makes
	 * two passes each): 3 + 6 + 3 */
	g_assert_cmpuint(count_requests("/jf1/Items", "startIndex=0", NULL), ==, 12);
	g_assert_nonnull(media_item(f, "jellyfin", jf1, "m1"));
}

/* -- browsing -------------------------------------------------------------------- */

static void
test_children_and_continue(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *jf1 = NULL;
	g_autofree gchar *px = NULL;
	g_autoptr(GPtrArray) seasons = NULL;
	g_autoptr(GPtrArray) episodes = NULL;
	g_autoptr(GPtrArray) tracks = NULL;
	g_autoptr(GPtrArray) next = NULL;
	g_autoptr(GPtrArray) cached = NULL;
	g_autoptr(LaunchMediaEntry) found = NULL;
	LaunchMediaEntry *entry;
	LaunchItem *firefly;
	guint asked;

	(void)data;
	jf1 = add_server(f, "jellyfin", "jf1", "Living room");
	px = add_server(f, "plex", "plex1", "Den");
	g_assert_true(launch_media_manager_sync(f->media, NULL, TRUE, NULL, NULL, NULL, NULL, &error));
	firefly = media_item(f, "jellyfin", jf1, "s1");

	seasons = launch_media_manager_list_children(f->media, firefly, NULL, NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(seasons->len, ==, 1);
	entry = g_ptr_array_index(seasons, 0);
	g_assert_cmpint(entry->kind, ==, LAUNCH_MEDIA_ENTRY_SEASON);
	g_assert_cmpint(entry->index, ==, 1);
	g_assert_cmpstr(entry->server_id, ==, jf1);
	episodes = launch_media_manager_list_children(f->media, firefly, entry->ref, NULL, &error);
	g_assert_cmpuint(episodes->len, ==, 3);
	entry = g_ptr_array_index(episodes, 1);
	g_assert_cmpstr(entry->title, ==, "The Long Haul");
	g_assert_cmpint(entry->parent_index, ==, 1);
	g_assert_cmpint(entry->position, ==, 30000);
	g_assert_cmpint(entry->duration, ==, 2600000);
	g_assert_true(((LaunchMediaEntry *)g_ptr_array_index(episodes, 0))->played);
	tracks = launch_media_manager_list_children(f->media, media_item(f, "jellyfin", jf1, "a1"), NULL, NULL, &error);
	g_assert_cmpuint(tracks->len, ==, 2);
	g_assert_cmpint(((LaunchMediaEntry *)g_ptr_array_index(tracks, 1))->kind, ==, LAUNCH_MEDIA_ENTRY_TRACK);

	/* S01E02 finds the episode; the entry leads back to its show */
	found = launch_media_manager_find_entry(f->media, firefly, "S01E02", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(found->ref, ==, "e2");
	g_assert_true(launch_media_manager_get_entry_item(f->media, found) == firefly);
	launch_media_entry_free(g_steal_pointer(&found));
	found = launch_media_manager_find_entry(f->media, firefly, "e3", NULL, &error);
	g_assert_cmpstr(found->title, ==, "Salvage");
	launch_media_entry_free(g_steal_pointer(&found));
	found = launch_media_manager_find_entry(f->media, firefly, "S02E01", NULL, &error);
	g_assert_null(found);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND);
	g_clear_error(&error);
	/* a movie has no children on the fake, so no entries */
	g_assert_null(launch_media_manager_get_cached_continue(f->media));

	/* continue watching: both servers, newest first, then cached */
	next = launch_media_manager_list_continue(f->media, FALSE, NULL, &error);
	g_assert_no_error(error);
	/* jf1: Signal Garden (resume) + e2 (next up); plex: pe2 */
	g_assert_cmpuint(next->len, ==, 3);
	entry = g_ptr_array_index(next, 0);
	g_assert_cmpstr(entry->ref, ==, "pe2");
	g_assert_cmpstr(entry->server_id, ==, px);
	g_assert_cmpstr(entry->series_title, ==, "Ninth Floor");
	g_assert_cmpstr(((LaunchMediaEntry *)g_ptr_array_index(next, 1))->ref, ==, "e2");
	g_assert_cmpstr(((LaunchMediaEntry *)g_ptr_array_index(next, 2))->ref, ==, "m1");
	g_assert_true(launch_media_manager_get_entry_item(f->media, entry) == media_item(f, "plex", px, "ps1"));
	asked = count_requests("/UserItems/Resume", NULL);
	g_ptr_array_unref(launch_media_manager_list_continue(f->media, FALSE, NULL, &error));
	g_assert_cmpuint(count_requests("/UserItems/Resume", NULL), ==, asked);
	cached = launch_media_manager_get_cached_continue(f->media);
	g_assert_cmpuint(cached->len, ==, 3);

	/* watched: on the server, and on the item */
	g_assert_true(launch_media_manager_set_played(f->media, firefly, "e3", TRUE, NULL, &error));
	g_assert_no_error(error);
	g_assert_cmpuint(count_requests("POST /jf1/UserPlayedItems/e3", "userId=u1", NULL), ==, 1);
	g_assert_null(launch_media_manager_get_cached_continue(f->media));
	g_assert_true(launch_media_manager_set_played(f->media, media_item(f, "plex", px, "pm1"), NULL, FALSE, NULL,
	                                              &error));
	g_assert_cmpuint(count_requests("PUT /plex1/:/unscrobble", "key=pm1", NULL), ==, 1);
	g_assert_true(launch_media_manager_set_played(f->media, media_item(f, "plex", px, "pm1"), NULL, TRUE, NULL,
	                                              &error));
	g_assert_cmpint(launch_item_get_status(media_item(f, "plex", px, "pm1")), ==, LAUNCH_ITEM_STATUS_COMPLETED);
}

/* -- queries ------------------------------------------------------------------------ */

/* the text of a query's first row, column @name */
static gchar *
query_cell(
	LaunchLibrary *library,
	const gchar   *text,
	const gchar   *name,
	guint         *rows
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchQueryResult) result = launch_query_run(library, text, &error);
	gint column;

	g_assert_no_error(error);
	*rows = launch_query_result_get_n_rows(result);
	column = launch_query_result_find_column(result, name);
	g_assert_cmpint(column, >=, 0);
	return *rows > 0 ? launch_query_result_get_text(result, 0, (guint)column) : NULL;
}

static void
test_query(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *jf1 = NULL;
	g_autofree gchar *px = NULL;
	g_autofree gchar *cell = NULL;
	g_auto(GStrv) sources = launch_query_list_sources();
	guint rows;

	(void)data;
	g_assert_true(g_strv_contains((const gchar * const *)sources, "media_servers"));
	jf1 = add_server(f, "jellyfin", "jf1", "Living room");
	px = add_server(f, "plex", "plex1", "Den");
	g_assert_true(launch_media_manager_sync(f->media, NULL, TRUE, NULL, NULL, NULL, NULL, &error));

	/* the servers, with their item counts */
	cell = query_cell(f->library, "media_servers | filter backend == \"jellyfin\"", "items", &rows);
	g_assert_cmpuint(rows, ==, 1);
	g_assert_cmpstr(cell, ==, "3");
	g_free(cell);
	cell = query_cell(f->library, "media_servers | sort name", "name", &rows);
	g_assert_cmpuint(rows, ==, 2);
	g_assert_cmpstr(cell, ==, "Den");
	g_free(cell);

	/* in progress, not watched: the "continue" a query can express */
	cell = query_cell(f->library, "items | filter not watched and position > 0 | sort title", "title", &rows);
	g_assert_cmpuint(rows, ==, 2);
	g_assert_cmpstr(cell, ==, "Dust Sea");
	g_free(cell);
	cell = query_cell(f->library, "items | filter kind == \"movie\" and server == \"Den\"", "duration", &rows);
	g_assert_cmpuint(rows, ==, 1);
	g_assert_cmpstr(cell, ==, "9300");
	g_free(cell);
	cell = query_cell(f->library, "items | filter title == \"Signal Garden\"", "year", &rows);
	g_assert_cmpstr(cell, ==, "2016");
	g_free(cell);

	/* the library an item came from, and the libraries themselves */
	g_assert_true(g_strv_contains((const gchar * const *)sources, "media_libraries"));
	cell = query_cell(f->library, "items | filter library == \"Music\"", "title", &rows);
	g_assert_cmpuint(rows, ==, 1);
	g_assert_cmpstr(cell, ==, "Blue Hours");
	g_free(cell);
	g_assert_true(launch_media_manager_set_library_in_all_items(f->media, jf1, "Music", FALSE, &error));
	cell = query_cell(f->library, "media_libraries | filter server == \"Living room\" and not in_all_items", "name",
	                  &rows);
	g_assert_cmpuint(rows, ==, 1);
	g_assert_cmpstr(cell, ==, "Music");
	g_free(cell);
	cell = query_cell(f->library, "media_libraries | filter kind == \"movies\" and server == \"Den\"", "items", &rows);
	g_assert_cmpuint(rows, ==, 1);
	g_assert_cmpstr(cell, ==, "1");
}

/* -- playback ---------------------------------------------------------------------- */

/* the command of a launch with optional provider data */
static LaunchCommand *
command_for(
	Fixture     *f,
	LaunchItem  *item,
	const gchar *provider_data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchProfile) profile = NULL;
	g_autoptr(LaunchProfile) copy = NULL;
	LaunchCommand *command;

	profile = launch_library_find_profile(f->library, launch_item_get_id(item), NULL, &error);
	g_assert_no_error(error);
	copy = launch_profile_copy(profile);
	launch_profile_set_provider_data(copy, provider_data != NULL ? provider_data : "");
	command = launch_service_build_command(f->service, item, copy, &error);
	g_assert_no_error(error);
	return command;
}

/* the argument starting with @prefix, or NULL */
static const gchar *
arg_with(
	gchar       **argv,
	const gchar  *prefix
){
	guint i;

	for (i = 0; argv[i] != NULL; i++)
		if (g_str_has_prefix(argv[i], prefix))
			return argv[i];
	return NULL;
}

static gchar *
fake_mpv_dir(
	Fixture *f
){
	g_autofree gchar *helper = NULL;
	g_autofree gchar *bin = g_build_filename(f->dir, "bin", NULL);
	g_autofree gchar *link = g_build_filename(bin, "mpv", NULL);

	helper = g_build_filename(g_getenv("LAUNCH_TEST_OUTDIR"), "fake-mpv", NULL);
	g_assert_true(g_file_test(helper, G_FILE_TEST_IS_EXECUTABLE));
	g_assert_cmpint(g_mkdir_with_parents(bin, 0700), ==, 0);
	g_assert_cmpint(symlink(helper, link), ==, 0);
	return g_steal_pointer(&link);
}

static void
test_commands(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *jf1 = NULL;
	g_autofree gchar *mpv = NULL;
	g_autofree gchar *expected = NULL;
	g_autoptr(LaunchCommand) movie = NULL;
	g_autoptr(LaunchCommand) episode = NULL;
	g_auto(GStrv) argv = NULL;
	guint asked;

	(void)data;
	jf1 = add_server(f, "jellyfin", "jf1", "Living room");
	g_assert_true(launch_media_manager_sync(f->media, NULL, TRUE, NULL, NULL, NULL, NULL, &error));
	mpv = fake_mpv_dir(f);
	g_assert_true(launch_config_set_string(f->config, "media.player", mpv, &error));
	g_assert_true(launch_config_set_from_text(f->config, "media.player_args", "--fullscreen", &error));

	/* a preview names what it will play and asks no server */
	asked = fakes.requests->len;
	movie = command_for(f, media_item(f, "jellyfin", jf1, "m1"), NULL);
	argv = launch_command_get_argv(movie);
	expected = g_strdup_printf("librelaunch-media:%s:m1", jf1);
	g_assert_cmpstr(argv[0], ==, mpv);
	g_assert_cmpstr(argv[1], ==, "--fullscreen");
	g_assert_cmpstr(argv[2], ==, expected);
	g_assert_null(argv[3]);
	g_assert_null(launch_command_get_env(movie, "LAUNCH_MEDIA_PLAYBACK"));
	g_clear_pointer(&argv, g_strfreev);
	g_clear_pointer(&expected, g_free);
	episode = command_for(f, media_item(f, "jellyfin", jf1, "s1"), "entry=e3;start=5000");
	argv = launch_command_get_argv(episode);
	expected = g_strdup_printf("librelaunch-media:%s:s1?entry=e3&start=5000", jf1);
	g_assert_cmpstr(argv[2], ==, expected);
	g_assert_cmpuint(fakes.requests->len, ==, asked);
}

/* plays @item with the fake mpv (which logs its arguments) and returns the log */
static gboolean launched_finished;

static void
on_launched_finished(
	LaunchMediaManager *media,
	gpointer            user_data
){
	(void)media;
	(void)user_data;
	launched_finished = TRUE;
}

static gchar *
play_logged(
	Fixture     *f,
	LaunchItem  *item,
	const gchar *entry,
	gint64       start
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *log = g_build_filename(f->dir, "mpv-args.log", NULL);
	gchar *text = NULL;
	gint64 until;
	gulong handler;

	g_unlink(log);
	g_setenv("FAKE_MPV_LOG", log, TRUE);
	g_setenv("FAKE_MPV_SCRIPT", "", TRUE);
	launched_finished = FALSE;
	handler = g_signal_connect(f->media, "continue-changed", G_CALLBACK(on_launched_finished), NULL);
	g_assert_nonnull(launch_media_manager_play(f->media, item, entry, start, &error));
	g_assert_no_error(error);
	until = g_get_monotonic_time() + 20 * G_USEC_PER_SEC;
	while (!launched_finished && g_get_monotonic_time() < until)
		g_main_context_iteration(NULL, FALSE), g_usleep(5000);
	g_assert_true(launched_finished);
	g_signal_handler_disconnect(f->media, handler);
	g_unsetenv("FAKE_MPV_LOG");
	g_unsetenv("FAKE_MPV_SCRIPT");
	g_file_get_contents(log, &text, NULL, NULL);
	return text != NULL ? text : g_strdup("");
}

/* what the player really gets, for each kind of item */
static void
test_launch_arguments(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *jf1 = NULL;
	g_autofree gchar *px = NULL;
	g_autofree gchar *mpv = NULL;
	g_autofree gchar *other = NULL;
	gchar *log;

	(void)data;
	jf1 = add_server(f, "jellyfin", "jf1", "Living room");
	px = add_server(f, "plex", "plex1", "Den");
	g_assert_true(launch_media_manager_sync(f->media, NULL, TRUE, NULL, NULL, NULL, NULL, &error));
	mpv = fake_mpv_dir(f);
	g_assert_true(launch_config_set_string(f->config, "media.player", mpv, &error));

	/* a movie resumes where it was left; the token is in a 0600 file */
	log = play_logged(f, media_item(f, "jellyfin", jf1, "m1"), NULL, -1);
	g_assert_nonnull(strstr(log, "arg: --start=60.000\n"));
	g_assert_nonnull(strstr(log, "arg: --force-media-title=Signal Garden\n"));
	g_assert_nonnull(strstr(log, "arg: --input-ipc-server="));
	g_assert_nonnull(strstr(log, "/Videos/m1/stream?static=true&mediaSourceId=ms-m1&playSessionId="));
	g_assert_nonnull(strstr(log, "include-mode: 600\n"));
	g_assert_nonnull(strstr(log, "include: http-header-fields-append=Authorization: MediaBrowser "));
	g_assert_nonnull(strstr(log, "Token=\"" JF_TOKEN "\""));
	g_assert_null(strstr(log, "arg: librelaunch-media:"));
	/* the token reaches the player only through the file */
	{
		g_auto(GStrv) lines = g_strsplit(log, "\n", -1);
		guint l;

		for (l = 0; lines[l] != NULL; l++)
			if (g_str_has_prefix(lines[l], "arg: "))
				g_assert_null(strstr(lines[l], JF_TOKEN));
	}
	g_free(log);

	/* a show: its next episode and the rest of its season, no --start */
	log = play_logged(f, media_item(f, "jellyfin", jf1, "s1"), NULL, -1);
	g_assert_null(strstr(log, "arg: --start="));
	g_assert_null(strstr(log, "--force-media-title"));
	g_assert_nonnull(strstr(log, "/Videos/e2/stream"));
	g_assert_nonnull(strstr(log, "/Videos/e3/stream"));
	g_assert_null(strstr(log, "/Videos/e1/stream"));
	g_assert_true(strstr(log, "/Videos/e2/") < strstr(log, "/Videos/e3/"));
	g_free(log);

	/* an album: every track, as audio */
	log = play_logged(f, media_item(f, "jellyfin", jf1, "a1"), NULL, -1);
	g_assert_nonnull(strstr(log, "/Audio/t1/stream?static=true"));
	g_assert_nonnull(strstr(log, "/Audio/t2/stream"));
	g_free(log);

	/* one episode, from a given point */
	log = play_logged(f, media_item(f, "jellyfin", jf1, "s1"), "e3", 5000);
	g_assert_nonnull(strstr(log, "arg: --start=5.000\n"));
	g_assert_nonnull(strstr(log, "arg: --force-media-title=Lantern Run · S01E03 · Salvage\n"));
	g_free(log);

	/* Plex: the file of the first part, the token as a header */
	log = play_logged(f, media_item(f, "plex", px, "pm1"), NULL, -1);
	g_assert_nonnull(strstr(log, "/plex1/library/parts/77/1/file.mkv\n"));
	g_assert_nonnull(strstr(log, "arg: --start=120.000\n"));
	g_assert_nonnull(strstr(log, "include: http-header-fields-append=X-Plex-Token: " PLEX_TOKEN "\n"));
	g_free(log);

	/* another player: no IPC, no option file; the token in the URL */
	other = g_build_filename(f->dir, "bin", "otherplayer", NULL);
	g_assert_cmpint(symlink(mpv, other), ==, 0);
	g_assert_true(launch_config_set_string(f->config, "media.player", other, &error));
	log = play_logged(f, media_item(f, "jellyfin", jf1, "m1"), NULL, -1);
	g_assert_null(strstr(log, "--input-ipc-server"));
	g_assert_null(strstr(log, "--include"));
	g_assert_nonnull(strstr(log, "&ApiKey=" JF_TOKEN "\n"));
	g_free(log);
}

/* waits (running the main loop) until @what was recorded, or 15 s */
static gboolean
wait_for(
	const gchar *what
){
	gint64 until = g_get_monotonic_time() + 15 * G_USEC_PER_SEC;

	while (count_requests(what, NULL) == 0 && g_get_monotonic_time() < until)
		g_main_context_iteration(NULL, FALSE), g_usleep(5000);
	return count_requests(what, NULL) > 0;
}

static gboolean player_finished;

static void
on_continue_changed(
	LaunchMediaManager *media,
	gpointer            user_data
){
	(void)media;
	(void)user_data;
	player_finished = TRUE;
}

static guint progress_signals;
static guint played_signals;

static void
on_progress(
	LaunchMediaManager *media,
	const gchar        *item_id,
	const gchar        *ref,
	gint64              position,
	gint64              duration,
	gboolean            paused,
	gpointer            user_data
){
	(void)media;
	(void)item_id;
	(void)ref;
	(void)position;
	(void)duration;
	(void)paused;
	(void)user_data;
	progress_signals++;
}

static void
on_played(
	LaunchMediaManager *media,
	const gchar        *item_id,
	const gchar        *ref,
	gboolean            played,
	gpointer            user_data
){
	(void)media;
	(void)item_id;
	(void)ref;
	(void)played;
	(void)user_data;
	played_signals++;
}

static void
run_until_finished(
	void
){
	gint64 until = g_get_monotonic_time() + 20 * G_USEC_PER_SEC;

	while (!player_finished && g_get_monotonic_time() < until)
		g_main_context_iteration(NULL, FALSE), g_usleep(5000);
	g_assert_true(player_finished);
}

/* the bridge: a movie watched past 90 %, paused and resumed (Jellyfin) */
static void
test_playback_jellyfin(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *jf1 = NULL;
	g_autofree gchar *mpv = NULL;
	g_autofree gchar *log = g_build_filename(f->dir, "mpv.log", NULL);
	g_autofree gchar *log_text = NULL;
	g_autofree gchar *started = NULL;
	g_autofree gchar *stopped = NULL;
	g_autofree gchar *paused = NULL;
	g_autofree gchar *include = NULL;
	LaunchSession *session;
	gint at_start;
	gint at_pause;
	gint at_stop;

	(void)data;
	jf1 = add_server(f, "jellyfin", "jf1", "Living room");
	g_assert_true(launch_media_manager_sync(f->media, NULL, TRUE, NULL, NULL, NULL, NULL, &error));
	mpv = fake_mpv_dir(f);
	g_assert_true(launch_config_set_string(f->config, "media.player", mpv, &error));
	g_setenv("FAKE_MPV_LOG", log, TRUE);
	/* Signal Garden is 7200 s long: 6600 s is past 90 % */
	g_setenv("FAKE_MPV_SCRIPT", "file 0;dur 7200;pos 60.5;pause;resume;seek;pos 3000;pos 6600;end", TRUE);
	player_finished = FALSE;
	progress_signals = 0;
	played_signals = 0;
	g_signal_connect(f->media, "continue-changed", G_CALLBACK(on_continue_changed), NULL);
	g_signal_connect(f->media, "progress", G_CALLBACK(on_progress), NULL);
	g_signal_connect(f->media, "played", G_CALLBACK(on_played), NULL);

	session = launch_media_manager_play(f->media, media_item(f, "jellyfin", jf1, "m1"), NULL, -1, &error);
	g_assert_no_error(error);
	g_assert_nonnull(session);
	{
		g_auto(GStrv) argv = launch_command_get_argv(launch_session_get_command(session));

		include = g_strdup(arg_with(argv, "--include=") + strlen("--include="));
	}
	g_assert_true(g_file_test(include, G_FILE_TEST_EXISTS));
	run_until_finished();
	g_assert_true(wait_for("/Sessions/Playing/Stopped"));

	/* started, progress on pause, the seek, watched, stopped at 6600 s */
	at_start = find_request("POST /jf1/Sessions/Playing {", -1);
	at_pause = find_request("\"IsPaused\":true", -1);
	at_stop = find_request("/Sessions/Playing/Stopped", -1);
	g_assert_cmpint(at_start, >=, 0);
	g_assert_cmpint(at_pause, >, at_start);
	g_assert_cmpint(at_stop, >, at_pause);
	started = request_at(at_start);
	g_assert_nonnull(strstr(started, "\"ItemId\":\"m1\""));
	g_assert_nonnull(strstr(started, "\"MediaSourceId\":\"ms-m1\""));
	g_assert_nonnull(strstr(started, "\"PlayMethod\":\"DirectPlay\""));
	g_assert_nonnull(strstr(started, "\"PlaySessionId\":\""));
	paused = request_at(at_pause);
	g_assert_nonnull(strstr(paused, "/Sessions/Playing/Progress"));
	g_assert_nonnull(strstr(paused, "\"PositionTicks\":605000000"));
	stopped = request_at(at_stop);
	g_assert_nonnull(strstr(stopped, "\"PositionTicks\":66000000000"));
	g_assert_cmpuint(count_requests("POST /jf1/UserPlayedItems/m1", NULL), ==, 1);
	g_assert_cmpuint(count_requests("\"IsPaused\":false", "/Progress", "\"PositionTicks\":3000", NULL), >=, 1);
	g_assert_cmpuint(played_signals, ==, 1);
	g_assert_cmpuint(progress_signals, >=, 4);

	/* the option file with the token is gone with the session */
	g_assert_false(g_file_test(include, G_FILE_TEST_EXISTS));
	/* fake mpv was not given the token on its command line (only in the
	 * option file it read) */
	log_text = read_text(log);
	{
		g_auto(GStrv) lines = g_strsplit(log_text, "\n", -1);
		guint l;

		for (l = 0; lines[l] != NULL; l++)
			if (g_str_has_prefix(lines[l], "arg: "))
				g_assert_null(strstr(lines[l], JF_TOKEN));
	}
	g_assert_nonnull(strstr(log_text, "observe_property"));
	g_unsetenv("FAKE_MPV_SCRIPT");
	g_unsetenv("FAKE_MPV_LOG");
}

/* a Plex show: a playlist of two episodes, sought to the resume point */
static void
test_playback_plex(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *px = NULL;
	g_autofree gchar *mpv = NULL;
	g_autofree gchar *log = g_build_filename(f->dir, "mpv.log", NULL);
	g_autofree gchar *log_text = NULL;
	LaunchSession *session;
	gint first_play;
	gint first_stop;
	gint second_play;
	gint second_stop;

	(void)data;
	px = add_server(f, "plex", "plex1", "Den");
	g_assert_true(launch_media_manager_sync(f->media, NULL, TRUE, NULL, NULL, NULL, NULL, &error));
	mpv = fake_mpv_dir(f);
	g_assert_true(launch_config_set_string(f->config, "media.player", mpv, &error));
	g_setenv("FAKE_MPV_LOG", log, TRUE);
	g_setenv("FAKE_MPV_SCRIPT", "file 0;pos 12;end", TRUE);
	player_finished = FALSE;
	g_signal_connect(f->media, "continue-changed", G_CALLBACK(on_continue_changed), NULL);

	/* one episode, from 1.5 s */
	session = launch_media_manager_play(f->media, media_item(f, "plex", px, "ps1"), "pe1", 1500, &error);
	g_assert_no_error(error);
	g_assert_nonnull(session);
	run_until_finished();
	g_assert_true(wait_for("state=stopped"));
	/* one entry given: --start, no IPC seek */
	log_text = read_text(log);
	g_assert_nonnull(strstr(log_text, "arg: --start=1.500"));
	g_clear_pointer(&log_text, g_free);

	first_play = find_request("/:/timeline?ratingKey=pe1", -1);
	g_assert_cmpint(first_play, >=, 0);
	{
		g_autofree gchar *line = request_at(first_play);

		g_assert_nonnull(strstr(line, "state=playing"));
		g_assert_nonnull(strstr(line, "duration=3000000"));
	}
	g_assert_cmpuint(count_requests("/:/timeline", "ratingKey=pe1", "state=stopped", "time=12000", NULL), ==, 1);
	g_assert_cmpuint(count_requests("/:/timeline", "ratingKey=pe2", NULL), ==, 0);

	/* now the whole show: its next episode (pe2, the last of the season) */
	player_finished = FALSE;
	g_setenv("FAKE_MPV_SCRIPT", "file 0;pos 5;end", TRUE);
	session = launch_media_manager_play(f->media, media_item(f, "plex", px, "ps1"), NULL, -1, &error);
	g_assert_no_error(error);
	run_until_finished();
	g_assert_true(wait_for("ratingKey=pe2&key=%2Flibrary%2Fmetadata%2Fpe2&state=stopped"));
	second_play = find_request("ratingKey=pe2&key=%2Flibrary%2Fmetadata%2Fpe2&state=playing", -1);
	second_stop = find_request("ratingKey=pe2&key=%2Flibrary%2Fmetadata%2Fpe2&state=stopped", -1);
	first_stop = find_request("ratingKey=pe1&key=%2Flibrary%2Fmetadata%2Fpe1&state=stopped", -1);
	g_assert_cmpint(second_play, >, first_stop);
	g_assert_cmpint(second_stop, >, second_play);
	g_unsetenv("FAKE_MPV_SCRIPT");
	g_unsetenv("FAKE_MPV_LOG");
}

/* a playlist resumes its first entry over IPC and names each entry */
static void
test_playback_playlist(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *jf1 = NULL;
	g_autofree gchar *mpv = NULL;
	g_autofree gchar *log = g_build_filename(f->dir, "mpv.log", NULL);
	g_autofree gchar *log_text = NULL;

	(void)data;
	jf1 = add_server(f, "jellyfin", "jf1", "Living room");
	g_assert_true(launch_media_manager_sync(f->media, NULL, TRUE, NULL, NULL, NULL, NULL, &error));
	mpv = fake_mpv_dir(f);
	g_assert_true(launch_config_set_string(f->config, "media.player", mpv, &error));
	g_setenv("FAKE_MPV_LOG", log, TRUE);
	g_setenv("FAKE_MPV_SCRIPT", "file 0;pos 31;file 1;pos 2;end", TRUE);
	player_finished = FALSE;
	g_signal_connect(f->media, "continue-changed", G_CALLBACK(on_continue_changed), NULL);
	/* Lantern Run: next up is e2 (at 30 s), then e3 */
	g_assert_nonnull(launch_media_manager_play(f->media, media_item(f, "jellyfin", jf1, "s1"), NULL, -1, &error));
	g_assert_no_error(error);
	run_until_finished();
	g_assert_true(wait_for("/Sessions/Playing/Stopped"));
	g_usleep(200000);
	g_assert_cmpuint(count_requests("POST /jf1/Sessions/Playing {", "\"ItemId\":\"e2\"", NULL), ==, 1);
	g_assert_cmpuint(count_requests("POST /jf1/Sessions/Playing {", "\"ItemId\":\"e3\"", NULL), ==, 1);
	g_assert_cmpuint(count_requests("/Sessions/Playing/Stopped", "\"ItemId\":\"e2\"", "\"PositionTicks\":310000000",
	                                NULL), ==, 1);
	log_text = read_text(log);
	g_assert_nonnull(strstr(log_text, "cmd: {\"command\":[\"seek\",30"));
	g_assert_nonnull(strstr(log_text, "force-media-title\",\"Lantern Run · S01E03 · Salvage\""));
	g_unsetenv("FAKE_MPV_SCRIPT");
	g_unsetenv("FAKE_MPV_LOG");
}

/* a player without IPC still plays; nothing is reported */
static void
test_playback_no_ipc(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *jf1 = NULL;
	gint64 until;

	(void)data;
	jf1 = add_server(f, "jellyfin", "jf1", "Living room");
	g_assert_true(launch_media_manager_sync(f->media, NULL, TRUE, NULL, NULL, NULL, NULL, &error));
	g_assert_true(launch_config_set_string(f->config, "media.player", "true", &error));
	player_finished = FALSE;
	g_signal_connect(f->media, "continue-changed", G_CALLBACK(on_continue_changed), NULL);
	g_assert_nonnull(launch_media_manager_play(f->media, media_item(f, "jellyfin", jf1, "m1"), NULL, -1, &error));
	g_assert_no_error(error);
	run_until_finished();
	until = g_get_monotonic_time() + G_USEC_PER_SEC / 2;
	while (g_get_monotonic_time() < until)
		g_main_context_iteration(NULL, FALSE), g_usleep(5000);
	g_assert_cmpuint(count_requests("/Sessions/Playing", NULL), ==, 0);
}

int
main(
	int    argc,
	char **argv
){
	g_autofree gchar *outdir = NULL;
	gint status;

	g_setenv("GIO_USE_PROXY_RESOLVER", "dummy", TRUE);
	/* the fake mpv sits next to this binary */
	outdir = g_path_get_dirname(argv[0]);
	if (!g_path_is_absolute(outdir))
	{
		g_autofree gchar *cwd = g_get_current_dir();
		gchar *absolute = g_build_filename(cwd, outdir, NULL);

		g_free(outdir);
		outdir = absolute;
	}
	g_setenv("LAUNCH_TEST_OUTDIR", outdir, TRUE);
	g_test_init(&argc, &argv, NULL);
	fakes_start();
#define ADD(path, func) g_test_add(path, Fixture, NULL, fixture_setup, func, fixture_teardown)
	ADD("/media/types", test_types);
	ADD("/media/backends", test_backends);
	ADD("/media/servers", test_servers);
	ADD("/media/jellyfin/login", test_jellyfin_login);
	ADD("/media/plex/login", test_plex_login);
	ADD("/media/sync", test_sync);
	ADD("/media/sync-async", test_sync_async);
	ADD("/media/sync-artwork-after", test_sync_artwork_after);
	ADD("/media/sync-queued", test_sync_queued);
	ADD("/media/sync-blank-title", test_sync_blank_title);
	ADD("/media/libraries", test_libraries);
	ADD("/media/libraries-upgrade", test_libraries_upgrade);
	ADD("/media/all-items", test_all_items);
	ADD("/media/children-and-continue", test_children_and_continue);
	ADD("/media/query", test_query);
	ADD("/media/commands", test_commands);
	ADD("/media/launch-arguments", test_launch_arguments);
	ADD("/media/playback/jellyfin", test_playback_jellyfin);
	ADD("/media/playback/plex", test_playback_plex);
	ADD("/media/playback/playlist", test_playback_playlist);
	ADD("/media/playback/no-ipc", test_playback_no_ipc);
#undef ADD
	status = g_test_run();
	fakes_stop();
	return status;
}
