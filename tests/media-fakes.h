/* media-fakes.h - fake Jellyfin, Plex and plex.tv servers for the tests
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Header-only, shared by test-media.c and test-media-clients.c.  One
 * libsoup server on its own thread answers:
 *
 * - two Jellyfin servers under /jf1 and /jf2 (the second with 230 filler
 *   movies, to page, and a film with the same id as one on the first);
 * - a Plex Media Server under /plex1 (and dead addresses, /plex-dead and
 *   /plex-remote-dead);
 * - plex.tv under /plex-tv (reached through $LAUNCH_INFO_BASE_URL).
 *
 * Every request is recorded, so tests check what was asked.  Accounts:
 * Jellyfin user "zach", password "secret"; Plex tokens below.
 */

#ifndef MEDIA_FAKES_H
#define MEDIA_FAKES_H

#include <string.h>
#include <stdlib.h>
#include <libsoup/soup.h>
#include "launch-test-util.h"

#define JF_TOKEN      "jf-token"
#define JF_APIKEY     "jf-apikey"
#define PLEX_TOKEN    "plex-server-token"
#define PLEX_ACCOUNT  "plex-account-token"
#define FILLERS       (230)
#define TICKS(s)      ((gint64)(s) * 10000000)

/* the smallest PNG: what every image URL answers */
static const guchar png[] = {
	0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
	0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1f, 0x15, 0xc4,
	0x89, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0x00, 0x01, 0x00, 0x00,
	0x05, 0x00, 0x01, 0x0d, 0x0a, 0x2d, 0xb4, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae,
	0x42, 0x60, 0x82
};

/* -- the fake servers --------------------------------------------------------------- */

typedef struct
{
	GMutex      lock;
	GPtrArray  *requests;        /* "METHOD /path?query" and, for reports, " BODY" */
	gboolean    drop_album;      /* jf1 no longer has its album */
	gint        quick_polls;     /* Quick Connect polls answered "not yet" */
	gint        pin_polls;       /* plex.tv PIN polls answered "not yet" */
	gint        plex_busy;       /* 503s still to answer on /library/sections */
	gint        plex_503s;
	gint        unauthorized_images;
	gboolean    hold_images;     /* image requests wait until released */
	gboolean    blank_album;     /* jf1's album is named with spaces only (mis-tagged files) */
	gboolean    drop_music_view; /* jf1 no longer lists its Music library */
	gboolean    no_views;        /* the Jellyfin servers list no views (an old server) */
	gboolean    plex_music;      /* the Plex server also has a Music section */
	GCond       images_released;
} Fakes;

static Fakes fakes;

static void
record(
	SoupServerMessage *msg,
	const gchar       *body
){
	GUri *uri = soup_server_message_get_uri(msg);
	g_autofree gchar *line = g_strdup_printf("%s %s%s%s%s%s", soup_server_message_get_method(msg), g_uri_get_path(uri),
	                                         g_uri_get_query(uri) != NULL ? "?" : "",
	                                         g_uri_get_query(uri) != NULL ? g_uri_get_query(uri) : "",
	                                         body != NULL ? " " : "", body != NULL ? body : "");

	g_mutex_lock(&fakes.lock);
	g_ptr_array_add(fakes.requests, g_steal_pointer(&line));
	g_mutex_unlock(&fakes.lock);
}

/* how many recorded requests contain every one of @parts */
G_GNUC_UNUSED static guint
count_requests(
	const gchar *first,
	...
){
	guint n = 0;
	guint i;

	g_mutex_lock(&fakes.lock);
	for (i = 0; i < fakes.requests->len; i++)
	{
		const gchar *line = g_ptr_array_index(fakes.requests, i);
		const gchar *part = first;
		gboolean all = TRUE;
		va_list args;

		va_start(args, first);
		while (part != NULL)
		{
			if (strstr(line, part) == NULL)
				all = FALSE;
			part = va_arg(args, const gchar *);
		}
		va_end(args);
		n += all;
	}
	g_mutex_unlock(&fakes.lock);
	return n;
}

/* the index of the first recorded request containing @part after @from, or -1 */
G_GNUC_UNUSED static gint
find_request(
	const gchar *part,
	gint         from
){
	gint found = -1;
	guint i;

	g_mutex_lock(&fakes.lock);
	for (i = (guint)MAX(from + 1, 0); i < fakes.requests->len; i++)
		if (strstr(g_ptr_array_index(fakes.requests, i), part) != NULL)
		{
			found = (gint)i;
			break;
		}
	g_mutex_unlock(&fakes.lock);
	return found;
}

