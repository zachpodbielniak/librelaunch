/* test-media.c - media servers: Jellyfin, Plex, sync, browsing, playback
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * One libsoup server on its own thread stands in for everything remote:
 *
 * - two Jellyfin servers under /jf1 and /jf2 (the second with 230 filler
 *   movies, to page, and a film with the same id as one on the first);
 * - a Plex Media Server under /plex1 (and a dead address, /plex-dead);
 * - plex.tv under /plex-tv (reached through $LAUNCH_INFO_BASE_URL).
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
static guint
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
static gint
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

static gchar *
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
		return jf_item("m1", "Movie", "Arrival", "\"ProductionYear\":2016,\"Genres\":[\"Drama\",\"Sci-Fi\"],"
		               "\"CommunityRating\":7.9,\"Overview\":\"Linguists.\",\"RunTimeTicks\":72000000000,"
		               "\"MediaType\":\"Video\",\"MediaSources\":[{\"Id\":\"ms-m1\"}],"
		               "\"UserData\":{\"PlaybackPositionTicks\":600000000,\"Played\":false,\"PlayCount\":1,"
		               "\"LastPlayedDate\":\"2026-12-01T20:00:00Z\"}");
	if (g_strcmp0(id, "s1") == 0)
		return jf_item("s1", "Series", "Firefly", "\"ProductionYear\":2002,"
		               "\"UserData\":{\"Played\":false,\"UnplayedItemCount\":2}");
	if (g_strcmp0(id, "a1") == 0)
		return jf_item("a1", "MusicAlbum", "Kind of Blue", "\"AlbumArtist\":\"Miles Davis\","
		               "\"UserData\":{\"Played\":false}");
	if (g_strcmp0(id, "s1s1") == 0)
		return jf_item("s1s1", "Season", "Season 1", "\"IndexNumber\":1,\"SeriesId\":\"s1\",\"SeriesName\":\"Firefly\"");
	if (g_strcmp0(id, "e1") == 0 || g_strcmp0(id, "e2") == 0 || g_strcmp0(id, "e3") == 0)
	{
		g_autofree gchar *extra = g_strdup_printf("\"IndexNumber\":%c,\"ParentIndexNumber\":1,\"SeriesId\":\"s1\","
		                                          "\"SeriesName\":\"Firefly\",\"SeasonId\":\"s1s1\","
		                                          "\"RunTimeTicks\":%" G_GINT64_FORMAT ",\"MediaType\":\"Video\","
		                                          "\"UserData\":{\"Played\":%s,\"PlaybackPositionTicks\":%s,"
		                                          "\"LastPlayedDate\":\"2026-12-0%cT10:00:00Z\"}",
		                                          id[1], TICKS(2600),
		                                          id[1] == '1' ? "true" : "false", id[1] == '2' ? "300000000" : "0",
		                                          id[1] == '2' ? '5' : '2');
		const gchar *names[] = { "Serenity", "The Train Job", "Bushwhacked" };

		return jf_item(id, "Episode", names[id[1] - '1'], extra);
	}
	if (g_strcmp0(id, "t1") == 0 || g_strcmp0(id, "t2") == 0)
	{
		g_autofree gchar *extra = g_strdup_printf("\"IndexNumber\":%c,\"Album\":\"Kind of Blue\",\"AlbumId\":\"a1\","
		                                          "\"RunTimeTicks\":%" G_GINT64_FORMAT ",\"MediaType\":\"Audio\"",
		                                          id[1], TICKS(540));

		return jf_item(id, "Audio", id[1] == '1' ? "So What" : "Freddie Freeloader", extra);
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
	if (g_strcmp0(path, "/Items") == 0)
	{
		const gchar *parent = query != NULL ? g_hash_table_lookup(query, "parentId") : NULL;
		const gchar *start = query != NULL ? g_hash_table_lookup(query, "startIndex") : NULL;
		gboolean changed = query != NULL && (g_hash_table_contains(query, "minDateLastSaved") ||
		                                     g_hash_table_contains(query, "minDateLastSavedForUser"));
		gint total;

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
			g_ptr_array_add(items, jf1_item("m1"));
			if (!changed)
			{
				g_ptr_array_add(items, jf1_item("s1"));
				g_mutex_lock(&fakes.lock);
				if (!fakes.drop_album)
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
					g_ptr_array_add(items, jf_item("m1", "Movie", "Arrival", NULL));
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
	                       "\"parentIndex\":1,\"grandparentTitle\":\"Severance\",\"grandparentRatingKey\":\"ps1\","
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
		respond(msg, 200, "{\"MediaContainer\":{\"Directory\":[{\"key\":\"1\",\"type\":\"movie\"},"
		                  "{\"key\":\"2\",\"type\":\"show\"},{\"key\":\"3\",\"type\":\"photo\"}]}}");
		return;
	}
	if (g_strcmp0(path, "/library/sections/1/all") == 0)
	{
		soup_message_headers_append(soup_server_message_get_response_headers(msg), "X-Plex-Container-Total-Size", "1");
		respond(msg, 200, "{\"MediaContainer\":{\"size\":1,\"Metadata\":[{\"ratingKey\":\"pm1\",\"type\":\"movie\","
		                  "\"title\":\"Dune\",\"year\":2021,\"summary\":\"Spice.\",\"thumb\":\"/library/metadata/pm1/thumb/1\","
		                  "\"art\":\"/library/metadata/pm1/art/1\",\"duration\":9300000,\"viewOffset\":120000,"
		                  "\"lastViewedAt\":1764000000,\"Genre\":[{\"tag\":\"Sci-Fi\"}]}]}}");
		return;
	}
	if (g_strcmp0(path, "/library/sections/2/all") == 0)
	{
		respond(msg, 200, "{\"MediaContainer\":{\"size\":1,\"totalSize\":1,\"Metadata\":[{\"ratingKey\":\"ps1\","
		                  "\"type\":\"show\",\"title\":\"Severance\",\"year\":2022,\"leafCount\":2,\"viewedLeafCount\":1,"
		                  "\"thumb\":\"/library/metadata/ps1/thumb/1\"}]}}");
		return;
	}
	if (g_strcmp0(path, "/library/metadata/ps1/children") == 0)
	{
		respond(msg, 200, "{\"MediaContainer\":{\"Metadata\":[{\"ratingKey\":\"ps1s1\",\"type\":\"season\","
		                  "\"title\":\"Season 1\",\"index\":1,\"parentTitle\":\"Severance\",\"parentRatingKey\":\"ps1\","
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
		                  "\"title\":\"Dune\",\"duration\":9300000,\"viewOffset\":120000,"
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
	g_assert_true(soup_server_listen_local(soup, 0, SOUP_SERVER_LISTEN_IPV4_ONLY, &error));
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
	g_mutex_lock(&fakes.lock);
	g_ptr_array_set_size(fakes.requests, 0);
	fakes.drop_album = FALSE;
	fakes.quick_polls = 0;
	fakes.pin_polls = 0;
	fakes.plex_busy = 0;
	fakes.plex_503s = 0;
	fakes.unauthorized_images = 0;
	g_mutex_unlock(&fakes.lock);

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

/* a server signed in by password (Jellyfin) or token (Plex), added */
static gchar *
add_server(
	Fixture     *f,
	const gchar *backend,
	const gchar *where,
	const gchar *name
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchMediaServer) server = NULL;
	g_autoptr(LaunchMediaLogin) login = NULL;
	g_autofree gchar *url = g_strdup_printf("%s/%s", fake.base, where);
	g_autofree gchar *token = NULL;

	server = launch_media_manager_new_server(f->media, backend, name, url, &error);
	g_assert_no_error(error);
	if (g_strcmp0(backend, "jellyfin") == 0)
		login = launch_media_login_new(LAUNCH_MEDIA_LOGIN_PASSWORD, "zach", "secret");
	else
		login = launch_media_login_new(LAUNCH_MEDIA_LOGIN_TOKEN, NULL, PLEX_TOKEN);
	g_assert_true(launch_media_manager_login_begin(f->media, server, login, NULL, &error));
	g_assert_cmpint(launch_media_manager_login_finish(f->media, server, login, &token, NULL, &error), ==,
	                LAUNCH_MEDIA_LOGIN_DONE);
	g_assert_no_error(error);
	g_assert_true(launch_media_manager_add_server(f->media, server, token, &error));
	g_assert_no_error(error);
	return g_strdup(server->id);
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

	episode = launch_media_entry_new("e2", LAUNCH_MEDIA_ENTRY_EPISODE, "The Train Job");
	episode->series_title = g_strdup("Firefly");
	episode->parent_index = 1;
	episode->index = 2;
	label = launch_media_entry_get_label(episode);
	g_assert_cmpstr(label, ==, "Firefly · S01E02 · The Train Job");
	copy = launch_media_entry_copy(episode);
	g_assert_cmpstr(copy->series_title, ==, "Firefly");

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
	/* 3 + (230 fillers + Arrival) + 2 */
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
	g_assert_cmpstr(launch_item_get_description(arrival), ==, "Linguists.");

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
	g_assert_cmpuint(count_requests("/jf1/Items", "minDateLastSaved=", NULL), ==, 1);
	g_assert_cmpuint(count_requests("/jf1/Items", "minDateLastSavedForUser=", NULL), ==, 1);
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
	g_assert_cmpstr(entry->title, ==, "The Train Job");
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
	g_assert_cmpstr(found->title, ==, "Bushwhacked");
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
	/* jf1: Arrival (resume) + e2 (next up); plex: pe2 */
	g_assert_cmpuint(next->len, ==, 3);
	entry = g_ptr_array_index(next, 0);
	g_assert_cmpstr(entry->ref, ==, "pe2");
	g_assert_cmpstr(entry->server_id, ==, px);
	g_assert_cmpstr(entry->series_title, ==, "Severance");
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
	g_autofree gchar *px = NULL;
	g_autofree gchar *mpv = NULL;
	g_autofree gchar *include_text = NULL;
	g_autoptr(LaunchCommand) movie = NULL;
	g_autoptr(LaunchCommand) show = NULL;
	g_autoptr(LaunchCommand) album = NULL;
	g_autoptr(LaunchCommand) episode = NULL;
	g_autoptr(LaunchCommand) plex_movie = NULL;
	g_autoptr(LaunchCommand) other = NULL;
	g_auto(GStrv) argv = NULL;
	g_autofree gchar *joined = NULL;
	const gchar *include;
	struct stat st;
	guint i;

	(void)data;
	jf1 = add_server(f, "jellyfin", "jf1", "Living room");
	px = add_server(f, "plex", "plex1", "Den");
	g_assert_true(launch_media_manager_sync(f->media, NULL, TRUE, NULL, NULL, NULL, NULL, &error));
	mpv = fake_mpv_dir(f);
	g_assert_true(launch_config_set_string(f->config, "media.player", mpv, &error));

	/* a movie resumes where it was left; the token is in a 0600 file */
	movie = command_for(f, media_item(f, "jellyfin", jf1, "m1"), NULL);
	argv = launch_command_get_argv(movie);
	g_assert_cmpstr(argv[0], ==, mpv);
	g_assert_cmpstr(arg_with(argv, "--start="), ==, "--start=60.000");
	g_assert_cmpstr(arg_with(argv, "--force-media-title="), ==, "--force-media-title=Arrival");
	g_assert_nonnull(arg_with(argv, "--input-ipc-server="));
	g_assert_nonnull(strstr(arg_with(argv, "http://"), "/Videos/m1/stream?static=true&mediaSourceId=ms-m1"));
	include = arg_with(argv, "--include=") + strlen("--include=");
	g_assert_cmpint(g_stat(include, &st), ==, 0);
	g_assert_cmpint(st.st_mode & 0777, ==, 0600);
	include_text = read_text(include);
	g_assert_nonnull(strstr(include_text, "http-header-fields-append=Authorization: MediaBrowser "));
	g_assert_nonnull(strstr(include_text, "Token=\"" JF_TOKEN "\""));
	joined = g_strjoinv(" ", argv);
	g_assert_null(strstr(joined, JF_TOKEN));
	g_assert_nonnull(launch_command_get_env(movie, "LAUNCH_MEDIA_PLAYBACK"));
	g_clear_pointer(&argv, g_strfreev);
	g_clear_pointer(&joined, g_free);

	/* a show plays its next episode and the rest of its season, sought
	 * over IPC (no --start, which would apply to every entry) */
	show = command_for(f, media_item(f, "jellyfin", jf1, "s1"), NULL);
	argv = launch_command_get_argv(show);
	g_assert_null(arg_with(argv, "--start="));
	g_assert_null(arg_with(argv, "--force-media-title="));
	for (i = 0; argv[i] != NULL && !g_str_has_prefix(argv[i], "http://"); i++)
		;
	g_assert_nonnull(strstr(argv[i], "/Videos/e2/"));
	g_assert_nonnull(strstr(argv[i + 1], "/Videos/e3/"));
	g_assert_null(argv[i + 2]);
	g_clear_pointer(&argv, g_strfreev);

	/* an album: every track, as audio */
	album = command_for(f, media_item(f, "jellyfin", jf1, "a1"), NULL);
	argv = launch_command_get_argv(album);
	for (i = 0; argv[i] != NULL && !g_str_has_prefix(argv[i], "http://"); i++)
		;
	g_assert_nonnull(strstr(argv[i], "/Audio/t1/stream?static=true"));
	g_assert_nonnull(strstr(argv[i + 1], "/Audio/t2/stream"));
	g_clear_pointer(&argv, g_strfreev);

	/* one episode, from a given point */
	episode = command_for(f, media_item(f, "jellyfin", jf1, "s1"), "entry=e3;start=5000");
	argv = launch_command_get_argv(episode);
	g_assert_cmpstr(arg_with(argv, "--start="), ==, "--start=5.000");
	g_assert_cmpstr(arg_with(argv, "--force-media-title="), ==, "--force-media-title=Firefly · S01E03 · Bushwhacked");
	g_clear_pointer(&argv, g_strfreev);

	/* Plex: the file of the first part, the token as a header */
	plex_movie = command_for(f, media_item(f, "plex", px, "pm1"), NULL);
	argv = launch_command_get_argv(plex_movie);
	g_assert_true(g_str_has_suffix(arg_with(argv, "http://"), "/plex1/library/parts/77/1/file.mkv"));
	g_assert_cmpstr(arg_with(argv, "--start="), ==, "--start=120.000");
	g_free(include_text);
	include_text = read_text(arg_with(argv, "--include=") + strlen("--include="));
	g_assert_nonnull(strstr(include_text, "http-header-fields-append=X-Plex-Token: " PLEX_TOKEN));
	g_clear_pointer(&argv, g_strfreev);

	/* another player: no IPC, no option file; the token in the URL */
	g_assert_true(launch_config_set_string(f->config, "media.player", "true --flag", &error));
	other = command_for(f, media_item(f, "jellyfin", jf1, "m1"), NULL);
	argv = launch_command_get_argv(other);
	g_assert_cmpstr(argv[0], ==, "true");
	g_assert_cmpstr(argv[1], ==, "--flag");
	g_assert_null(arg_with(argv, "--input-ipc-server="));
	g_assert_null(arg_with(argv, "--include="));
	g_assert_nonnull(strstr(argv[2], "&ApiKey=" JF_TOKEN));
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
	/* Arrival is 7200 s long: 6600 s is past 90 % */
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
	include = g_strdup(arg_with(launch_command_get_argv(launch_session_get_command(session)), "--include=") +
	                   strlen("--include="));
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
	/* fake mpv was not given the token on its command line */
	log_text = read_text(log);
	g_assert_null(strstr(log_text, JF_TOKEN));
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
	/* Firefly: next up is e2 (at 30 s), then e3 */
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
	g_assert_nonnull(strstr(log_text, "force-media-title\",\"Firefly · S01E03 · Bushwhacked\""));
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
	g_mutex_init(&fakes.lock);
	fakes.requests = g_ptr_array_new_with_free_func(g_free);
	server_start();
#define ADD(path, func) g_test_add(path, Fixture, NULL, fixture_setup, func, fixture_teardown)
	ADD("/media/types", test_types);
	ADD("/media/backends", test_backends);
	ADD("/media/servers", test_servers);
	ADD("/media/jellyfin/login", test_jellyfin_login);
	ADD("/media/plex/login", test_plex_login);
	ADD("/media/sync", test_sync);
	ADD("/media/sync-async", test_sync_async);
	ADD("/media/children-and-continue", test_children_and_continue);
	ADD("/media/commands", test_commands);
	ADD("/media/playback/jellyfin", test_playback_jellyfin);
	ADD("/media/playback/plex", test_playback_plex);
	ADD("/media/playback/playlist", test_playback_playlist);
	ADD("/media/playback/no-ipc", test_playback_no_ipc);
#undef ADD
	status = g_test_run();
	server_stop();
	g_ptr_array_unref(fakes.requests);
	g_mutex_clear(&fakes.lock);
	return status;
}