G_GNUC_UNUSED static gchar *
request_at(
	gint index
){
	gchar *line;

	g_mutex_lock(&fakes.lock);
	line = g_strdup(g_ptr_array_index(fakes.requests, index));
	g_mutex_unlock(&fakes.lock);
	return line;
}

static void
respond(
	SoupServerMessage *msg,
	guint              status,
	const gchar       *json
){
	soup_server_message_set_status(msg, status, NULL);
	if (json != NULL)
		soup_server_message_set_response(msg, "application/json", SOUP_MEMORY_COPY, json, strlen(json));
}

static void
respond_image(
	SoupServerMessage *msg
){
	/* held: wait (bounded) until the test lets images through */
	{
		gint64 deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;

		g_mutex_lock(&fakes.lock);
		while (fakes.hold_images && g_cond_wait_until(&fakes.images_released, &fakes.lock, deadline))
			;
		g_mutex_unlock(&fakes.lock);
	}
	/* the screenshot demo draws its own covers ($FAKE_MEDIA_NO_IMAGES) */
	if (g_getenv("FAKE_MEDIA_NO_IMAGES") != NULL)
	{
		soup_server_message_set_status(msg, 404, NULL);
		return;
	}
	soup_server_message_set_status(msg, 200, NULL);
	soup_server_message_set_response(msg, "image/png", SOUP_MEMORY_STATIC, (const gchar *)png, sizeof(png));
}

static const gchar *
header(
	SoupServerMessage *msg,
	const gchar       *name
){
	return soup_message_headers_get_one(soup_server_message_get_request_headers(msg), name);
}

static gchar *
body_of(
	SoupServerMessage *msg
){
	SoupMessageBody *body = soup_server_message_get_request_body(msg);
	g_autoptr(GBytes) bytes = soup_message_body_flatten(body);

	return g_strndup(g_bytes_get_data(bytes, NULL), g_bytes_get_size(bytes));
}

/* -- Jellyfin ---------------------------------------------------------------------- */

/* a BaseItemDto */
static gchar *
jf_item(
	const gchar *id,
	const gchar *type,
	const gchar *name,
	const gchar *extra
){
	return g_strdup_printf("{\"Id\":\"%s\",\"Type\":\"%s\",\"Name\":\"%s\",\"ImageTags\":{\"Primary\":\"tag-%s\"},"
	                       "\"BackdropImageTags\":[\"bd-%s\"]%s%s}", id, type, name, id, id,
	                       extra != NULL ? "," : "", extra != NULL ? extra : "");
}

static gchar *
jf_list(
	GPtrArray *items,
	gint       total
){
	g_autoptr(GString) out = g_string_new("{\"Items\":[");
	guint i;

	for (i = 0; i < items->len; i++)
		g_string_append_printf(out, "%s%s", i > 0 ? "," : "", (gchar *)g_ptr_array_index(items, i));
	g_string_append_printf(out, "],\"TotalRecordCount\":%d,\"StartIndex\":0}", total);
	return g_string_free(g_steal_pointer(&out), FALSE);
}

static gchar *
jf_auth_result(
	const gchar *prefix
){
	return g_strdup_printf("{\"AccessToken\":\"" JF_TOKEN "\",\"ServerId\":\"srv-%s\","
	                       "\"User\":{\"Id\":\"u1\",\"Name\":\"zach\"}}", prefix);
}

/* the items of the first Jellyfin server, by id */
static gchar *
jf1_item(
	const gchar *id
){
	if (g_strcmp0(id, "m1") == 0)
		return jf_item("m1", "Movie", "Signal Garden", "\"ProductionYear\":2016,\"Genres\":[\"Drama\",\"Sci-Fi\"],"
		               "\"CommunityRating\":7.9,\"Overview\":\"Gardeners decode a signal.\",\"RunTimeTicks\":72000000000,"
		               "\"MediaType\":\"Video\",\"MediaSources\":[{\"Id\":\"ms-m1\"}],"
		               "\"UserData\":{\"PlaybackPositionTicks\":600000000,\"Played\":false,\"PlayCount\":1,"
		               "\"LastPlayedDate\":\"2026-12-01T20:00:00Z\"}");
	if (g_strcmp0(id, "s1") == 0)
		return jf_item("s1", "Series", "Lantern Run", "\"ProductionYear\":2002,"
		               "\"Overview\":\"A courier crew carries lanterns across a dark archipelago.\","
		               "\"UserData\":{\"Played\":false,\"UnplayedItemCount\":2}");
	if (g_strcmp0(id, "a1") == 0)
		return jf_item("a1", "MusicAlbum", fakes.blank_album ? "   " : "Blue Hours",
		               "\"AlbumArtist\":\"The Quiet Quartet\",\"UserData\":{\"Played\":false}");
	if (g_strcmp0(id, "s1s1") == 0)
		return jf_item("s1s1", "Season", "Season 1", "\"IndexNumber\":1,\"SeriesId\":\"s1\",\"SeriesName\":\"Lantern Run\","
		               "\"UserData\":{\"UnplayedItemCount\":2}");
	if (g_strcmp0(id, "e1") == 0 || g_strcmp0(id, "e2") == 0 || g_strcmp0(id, "e3") == 0)
	{
		g_autofree gchar *extra = g_strdup_printf("\"IndexNumber\":%c,\"ParentIndexNumber\":1,\"SeriesId\":\"s1\","
		                                          "\"SeriesName\":\"Lantern Run\",\"SeasonId\":\"s1s1\","
		                                          "\"RunTimeTicks\":%" G_GINT64_FORMAT ",\"MediaType\":\"Video\","
		                                          "\"UserData\":{\"Played\":%s,\"PlaybackPositionTicks\":%s,"
		                                          "\"LastPlayedDate\":\"2026-12-0%cT10:00:00Z\"}",
		                                          id[1], TICKS(2600),
		                                          id[1] == '1' ? "true" : "false", id[1] == '2' ? "300000000" : "0",
		                                          id[1] == '2' ? '5' : '2');
		const gchar *names[] = { "Departure", "The Long Haul", "Salvage" };

		return jf_item(id, "Episode", names[id[1] - '1'], extra);
	}
	if (g_strcmp0(id, "t1") == 0 || g_strcmp0(id, "t2") == 0)
	{
		g_autofree gchar *extra = g_strdup_printf("\"IndexNumber\":%c,\"Album\":\"Blue Hours\",\"AlbumId\":\"a1\","
		                                          "\"RunTimeTicks\":%" G_GINT64_FORMAT ",\"MediaType\":\"Audio\"",
		                                          id[1], TICKS(540));

		return jf_item(id, "Audio", id[1] == '1' ? "Morning Tide" : "Low Lights", extra);
	}
	return NULL;
}

static gboolean
jf_authorized(
	SoupServerMessage *msg
){
	const gchar *auth = header(msg, "Authorization");

	return auth != NULL && g_str_has_prefix(auth, "MediaBrowser ") &&
	       (strstr(auth, "Token=\"" JF_TOKEN "\"") != NULL || strstr(auth, "Token=\"" JF_APIKEY "\"") != NULL);
}

static void
jellyfin(
	SoupServerMessage *msg,
	const gchar       *prefix,
	const gchar       *path,
	GHashTable        *query
){
	const gchar *method = soup_server_message_get_method(msg);
	g_autoptr(GPtrArray) items = g_ptr_array_new_with_free_func(g_free);
	g_autofree gchar *body = NULL;
	g_autofree gchar *answer = NULL;

	/* images need no token */
	if (strstr(path, "/Images/") != NULL)
	{
		respond_image(msg);
		return;
	}
	if (g_strcmp0(path, "/System/Info/Public") == 0)
	{
		answer = g_strdup_printf("{\"ServerName\":\"Home %s\",\"Id\":\"srv-%s\",\"Version\":\"12.4.0\"}", prefix, prefix);
		respond(msg, 200, answer);
		return;
	}
	if (g_strcmp0(path, "/Users/AuthenticateByName") == 0)
	{
		body = body_of(msg);
		if (strstr(body, "\"Username\":\"zach\"") == NULL || strstr(body, "\"Pw\":\"secret\"") == NULL)
		{
			respond(msg, 401, NULL);
			return;
		}
		answer = jf_auth_result(prefix);
		respond(msg, 200, answer);
		return;
	}
	if (g_strcmp0(path, "/QuickConnect/Enabled") == 0)
	{
		respond(msg, 200, "true");
		return;
	}
	if (g_strcmp0(path, "/QuickConnect/Initiate") == 0 && g_strcmp0(method, "POST") == 0)
	{
		respond(msg, 200, "{\"Code\":\"424242\",\"Secret\":\"qc-secret\",\"Authenticated\":false}");
		return;
	}
	if (g_strcmp0(path, "/QuickConnect/Connect") == 0)
	{
		g_mutex_lock(&fakes.lock);
		answer = g_strdup_printf("{\"Authenticated\":%s}", fakes.quick_polls-- > 0 ? "false" : "true");
		g_mutex_unlock(&fakes.lock);
		respond(msg, 200, answer);
		return;
	}
	if (g_strcmp0(path, "/Users/AuthenticateWithQuickConnect") == 0)
	{
		answer = jf_auth_result(prefix);
		respond(msg, 200, answer);
		return;
	}

	/* the rest needs the token */
	if (!jf_authorized(msg))
	{
		respond(msg, 401, NULL);
		return;
	}
	if (g_strcmp0(path, "/System/Info") == 0)
	{
		answer = g_strdup_printf("{\"ServerName\":\"Home %s\",\"Version\":\"12.4.0\"}", prefix);
		respond(msg, 200, answer);
		return;
	}
	if (g_strcmp0(path, "/Users/Me") == 0)
	{
		if (strstr(header(msg, "Authorization"), JF_APIKEY) != NULL)
			respond(msg, 400, NULL); /* an API key has no user */
		else
			respond(msg, 200, "{\"Id\":\"u1\",\"Name\":\"zach\"}");
		return;
	}
	if (g_strcmp0(path, "/Users") == 0)
	{
		respond(msg, 200, "[{\"Id\":\"u1\",\"Name\":\"zach\"},{\"Id\":\"u2\",\"Name\":\"kid\"}]");
		return;
	}
	if (g_str_has_prefix(path, "/Sessions/Playing") || g_str_has_prefix(path, "/UserPlayedItems/"))
	{
		body = body_of(msg);
		record(msg, body);
		respond(msg, 204, NULL);
		return;
	}
	record(msg, NULL);
	/* the user's views: jf1 has movies, shows, music and a collection
	 * view (which the client skips), jf2 one film library */
	if (g_strcmp0(path, "/UserViews") == 0)
	{
		gboolean none;
		gboolean drop_music;

		g_mutex_lock(&fakes.lock);
		none = fakes.no_views;
		drop_music = fakes.drop_music_view;
		g_mutex_unlock(&fakes.lock);
		if (none)
			respond(msg, 200, "{\"Items\":[],\"TotalRecordCount\":0}");
		else if (g_strcmp0(prefix, "jf1") == 0)
		{
			answer = g_strdup_printf("{\"Items\":["
			                         "{\"Id\":\"v-movies\",\"Name\":\"Films\",\"CollectionType\":\"movies\"},"
			                         "{\"Id\":\"v-shows\",\"Name\":\"Series\",\"CollectionType\":\"tvshows\"},"
			                         "%s"
			                         "{\"Id\":\"v-box\",\"Name\":\"Collections\",\"CollectionType\":\"boxsets\"}],"
			                         "\"TotalRecordCount\":4}",
			                         drop_music ? "" : "{\"Id\":\"v-music\",\"Name\":\"Music\",\"CollectionType\":\"music\"},");
			respond(msg, 200, answer);
		}
		else
			respond(msg, 200, "{\"Items\":[{\"Id\":\"v-films\",\"Name\":\"Films\",\"CollectionType\":\"movies\"}],"
			                  "\"TotalRecordCount\":1}");
		return;
	}
	if (g_strcmp0(path, "/Items") == 0)
	{
		const gchar *parent = query != NULL ? g_hash_table_lookup(query, "parentId") : NULL;
		const gchar *start = query != NULL ? g_hash_table_lookup(query, "startIndex") : NULL;
		gboolean changed = query != NULL && (g_hash_table_contains(query, "minDateLastSaved") ||
		                                     g_hash_table_contains(query, "minDateLastSavedForUser"));
		gint total;

		/* a view: list its items like the whole server, filtered below */
		const gchar *view = parent != NULL && g_str_has_prefix(parent, "v-") ? parent : NULL;

		if (view != NULL)
			parent = NULL;
		if (parent != NULL)
		{
			const gchar *const *ids = NULL;
			static const gchar *const seasons[] = { "s1s1", NULL };
			static const gchar *const episodes[] = { "e1", "e2", "e3", NULL };
			static const gchar *const tracks[] = { "t1", "t2", NULL };
			guint i;

			if (g_strcmp0(parent, "s1") == 0)
				ids = seasons;
			else if (g_strcmp0(parent, "s1s1") == 0)
				ids = episodes;
			else if (g_strcmp0(parent, "a1") == 0)
				ids = tracks;
			for (i = 0; ids != NULL && ids[i] != NULL; i++)
				g_ptr_array_add(items, jf1_item(ids[i]));
			answer = jf_list(items, (gint)items->len);
			respond(msg, 200, answer);
			return;
		}
		if (g_strcmp0(prefix, "jf1") == 0)
		{
			if (view == NULL || g_strcmp0(view, "v-movies") == 0 || g_strcmp0(view, "v-box") == 0)
				g_ptr_array_add(items, jf1_item("m1"));
			if (!changed)
			{
				if (view == NULL || g_strcmp0(view, "v-shows") == 0)
					g_ptr_array_add(items, jf1_item("s1"));
				g_mutex_lock(&fakes.lock);
				if (!fakes.drop_album && (view == NULL || g_strcmp0(view, "v-music") == 0))
					g_ptr_array_add(items, jf1_item("a1"));
				g_mutex_unlock(&fakes.lock);
			}
			total = (gint)items->len;
		}
		else
		{
			/* jf2: page through the fillers; then the same film id as jf1 */
			gint first = start != NULL ? atoi(start) : 0;
			gint i;

			total = changed ? 0 : FILLERS + 1;
			for (i = first; i < total && i < first + 200; i++)
			{
				g_autofree gchar *id = g_strdup_printf("f%03d", i);
				g_autofree gchar *name = g_strdup_printf("Filler %03d", i);

				if (i == FILLERS)
					g_ptr_array_add(items, jf_item("m1", "Movie", "Signal Garden", NULL));
				else
					g_ptr_array_add(items, jf_item(id, "Movie", name, NULL));
			}
		}
		answer = jf_list(items, total);
		respond(msg, 200, answer);
		return;
	}
	if (g_strcmp0(path, "/Shows/NextUp") == 0)
	{
		g_ptr_array_add(items, jf1_item("e2"));
		answer = jf_list(items, 1);
		respond(msg, 200, answer);
		return;
	}
	if (g_strcmp0(path, "/UserItems/Resume") == 0)
	{
		g_ptr_array_add(items, jf1_item("m1"));
		answer = jf_list(items, 1);
		respond(msg, 200, answer);
		return;
	}
	if (g_str_has_prefix(path, "/Items/"))
	{
		answer = jf1_item(path + strlen("/Items/"));
		respond(msg, answer != NULL ? 200 : 404, answer);
		return;
	}
	respond(msg, 404, NULL);
}

/* -- Plex -------------------------------------------------------------------------- */

static gchar *
plex_episode(
	const gchar *key,
	gint         index,
	gboolean     watched,
	gint64       offset,
	gint64       viewed_at
){
	return g_strdup_printf("{\"ratingKey\":\"%s\",\"type\":\"episode\",\"title\":\"Episode %d\",\"index\":%d,"
	                       "\"parentIndex\":1,\"grandparentTitle\":\"Ninth Floor\",\"grandparentRatingKey\":\"ps1\","
	                       "\"parentRatingKey\":\"ps1s1\",\"duration\":3000000,\"viewCount\":%d,\"viewOffset\":%"
	                       G_GINT64_FORMAT ",\"lastViewedAt\":%" G_GINT64_FORMAT ",\"thumb\":\"/t/%s\","
	                       "\"Media\":[{\"Part\":[{\"id\":%d,\"key\":\"/library/parts/%d/1/file.mkv\"}]}]}",
	                       key, index, index, watched ? 1 : 0, offset, viewed_at, key, 70 + index, 70 + index);
}

static void
plex(
	SoupServerMessage *msg,
	const gchar       *path,
	GHashTable        *query
){
	const gchar *token = header(msg, "X-Plex-Token");
	g_autofree gchar *answer = NULL;

	(void)query;
	if (g_strcmp0(token, PLEX_TOKEN) != 0)
	{
		if (g_str_has_prefix(path, "/photo/"))
		{
			g_mutex_lock(&fakes.lock);
			fakes.unauthorized_images++;
			g_mutex_unlock(&fakes.lock);
		}
		respond(msg, 401, NULL);
		return;
	}
	if (g_str_has_prefix(path, "/photo/"))
	{
		respond_image(msg);
		return;
	}
	record(msg, NULL);
	if (g_strcmp0(path, "/") == 0)
	{
		respond(msg, 200, "{\"MediaContainer\":{\"friendlyName\":\"Plex Den\",\"machineIdentifier\":\"mach1\","
		                  "\"version\":\"1.41.3\"}}");
		return;
	}
	if (g_strcmp0(path, "/library/sections") == 0)
	{
		gboolean busy;

		g_mutex_lock(&fakes.lock);
		busy = fakes.plex_busy > 0;
		if (busy)
		{
			fakes.plex_busy--;
			fakes.plex_503s++;
		}
		g_mutex_unlock(&fakes.lock);
		if (busy)
		{
			soup_message_headers_append(soup_server_message_get_response_headers(msg), "Retry-After", "1");
			respond(msg, 503, "{\"Response\":{\"code\":503,\"state\":\"starting\"}}");
			return;
		}
		{
			gboolean music;

			g_mutex_lock(&fakes.lock);
			music = fakes.plex_music;
			g_mutex_unlock(&fakes.lock);
			answer = g_strdup_printf("{\"MediaContainer\":{\"Directory\":["
			                         "{\"key\":\"1\",\"type\":\"movie\",\"title\":\"Movies\"},"
			                         "{\"key\":\"2\",\"type\":\"show\",\"title\":\"TV\"},"
			                         "{\"key\":\"3\",\"type\":\"photo\",\"title\":\"Photos\"}%s]}}",
			                         music ? ",{\"key\":\"4\",\"type\":\"artist\",\"title\":\"Music\"}" : "");
			respond(msg, 200, answer);
		}
		return;
	}
	if (g_strcmp0(path, "/library/sections/1/all") == 0)
	{
		soup_message_headers_append(soup_server_message_get_response_headers(msg), "X-Plex-Container-Total-Size", "1");
		respond(msg, 200, "{\"MediaContainer\":{\"size\":1,\"Metadata\":[{\"ratingKey\":\"pm1\",\"type\":\"movie\","
		                  "\"title\":\"Dust Sea\",\"year\":2021,\"summary\":\"Spice.\",\"thumb\":\"/library/metadata/pm1/thumb/1\","
		                  "\"art\":\"/library/metadata/pm1/art/1\",\"duration\":9300000,\"viewOffset\":120000,"
		                  "\"lastViewedAt\":1764000000,\"Genre\":[{\"tag\":\"Sci-Fi\"}]}]}}");
		return;
	}
	if (g_strcmp0(path, "/library/sections/4/all") == 0)
	{
		respond(msg, 200, "{\"MediaContainer\":{\"size\":1,\"totalSize\":1,\"Metadata\":[{\"ratingKey\":\"pa1\","
		                  "\"type\":\"album\",\"title\":\"Low Tide Songs\",\"parentTitle\":\"The Harbour Lights\","
		                  "\"year\":2019}]}}");
		return;
	}
	if (g_strcmp0(path, "/library/sections/2/all") == 0)
	{
		respond(msg, 200, "{\"MediaContainer\":{\"size\":1,\"totalSize\":1,\"Metadata\":[{\"ratingKey\":\"ps1\","
		                  "\"type\":\"show\",\"title\":\"Ninth Floor\",\"year\":2022,\"leafCount\":2,\"viewedLeafCount\":1,"
		                  "\"thumb\":\"/library/metadata/ps1/thumb/1\"}]}}");
		return;
	}
	if (g_strcmp0(path, "/library/metadata/ps1/children") == 0)
	{
		respond(msg, 200, "{\"MediaContainer\":{\"Metadata\":[{\"ratingKey\":\"ps1s1\",\"type\":\"season\","
		                  "\"title\":\"Season 1\",\"index\":1,\"parentTitle\":\"Ninth Floor\",\"parentRatingKey\":\"ps1\","
		                  "\"leafCount\":2,\"viewedLeafCount\":1}]}}");
		return;
	}
	if (g_strcmp0(path, "/library/metadata/ps1s1/children") == 0 || g_strcmp0(path, "/library/metadata/ps1/allLeaves") == 0)
	{
		g_autofree gchar *e1 = plex_episode("pe1", 1, TRUE, 0, 1763000000);
		g_autofree gchar *e2 = plex_episode("pe2", 2, FALSE, 0, 0);

		answer = g_strdup_printf("{\"MediaContainer\":{\"Metadata\":[%s,%s]}}", e1, e2);
		respond(msg, 200, answer);
		return;
	}
	if (g_strcmp0(path, "/library/metadata/pe1") == 0 || g_strcmp0(path, "/library/metadata/pe2") == 0)
	{
		g_autofree gchar *e = plex_episode(path + strlen("/library/metadata/"), path[strlen(path) - 1] - '0',
		                                   path[strlen(path) - 1] == '1', 0, 0);

		answer = g_strdup_printf("{\"MediaContainer\":{\"Metadata\":[%s]}}", e);
		respond(msg, 200, answer);
		return;
	}
	if (g_strcmp0(path, "/library/metadata/pm1") == 0)
	{
		respond(msg, 200, "{\"MediaContainer\":{\"Metadata\":[{\"ratingKey\":\"pm1\",\"type\":\"movie\","
		                  "\"title\":\"Dust Sea\",\"duration\":9300000,\"viewOffset\":120000,"
		                  "\"Media\":[{\"Part\":[{\"id\":77,\"key\":\"/library/parts/77/1/file.mkv\"}]}]}]}}");
		return;
	}
	if (g_strcmp0(path, "/hubs/continueWatching") == 0)
	{
		g_autofree gchar *e = plex_episode("pe2", 2, FALSE, 60000, 1797000000);

		answer = g_strdup_printf("{\"MediaContainer\":{\"Hub\":[{\"hubIdentifier\":\"continueWatching\","
		                         "\"Metadata\":[%s]}]}}", e);
		respond(msg, 200, answer);
		return;
	}
	if (g_strcmp0(path, "/:/timeline") == 0 || g_strcmp0(path, "/:/scrobble") == 0 || g_strcmp0(path, "/:/unscrobble") == 0)
	{
		respond(msg, 200, NULL);
		return;
	}
	respond(msg, 404, NULL);
}

static void
plex_tv(
	SoupServerMessage *msg,
	const gchar       *path,
	const gchar       *base
){
	g_autofree gchar *answer = NULL;

	record(msg, NULL);
	if (header(msg, "X-Plex-Client-Identifier") == NULL)
	{
		respond(msg, 400, NULL);
		return;
	}
	if (g_strcmp0(path, "/api/v2/pins") == 0)
	{
		respond(msg, 201, "{\"id\":4242,\"code\":\"longstrongcode\",\"expiresIn\":1800,\"authToken\":null}");
		return;
	}
	if (g_strcmp0(path, "/api/v2/pins/4242") == 0)
	{
		gboolean ready;

		g_mutex_lock(&fakes.lock);
		ready = fakes.pin_polls-- <= 0;
		g_mutex_unlock(&fakes.lock);
		respond(msg, 200, ready ? "{\"id\":4242,\"authToken\":\"" PLEX_ACCOUNT "\"}" : "{\"id\":4242,\"authToken\":null}");
		return;
	}
	if (g_strcmp0(path, "/api/v2/resources") == 0)
	{
		if (g_strcmp0(header(msg, "X-Plex-Token"), PLEX_ACCOUNT) != 0)
		{
			respond(msg, 401, NULL);
			return;
		}
		answer = g_strdup_printf(
			"[{\"name\":\"Phone\",\"provides\":\"client,player\",\"clientIdentifier\":\"phone\"},"
			"{\"name\":\"Plex Den\",\"provides\":\"server\",\"clientIdentifier\":\"mach1\",\"owned\":true,"
			"\"accessToken\":\"" PLEX_TOKEN "\",\"connections\":["
			"{\"uri\":\"https://relay.invalid:443\",\"local\":false,\"relay\":true},"
			"{\"uri\":\"%s/plex-remote-dead\",\"local\":false,\"relay\":false},"
			"{\"uri\":\"%s/plex-dead\",\"local\":true,\"relay\":false},"
			"{\"uri\":\"%s/plex1\",\"local\":true,\"relay\":false}]}]", base, base, base);
		respond(msg, 200, answer);
		return;
	}
	respond(msg, 404, NULL);
}

typedef struct
{
	GMainContext *context;
	GMainLoop    *loop;
	gchar        *base;
	GMutex        lock;
	GCond         ready;
	GThread      *thread;
} Server;

static Server fake;

static void
route(
	SoupServer        *soup,
	SoupServerMessage *msg,
	const gchar       *path,
	GHashTable        *query,
	gpointer           user_data
){
	(void)soup;
	(void)user_data;
	if (g_str_has_prefix(path, "/jf1/") || g_str_has_prefix(path, "/jf2/"))
	{
		gchar prefix[4];

		memcpy(prefix, path + 1, 3);
		prefix[3] = '\0';
		jellyfin(msg, prefix, path + 4, query);
	}
	else if (g_str_has_prefix(path, "/plex1/") || g_strcmp0(path, "/plex1") == 0)
		plex(msg, *(path + 6) != '\0' ? path + 6 : "/", query);
	else if (g_str_has_prefix(path, "/plex-tv/"))
		plex_tv(msg, path + 8, fake.base);
	else
		respond(msg, 404, NULL);
}

static gpointer
server_thread(
	gpointer data
){
	Server *s = data;
	g_autoptr(SoupServer) soup = NULL;
	g_autoptr(GError) error = NULL;
	GSList *uris;

	g_main_context_push_thread_default(s->context);
	soup = soup_server_new(NULL, NULL);
	soup_server_add_handler(soup, NULL, route, NULL, NULL);
	/* a fixed port for the screenshot demo ($FAKE_MEDIA_PORT), else any */
	g_assert_true(soup_server_listen_local(soup, g_getenv("FAKE_MEDIA_PORT") != NULL
	                                             ? (guint)g_ascii_strtoull(g_getenv("FAKE_MEDIA_PORT"), NULL, 10) : 0,
	                                       SOUP_SERVER_LISTEN_IPV4_ONLY, &error));
	uris = soup_server_get_uris(soup);
	g_mutex_lock(&s->lock);
	s->base = g_strdup_printf("http://127.0.0.1:%d", g_uri_get_port(uris->data));
	g_cond_signal(&s->ready);
	g_mutex_unlock(&s->lock);
	g_slist_free_full(uris, (GDestroyNotify)g_uri_unref);
	g_main_loop_run(s->loop);
	/* answers still queued on this context are dropped with the server */
	soup_server_disconnect(soup);
	while (g_main_context_iteration(s->context, FALSE))
		;
	g_main_context_pop_thread_default(s->context);
	return NULL;
}

static void
server_start(
	void
){
	memset(&fake, 0, sizeof(fake));
	fake.context = g_main_context_new();
	fake.loop = g_main_loop_new(fake.context, FALSE);
	g_mutex_init(&fake.lock);
	g_cond_init(&fake.ready);
	fake.thread = g_thread_new("media-fakes", server_thread, &fake);
	g_mutex_lock(&fake.lock);
	while (fake.base == NULL)
		g_cond_wait(&fake.ready, &fake.lock);
	g_mutex_unlock(&fake.lock);
	g_setenv("LAUNCH_INFO_BASE_URL", fake.base, TRUE);
}

static void
server_stop(
	void
){
	g_main_loop_quit(fake.loop);
	g_thread_join(fake.thread);
	g_main_loop_unref(fake.loop);
	g_main_context_unref(fake.context);
	g_free(fake.base);
	g_mutex_clear(&fake.lock);
	g_cond_clear(&fake.ready);
	g_unsetenv("LAUNCH_INFO_BASE_URL");
}

/* clears the record and the switches before a test */
G_GNUC_UNUSED static void
fakes_reset(
	void
){
	g_mutex_lock(&fakes.lock);
	g_ptr_array_set_size(fakes.requests, 0);
	fakes.drop_album = FALSE;
	fakes.quick_polls = 0;
	fakes.pin_polls = 0;
	fakes.plex_busy = 0;
	fakes.plex_503s = 0;
	fakes.unauthorized_images = 0;
	fakes.hold_images = FALSE;
	fakes.blank_album = FALSE;
	fakes.drop_music_view = FALSE;
	fakes.no_views = FALSE;
	fakes.plex_music = FALSE;
	g_cond_broadcast(&fakes.images_released);
	g_mutex_unlock(&fakes.lock);
}

/* starts the fakes (call before g_test_run, after g_test_init) */
static void
fakes_start(
	void
){
	g_mutex_init(&fakes.lock);
	g_cond_init(&fakes.images_released);
	fakes.requests = g_ptr_array_new_with_free_func(g_free);
	server_start();
}

static void
fakes_stop(
	void
){
	server_stop();
	g_ptr_array_unref(fakes.requests);
	g_mutex_clear(&fakes.lock);
}

#endif /* MEDIA_FAKES_H */
