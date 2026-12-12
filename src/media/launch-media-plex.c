/* launch-media-plex.c - the "plex" media-server backend
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Plex Media Server, spoken in JSON (`Accept: application/json`) with
 * `X-Plex-Pms-Api-Version: 1.2.5`.  Every request names this client
 * (`X-Plex-Client-Identifier`, the server record's device id) and carries
 * `X-Plex-Token`.  Sign-in is the plex.tv PIN flow (open a link, approve,
 * poll the PIN) followed by discovery of the account's servers
 * (plex.tv /api/v2/resources, each with its own token), or a token you
 * paste.  Libraries are /library/sections/N/all (paged with
 * X-Plex-Container-Start/Size); children are /library/metadata/K/children;
 * continue watching is /hubs/continueWatching; playback is the file of
 * the item's first Part, reported with /:/timeline in milliseconds and
 * marked with /:/scrobble.  Images need the token (a header, so the
 * cached URL holds none).  Endpoints: docs/providers/plex.org.
 */

#include <string.h>
#include "media/launch-media-private.h"

#define PLEX_TV         "https://plex.tv"
#define PLEX_AUTH_APP   "https://app.plex.tv/auth#"
#define PLEX_API        "1.2.5"
#define PLEX_PAGE       (200)
#define PLEX_CONTINUE   (24)
#define PLEX_LIBRARY_ID "com.plexapp.plugins.library"

struct _LaunchMediaPlex
{
	GObject parent_instance;
};

#define LAUNCH_TYPE_MEDIA_PLEX (launch_media_plex_get_type ())
G_DECLARE_FINAL_TYPE(LaunchMediaPlex, launch_media_plex, LAUNCH, MEDIA_PLEX, GObject)

static void launch_media_plex_backend_init(LaunchMediaBackendInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(LaunchMediaPlex, launch_media_plex, G_TYPE_OBJECT,
                              G_IMPLEMENT_INTERFACE(LAUNCH_TYPE_MEDIA_BACKEND, launch_media_plex_backend_init))

/* -- requests ------------------------------------------------------------------- */

/* the X-Plex-* headers naming this client, with the token when given */
static gchar **
client_headers(
	const LaunchMediaServer *server,
	const gchar             *token
){
	GPtrArray *headers = g_ptr_array_new();

	g_ptr_array_add(headers, g_strdup_printf("X-Plex-Client-Identifier: %s",
	                                         server->device_id != NULL && *server->device_id != '\0'
	                                         ? server->device_id : "librelaunch"));
	g_ptr_array_add(headers, g_strdup("X-Plex-Product: " LAUNCH_MEDIA_CLIENT));
	g_ptr_array_add(headers, g_strdup_printf("X-Plex-Version: %s", launch_get_version_string()));
	g_ptr_array_add(headers, g_strdup("X-Plex-Platform: Linux"));
	g_ptr_array_add(headers, g_strdup_printf("X-Plex-Device-Name: %s", g_get_host_name()));
	g_ptr_array_add(headers, g_strdup("X-Plex-Pms-Api-Version: " PLEX_API));
	if (token != NULL && *token != '\0')
		g_ptr_array_add(headers, g_strdup_printf("X-Plex-Token: %s", token));
	g_ptr_array_add(headers, NULL);
	return (gchar **)g_ptr_array_free(headers, FALSE);
}

/* a plex.tv URL ($LAUNCH_INFO_BASE_URL/plex-tv/... in tests) */
static gchar *
plex_tv_url(
	const gchar *path
){
	return launch_http_url("plex-tv", PLEX_TV, path);
}

/* sends one request to @url with the client headers */
static gboolean
plex_call(
	SoupSession              *session,
	const LaunchMediaServer  *server,
	const gchar              *token,
	const gchar              *method,
	const gchar              *url,
	const gchar * const      *extra,
	JsonNode                **json,
	SoupMessageHeaders      **response_headers,
	GCancellable             *cancellable,
	GError                  **error
){
	g_auto(GStrv) base = client_headers(server, token);
	g_autoptr(GPtrArray) all = g_ptr_array_new();
	guint i;

	for (i = 0; base[i] != NULL; i++)
		g_ptr_array_add(all, base[i]);
	for (i = 0; extra != NULL && extra[i] != NULL; i++)
		g_ptr_array_add(all, (gpointer)extra[i]);
	g_ptr_array_add(all, NULL);
	return launch_media_http_call(session, method, url, (const gchar * const *)all->pdata, NULL, json,
	                              response_headers, cancellable, error);
}

/* a GET on the server, answering JSON */
static JsonNode *
plex_get(
	SoupSession              *session,
	const LaunchMediaServer  *server,
	const gchar              *token,
	const gchar              *path,
	GCancellable             *cancellable,
	GError                  **error
){
	g_autofree gchar *url = launch_media_server_build_url(server, path);
	JsonNode *json = NULL;

	if (!plex_call(session, server, token, "GET", url, NULL, &json, NULL, cancellable, error))
		return NULL;
	if (json == NULL)
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NETWORK, "%s: empty answer", url);
	return json;
}

/* the MediaContainer object of an answer */
static JsonObject *
container_of(
	JsonNode *json
){
	JsonObject *root;

	if (json == NULL || !JSON_NODE_HOLDS_OBJECT(json))
		return NULL;
	root = json_node_get_object(json);
	if (json_object_has_member(root, "MediaContainer") &&
	    JSON_NODE_HOLDS_OBJECT(json_object_get_member(root, "MediaContainer")))
		return json_object_get_object_member(root, "MediaContainer");
	return NULL;
}

/* an array member of an object, or NULL */
static JsonArray *
array_member(
	JsonObject  *object,
	const gchar *member
){
	if (object == NULL || !json_object_has_member(object, member) ||
	    !JSON_NODE_HOLDS_ARRAY(json_object_get_member(object, member)))
		return NULL;
	return json_object_get_array_member(object, member);
}

/* the ratingKey of an item: a string, though old servers send a number */
static gchar *
rating_key(
	JsonObject *item
){
	const gchar *text = launch_media_json_string(item, "ratingKey");
	gint64 number;

	if (text != NULL)
		return g_strdup(text);
	number = launch_media_json_int(item, "ratingKey");
	return number > 0 ? g_strdup_printf("%" G_GINT64_FORMAT, number) : NULL;
}

/* -- items ---------------------------------------------------------------------- */

/* an image of the server, resized by its transcoder (token in a header) */
static gchar *
image_url(
	const LaunchMediaServer *server,
	const gchar             *path,
	gint                     width,
	gint                     height
){
	g_autofree gchar *escaped = NULL;
	g_autofree gchar *query = NULL;

	if (path == NULL || *path == '\0')
		return NULL;
	escaped = g_uri_escape_string(path, NULL, FALSE);
	query = g_strdup_printf("/photo/:/transcode?url=%s&width=%d&height=%d&minSize=1&upscale=1&format=jpg", escaped,
	                        width, height);
	return launch_media_server_build_url(server, query);
}

/* watched: a movie or track seen, a show or album with nothing left */
static gboolean
is_played(
	JsonObject *item
){
	gint64 leaves = launch_media_json_int(item, "leafCount");

	if (leaves > 0)
		return launch_media_json_int(item, "viewedLeafCount") >= leaves;
	return launch_media_json_int(item, "viewCount") > 0;
}

/* a library kind for a Plex type, or -1 */
static gint
item_kind(
	const gchar *type
){
	if (g_strcmp0(type, "movie") == 0)
		return LAUNCH_ITEM_KIND_MOVIE;
	if (g_strcmp0(type, "show") == 0)
		return LAUNCH_ITEM_KIND_SHOW;
	if (g_strcmp0(type, "album") == 0)
		return LAUNCH_ITEM_KIND_ALBUM;
	return -1;
}

/* sets a numeric field ("0" included: a change back to zero must stick) */
static void
set_int_field(
	LaunchScanResult *result,
	const gchar      *key,
	gint64            value
){
	g_autofree gchar *text = g_strdup_printf("%" G_GINT64_FORMAT, value);

	launch_scan_result_set_field(result, key, text);
}

/* one library item as a scan result */
static LaunchScanResult *
result_from_item(
	const LaunchMediaServer *server,
	JsonObject              *item
){
	g_autofree gchar *key = rating_key(item);
	const gchar *title = launch_media_json_string(item, "title");
	gint kind = item_kind(launch_media_json_string(item, "type"));
	LaunchScanResult *result;
	JsonArray *genres;
	gint64 duration;
	gboolean played;

	if (key == NULL || title == NULL || kind < 0)
		return NULL;
	result = launch_scan_result_new(key, title, (LaunchItemKind)kind);
	result->description = g_strdup(launch_media_json_string(item, "summary"));
	result->cover = image_url(server, launch_media_json_string(item, "thumb"), 600, 900);
	result->hero = image_url(server, launch_media_json_string(item, "art"), 1920, 1080);

	if (launch_media_json_int(item, "year") > 0)
		set_int_field(result, "year", launch_media_json_int(item, "year"));
	genres = array_member(item, "Genre");
	if (genres != NULL)
	{
		g_autoptr(GString) joined = g_string_new(NULL);
		guint i;

		for (i = 0; i < json_array_get_length(genres); i++)
			g_string_append_printf(joined, "%s%s", i > 0 ? ", " : "",
			                       launch_media_json_string(json_array_get_object_element(genres, i), "tag"));
		launch_scan_result_set_field(result, "genres", joined->str);
	}
	if (kind == LAUNCH_ITEM_KIND_ALBUM)
		launch_scan_result_set_field(result, "artist", launch_media_json_string(item, "parentTitle"));

	duration = launch_media_json_int(item, "duration");
	played = is_played(item);
	set_int_field(result, "media_duration", duration);
	if (duration > 0)
		set_int_field(result, "runtime", duration / 60000);
	set_int_field(result, "media_position", played ? 0 : launch_media_json_int(item, "viewOffset"));
	launch_scan_result_set_field(result, "media_played", played ? "true" : "false");
	set_int_field(result, "media_play_count", launch_media_json_int(item, "viewCount"));
	if (launch_media_json_int(item, "lastViewedAt") > 0)
		set_int_field(result, "media_last_played", launch_media_json_int(item, "lastViewedAt"));
	if (launch_media_json_int(item, "leafCount") > 0)
		set_int_field(result, "media_unplayed",
		              launch_media_json_int(item, "leafCount") - launch_media_json_int(item, "viewedLeafCount"));
	return result;
}

static LaunchMediaEntryKind
entry_kind(
	const gchar *type
){
	if (g_strcmp0(type, "movie") == 0)
		return LAUNCH_MEDIA_ENTRY_MOVIE;
	if (g_strcmp0(type, "show") == 0)
		return LAUNCH_MEDIA_ENTRY_SHOW;
	if (g_strcmp0(type, "season") == 0)
		return LAUNCH_MEDIA_ENTRY_SEASON;
	if (g_strcmp0(type, "episode") == 0)
		return LAUNCH_MEDIA_ENTRY_EPISODE;
	if (g_strcmp0(type, "album") == 0)
		return LAUNCH_MEDIA_ENTRY_ALBUM;
	if (g_strcmp0(type, "track") == 0)
		return LAUNCH_MEDIA_ENTRY_TRACK;
	return LAUNCH_MEDIA_ENTRY_OTHER;
}

/* any item as an entry */
static LaunchMediaEntry *
entry_from_item(
	const LaunchMediaServer *server,
	JsonObject              *item
){
	g_autofree gchar *key = rating_key(item);
	LaunchMediaEntry *entry;
	gint64 leaves;

	if (key == NULL)
		return NULL;
	entry = launch_media_entry_new(key, entry_kind(launch_media_json_string(item, "type")),
	                               launch_media_json_string(item, "title"));
	entry->index = (gint)launch_media_json_int(item, "index");
	entry->parent_index = (gint)launch_media_json_int(item, "parentIndex");
	entry->year = (gint)launch_media_json_int(item, "year");
	entry->duration = launch_media_json_int(item, "duration");
	entry->played = is_played(item);
	entry->position = entry->played ? 0 : launch_media_json_int(item, "viewOffset");
	entry->play_count = (gint)launch_media_json_int(item, "viewCount");
	entry->last_played = launch_media_json_int(item, "lastViewedAt");
	leaves = launch_media_json_int(item, "leafCount");
	entry->unplayed = leaves > 0 ? (gint)(leaves - launch_media_json_int(item, "viewedLeafCount")) : 0;
	entry->image = image_url(server, launch_media_json_string(item, "thumb"), 480, 270);
	switch (entry->kind)
	{
	case LAUNCH_MEDIA_ENTRY_EPISODE:
		entry->series_title = g_strdup(launch_media_json_string(item, "grandparentTitle"));
		entry->series_ref = g_strdup(launch_media_json_string(item, "grandparentRatingKey"));
		entry->parent_ref = g_strdup(launch_media_json_string(item, "parentRatingKey"));
		break;
	case LAUNCH_MEDIA_ENTRY_SEASON:
	case LAUNCH_MEDIA_ENTRY_TRACK:
		entry->series_title = g_strdup(launch_media_json_string(item, "parentTitle"));
		entry->series_ref = g_strdup(launch_media_json_string(item, "parentRatingKey"));
		entry->parent_ref = g_strdup(entry->series_ref);
		break;
	default:
		break;
	}
	return entry;
}

/* entries of a Metadata array */
static void
add_entries(
	const LaunchMediaServer *server,
	JsonArray               *metadata,
	GPtrArray               *out,
	GHashTable              *seen
){
	guint i;

	for (i = 0; metadata != NULL && i < json_array_get_length(metadata); i++)
	{
		JsonNode *node = json_array_get_element(metadata, i);
		LaunchMediaEntry *entry;

		if (!JSON_NODE_HOLDS_OBJECT(node))
			continue;
		entry = entry_from_item(server, json_node_get_object(node));
		if (entry == NULL)
			continue;
		if (seen != NULL)
		{
			if (g_hash_table_contains(seen, entry->ref))
			{
				launch_media_entry_free(entry);
				continue;
			}
			g_hash_table_add(seen, g_strdup(entry->ref));
		}
		g_ptr_array_add(out, entry);
	}
}

/* -- sign-in and discovery ------------------------------------------------------ */

static gboolean
plex_login_begin(
	LaunchMediaBackend  *backend,
	LaunchMediaServer   *server,
	LaunchMediaLogin    *login,
	GCancellable        *cancellable,
	GError             **error
){
	g_autoptr(SoupSession) session = NULL;
	g_autoptr(JsonNode) pin = NULL;
	g_autofree gchar *url = NULL;
	g_autofree gchar *client = NULL;
	g_autofree gchar *code = NULL;
	JsonObject *object;
	gint64 expires_in;
	gint64 id;

	(void)backend;
	if (login->method != LAUNCH_MEDIA_LOGIN_PIN)
	{
		if (login->method == LAUNCH_MEDIA_LOGIN_TOKEN)
			return TRUE;
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_SUPPORTED,
		            "Plex signs in with plex.tv (a PIN) or a token you paste");
		return FALSE;
	}

	/* a strong PIN: long-lived, for the app.plex.tv link */
	session = launch_media_http_session(NULL);
	url = plex_tv_url("/api/v2/pins?strong=true");
	if (!plex_call(session, server, NULL, "POST", url, NULL, &pin, NULL, cancellable, error))
		return FALSE;
	object = pin != NULL && JSON_NODE_HOLDS_OBJECT(pin) ? json_node_get_object(pin) : NULL;
	id = launch_media_json_int(object, "id");
	if (id <= 0 || launch_media_json_string(object, "code") == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NETWORK, "plex.tv did not create a PIN");
		return FALSE;
	}
	g_free(login->handle);
	login->handle = g_strdup_printf("%" G_GINT64_FORMAT, id);
	g_free(login->code);
	login->code = g_strdup(launch_media_json_string(object, "code"));
	client = g_uri_escape_string(server->device_id != NULL ? server->device_id : "librelaunch", NULL, FALSE);
	code = g_uri_escape_string(login->code, NULL, FALSE);
	g_free(login->link);
	login->link = g_strdup_printf(PLEX_AUTH_APP "?clientID=%s&code=%s&context%%5Bdevice%%5D%%5Bproduct%%5D="
	                              LAUNCH_MEDIA_CLIENT, client, code);
	login->interval = 2;
	expires_in = launch_media_json_int(object, "expiresIn");
	login->expires = g_get_real_time() / G_USEC_PER_SEC + (expires_in > 0 ? expires_in : 1800);
	return TRUE;
}

/* names the server and finds its machine id from the server itself */
static gboolean
describe_server(
	SoupSession        *session,
	LaunchMediaServer  *server,
	const gchar        *token,
	gchar             **version,
	GCancellable       *cancellable,
	GError            **error
){
	g_autoptr(JsonNode) root = NULL;
	JsonObject *container;

	/* "/" needs the token: it proves the token is good for this server */
	root = plex_get(session, server, token, "/", cancellable, error);
	if (root == NULL)
		return FALSE;
	container = container_of(root);
	if (container == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NETWORK, "%s is not a Plex Media Server", server->url);
		return FALSE;
	}
	if (server->name == NULL || *server->name == '\0')
	{
		g_free(server->name);
		server->name = g_strdup(launch_media_json_string(container, "friendlyName") != NULL
		                        ? launch_media_json_string(container, "friendlyName") : "Plex");
	}
	if (launch_media_json_string(container, "machineIdentifier") != NULL)
	{
		g_free(server->machine_id);
		server->machine_id = g_strdup(launch_media_json_string(container, "machineIdentifier"));
	}
	if (version != NULL)
		*version = g_strdup(launch_media_json_string(container, "version"));
	return TRUE;
}

static LaunchMediaLoginStatus
plex_login_finish(
	LaunchMediaBackend  *backend,
	LaunchMediaServer   *server,
	LaunchMediaLogin    *login,
	gchar              **token,
	GCancellable        *cancellable,
	GError             **error
){
	g_autoptr(SoupSession) session = launch_media_http_session(server);

	(void)backend;
	if (login->method == LAUNCH_MEDIA_LOGIN_PIN)
	{
		g_autoptr(JsonNode) pin = NULL;
		g_autofree gchar *path = NULL;
		g_autofree gchar *url = NULL;
		JsonObject *object;
		const gchar *auth;

		if (login->handle == NULL)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "the plex.tv sign-in was not started");
			return LAUNCH_MEDIA_LOGIN_FAILED;
		}
		path = g_strdup_printf("/api/v2/pins/%s", login->handle);
		url = plex_tv_url(path);
		if (!plex_call(session, server, NULL, "GET", url, NULL, &pin, NULL, cancellable, error))
			return LAUNCH_MEDIA_LOGIN_FAILED;
		object = pin != NULL && JSON_NODE_HOLDS_OBJECT(pin) ? json_node_get_object(pin) : NULL;
		auth = launch_media_json_string(object, "authToken");
		if (auth == NULL || *auth == '\0')
		{
			if (login->expires > 0 && g_get_real_time() / G_USEC_PER_SEC > login->expires)
			{
				g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_AUTH, "the plex.tv PIN expired; start again");
				return LAUNCH_MEDIA_LOGIN_FAILED;
			}
			return LAUNCH_MEDIA_LOGIN_PENDING;
		}
		/* the account's token: launch_media_backend_discover() turns it
		 * into a token per server */
		*token = g_strdup(auth);
		return LAUNCH_MEDIA_LOGIN_DONE;
	}
	if (login->method == LAUNCH_MEDIA_LOGIN_TOKEN)
	{
		if (login->secret == NULL || *login->secret == '\0')
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "no token given");
			return LAUNCH_MEDIA_LOGIN_FAILED;
		}
		/* a server URL: check the token against that server */
		if (server->url != NULL && *server->url != '\0' &&
		    !describe_server(session, server, login->secret, NULL, cancellable, error))
			return LAUNCH_MEDIA_LOGIN_FAILED;
		*token = g_strdup(login->secret);
		return LAUNCH_MEDIA_LOGIN_DONE;
	}
	g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_SUPPORTED, "Plex signs in with plex.tv (a PIN) or a token");
	return LAUNCH_MEDIA_LOGIN_FAILED;
}

/* the rank of a connection: local, then direct remote, then relayed */
static gint
connection_rank(
	JsonObject *connection
){
	if (launch_media_json_bool(connection, "relay"))
		return 2;
	if (launch_media_json_bool(connection, "local"))
		return 0;
	return 1;
}

static GPtrArray *
plex_discover(
	LaunchMediaBackend  *backend,
	LaunchMediaServer   *server,
	const gchar         *account_token,
	GCancellable        *cancellable,
	GError             **error
){
	g_autoptr(SoupSession) session = launch_media_http_session(NULL);
	g_autoptr(JsonNode) resources = NULL;
	g_autofree gchar *url = NULL;
	GPtrArray *out;
	JsonArray *list;
	guint i;

	(void)backend;
	url = plex_tv_url("/api/v2/resources?includeHttps=1&includeRelay=1&includeIPv6=1");
	if (!plex_call(session, server, account_token, "GET", url, NULL, &resources, NULL, cancellable, error))
		return NULL;
	list = resources != NULL && JSON_NODE_HOLDS_ARRAY(resources) ? json_node_get_array(resources) : NULL;
	out = g_ptr_array_new_with_free_func((GDestroyNotify)launch_media_discovered_free);
	for (i = 0; list != NULL && i < json_array_get_length(list); i++)
	{
		JsonObject *resource = json_array_get_object_element(list, i);
		const gchar *provides = launch_media_json_string(resource, "provides");
		g_auto(GStrv) roles = g_strsplit(provides != NULL ? provides : "", ",", -1);
		JsonArray *connections = array_member(resource, "connections");
		LaunchMediaDiscovered *found;
		GPtrArray *uris;
		gint rank;
		guint c;

		if (!g_strv_contains((const gchar * const *)roles, "server"))
			continue;
		found = g_new0(LaunchMediaDiscovered, 1);
		found->name = g_strdup(launch_media_json_string(resource, "name"));
		found->machine_id = g_strdup(launch_media_json_string(resource, "clientIdentifier"));
		found->token = g_strdup(launch_media_json_string(resource, "accessToken") != NULL
		                        ? launch_media_json_string(resource, "accessToken") : account_token);
		found->owned = launch_media_json_bool(resource, "owned");

		/* best first: local, then direct, then relayed (slow, capped) */
		uris = g_ptr_array_new();
		for (rank = 0; rank <= 2; rank++)
			for (c = 0; connections != NULL && c < json_array_get_length(connections); c++)
			{
				JsonObject *connection = json_array_get_object_element(connections, c);
				const gchar *uri = launch_media_json_string(connection, "uri");

				if (uri != NULL && connection_rank(connection) == rank)
					g_ptr_array_add(uris, g_strdup(uri));
			}
		g_ptr_array_add(uris, NULL);
		found->uris = (gchar **)g_ptr_array_free(uris, FALSE);
		g_ptr_array_add(out, found);
	}
	return out;
}

static gchar *
plex_get_info(
	LaunchMediaBackend  *backend,
	LaunchMediaServer   *server,
	const gchar         *token,
	GCancellable        *cancellable,
	GError             **error
){
	g_autoptr(SoupSession) session = launch_media_http_session(server);
	g_autoptr(LaunchMediaServer) probe = launch_media_server_copy(server);
	g_autofree gchar *version = NULL;

	(void)backend;
	g_free(probe->name);
	probe->name = NULL;
	if (!describe_server(session, probe, token, &version, cancellable, error))
		return NULL;
	return g_strdup_printf("Plex %s on %s", version != NULL ? version : "?", probe->name);
}

/* -- library ------------------------------------------------------------------- */

/* a section's type as a library kind, or -1 to skip it (photos, clips) */
static gint
section_kind(
	const gchar *type
){
	if (g_strcmp0(type, "movie") == 0)
		return LAUNCH_MEDIA_LIBRARY_MOVIES;
	if (g_strcmp0(type, "show") == 0)
		return LAUNCH_MEDIA_LIBRARY_SHOWS;
	if (g_strcmp0(type, "artist") == 0)
		return LAUNCH_MEDIA_LIBRARY_MUSIC;
	return -1;
}

/* the Plex type number of a library's top-level items */
static gint
section_type(
	LaunchMediaLibraryKind kind
){
	switch (kind)
	{
	case LAUNCH_MEDIA_LIBRARY_SHOWS:
		return 2;
	case LAUNCH_MEDIA_LIBRARY_MUSIC:
		return 9; /* its albums */
	case LAUNCH_MEDIA_LIBRARY_MOVIES:
	case LAUNCH_MEDIA_LIBRARY_MIXED:
	case LAUNCH_MEDIA_LIBRARY_OTHER:
	default:
		return 1;
	}
}

/* the server's sections (/library/sections) that hold movies, shows or
 * music: its libraries */
static GPtrArray *
plex_libraries(
	SoupSession              *session,
	const LaunchMediaServer  *server,
	const gchar              *token,
	GCancellable             *cancellable,
	GError                  **error
){
	g_autoptr(JsonNode) sections = NULL;
	GPtrArray *libraries;
	JsonArray *directories;
	guint i;

	sections = plex_get(session, server, token, "/library/sections", cancellable, error);
	if (sections == NULL)
		return NULL;
	libraries = g_ptr_array_new_with_free_func((GDestroyNotify)launch_media_library_free);
	directories = array_member(container_of(sections), "Directory");
	for (i = 0; directories != NULL && i < json_array_get_length(directories); i++)
	{
		JsonObject *section = json_array_get_object_element(directories, i);
		g_autofree gchar *key = NULL;
		LaunchMediaLibrary *library;
		gint kind;

		if (section == NULL)
			continue;
		kind = section_kind(launch_media_json_string(section, "type"));
		if (kind < 0)
			continue;
		key = launch_media_json_string(section, "key") != NULL ? g_strdup(launch_media_json_string(section, "key"))
		      : g_strdup_printf("%" G_GINT64_FORMAT, launch_media_json_int(section, "key"));
		library = launch_media_library_new(NULL, key, launch_media_json_string(section, "title"),
		                                   (LaunchMediaLibraryKind)kind);
		library->position = (gint)libraries->len;
		g_ptr_array_add(libraries, library);
	}
	return libraries;
}

static GPtrArray *
plex_list_libraries(
	LaunchMediaBackend  *backend,
	LaunchMediaServer   *server,
	const gchar         *token,
	GCancellable        *cancellable,
	GError             **error
){
	g_autoptr(SoupSession) session = launch_media_http_session(server);

	(void)backend;
	return plex_libraries(session, server, token, cancellable, error);
}

/* pages through one section's items, optionally filtered */
static gboolean
scan_section(
	SoupSession               *session,
	const LaunchMediaServer   *server,
	const gchar               *token,
	const LaunchMediaLibrary  *library,
	const gchar               *filter,
	GHashTable               *seen,
	GPtrArray                *results,
	GCancellable             *cancellable,
	GError                  **error
){
	gint64 start;
	gint64 total;

	for (start = 0, total = -1; total < 0 || start < total; start += PLEX_PAGE)
	{
		g_autofree gchar *path = NULL;
		g_autofree gchar *url = NULL;
		g_autofree gchar *start_header = NULL;
		g_autofree gchar *size_header = NULL;
		g_autoptr(JsonNode) page = NULL;
		g_autoptr(SoupMessageHeaders) answer = NULL;
		const gchar *extra[3];
		const gchar *total_header;
		JsonObject *container;
		JsonArray *metadata;
		guint n;
		guint i;

		path = g_strdup_printf("/library/sections/%s/all?type=%d%s%s", library->id, section_type(library->kind),
		                       filter != NULL ? "&" : "", filter != NULL ? filter : "");
		url = launch_media_server_build_url(server, path);
		start_header = g_strdup_printf("X-Plex-Container-Start: %" G_GINT64_FORMAT, start);
		size_header = g_strdup_printf("X-Plex-Container-Size: %d", PLEX_PAGE);
		extra[0] = start_header;
		extra[1] = size_header;
		extra[2] = NULL;
		if (!plex_call(session, server, token, "GET", url, extra, &page, &answer, cancellable, error))
			return FALSE;
		container = container_of(page);
		metadata = array_member(container, "Metadata");
		n = metadata != NULL ? json_array_get_length(metadata) : 0;

		/* the total: a header, or the container's totalSize; a server that
		 * ignores paging sends everything at once (fewer than a page, or
		 * no total at all) */
		total_header = answer != NULL ? soup_message_headers_get_one(answer, "X-Plex-Container-Total-Size") : NULL;
		if (total_header != NULL)
			total = g_ascii_strtoll(total_header, NULL, 10);
		else if (launch_media_json_int(container, "totalSize") > 0)
			total = launch_media_json_int(container, "totalSize");
		else
			total = start + n;

		for (i = 0; i < n; i++)
		{
			JsonNode *node = json_array_get_element(metadata, i);
			LaunchScanResult *result;

			if (!JSON_NODE_HOLDS_OBJECT(node))
				continue;
			result = result_from_item(server, json_node_get_object(node));
			if (result == NULL)
				continue;
			if (g_hash_table_contains(seen, result->provider_ref))
			{
				launch_scan_result_free(result);
				continue;
			}
			g_hash_table_add(seen, g_strdup(result->provider_ref));
			/* the section it came from */
			launch_scan_result_set_field(result, "media_library", library->id);
			launch_scan_result_set_field(result, "media_library_name", library->name);
			g_ptr_array_add(results, result);
		}
		if (n == 0 || (gint64)n < PLEX_PAGE)
			break;
	}
	return TRUE;
}

static GPtrArray *
plex_scan(
	LaunchMediaBackend  *backend,
	LaunchMediaServer   *server,
	const gchar         *token,
	gint64               since,
	GCancellable        *cancellable,
	GError             **error
){
	g_autoptr(SoupSession) session = launch_media_http_session(server);
	g_autoptr(GPtrArray) libraries = NULL;
	g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	g_autoptr(GPtrArray) results = g_ptr_array_new_with_free_func((GDestroyNotify)launch_scan_result_free);
	g_autofree gchar *changed = NULL;
	g_autofree gchar *viewed = NULL;
	guint i;

	(void)backend;
	libraries = plex_libraries(session, server, token, cancellable, error);
	if (libraries == NULL)
		return NULL;
	/* a change after @since: "updatedAt>>=" (metadata) or
	 * "lastViewedAt>>=" (watched) -- ">>" is Plex's "after" */
	if (since > 0)
	{
		changed = g_strdup_printf("updatedAt%%3E%%3E=%" G_GINT64_FORMAT, since);
		viewed = g_strdup_printf("lastViewedAt%%3E%%3E=%" G_GINT64_FORMAT, since);
	}
	for (i = 0; i < libraries->len; i++)
	{
		const LaunchMediaLibrary *library = g_ptr_array_index(libraries, i);

		if (!scan_section(session, server, token, library, changed, seen, results, cancellable, error))
			return NULL;
		if (since > 0 && !scan_section(session, server, token, library, viewed, seen, results, cancellable, error))
			return NULL;
	}
	return g_steal_pointer(&results);
}

static GPtrArray *
plex_list_children(
	LaunchMediaBackend  *backend,
	LaunchMediaServer   *server,
	const gchar         *token,
	const gchar         *ref,
	GCancellable        *cancellable,
	GError             **error
){
	g_autoptr(SoupSession) session = launch_media_http_session(server);
	g_autoptr(JsonNode) answer = NULL;
	g_autofree gchar *escaped = g_uri_escape_string(ref, NULL, FALSE);
	g_autofree gchar *path = g_strdup_printf("/library/metadata/%s/children", escaped);
	GPtrArray *out;

	(void)backend;
	answer = plex_get(session, server, token, path, cancellable, error);
	if (answer == NULL)
		return NULL;
	out = g_ptr_array_new_with_free_func((GDestroyNotify)launch_media_entry_free);
	add_entries(server, array_member(container_of(answer), "Metadata"), out, NULL);
	return out;
}

static GPtrArray *
plex_list_continue(
	LaunchMediaBackend  *backend,
	LaunchMediaServer   *server,
	const gchar         *token,
	GCancellable        *cancellable,
	GError             **error
){
	g_autoptr(SoupSession) session = launch_media_http_session(server);
	g_autoptr(JsonNode) answer = NULL;
	g_autoptr(GError) local = NULL;
	g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	g_autofree gchar *path = g_strdup_printf("/hubs/continueWatching?count=%d", PLEX_CONTINUE);
	JsonObject *container;
	JsonArray *hubs;
	GPtrArray *out;
	guint i;

	(void)backend;
	answer = plex_get(session, server, token, path, cancellable, &local);
	/* older servers: the On Deck list instead */
	if (answer == NULL && g_error_matches(local, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND))
	{
		g_clear_error(&local);
		answer = plex_get(session, server, token, "/library/onDeck", cancellable, &local);
	}
	if (answer == NULL)
	{
		g_propagate_error(error, g_steal_pointer(&local));
		return NULL;
	}
	out = g_ptr_array_new_with_free_func((GDestroyNotify)launch_media_entry_free);
	container = container_of(answer);
	/* items straight in the container, or in its hubs */
	add_entries(server, array_member(container, "Metadata"), out, seen);
	hubs = array_member(container, "Hub");
	for (i = 0; hubs != NULL && i < json_array_get_length(hubs); i++)
		add_entries(server, array_member(json_array_get_object_element(hubs, i), "Metadata"), out, seen);
	return out;
}

static LaunchMediaEntry *
plex_next_up(
	LaunchMediaBackend  *backend,
	LaunchMediaServer   *server,
	const gchar         *token,
	const gchar         *show_ref,
	GCancellable        *cancellable,
	GError             **error
){
	g_autoptr(SoupSession) session = launch_media_http_session(server);
	g_autoptr(JsonNode) answer = NULL;
	g_autoptr(GPtrArray) episodes = NULL;
	g_autofree gchar *escaped = g_uri_escape_string(show_ref, NULL, FALSE);
	g_autofree gchar *path = g_strdup_printf("/library/metadata/%s/allLeaves", escaped);
	LaunchMediaEntry *after_watched;
	guint i;

	(void)backend;
	/* every episode in order: the one in progress, else the first unwatched
	 * after the last watched, else the first unwatched */
	answer = plex_get(session, server, token, path, cancellable, error);
	if (answer == NULL)
		return NULL;
	episodes = g_ptr_array_new_with_free_func((GDestroyNotify)launch_media_entry_free);
	add_entries(server, array_member(container_of(answer), "Metadata"), episodes, NULL);
	after_watched = NULL;
	for (i = 0; i < episodes->len; i++)
	{
		LaunchMediaEntry *episode = g_ptr_array_index(episodes, i);

		if (!episode->played && episode->position > 0)
			return launch_media_entry_copy(episode);
		if (episode->played)
			after_watched = NULL;
		else if (after_watched == NULL)
			after_watched = episode;
	}
	if (after_watched != NULL)
		return launch_media_entry_copy(after_watched);
	g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no next episode");
	return NULL;
}

/* -- playback ------------------------------------------------------------------- */

static LaunchMediaStream *
plex_get_stream(
	LaunchMediaBackend  *backend,
	LaunchMediaServer   *server,
	const gchar         *token,
	LaunchMediaEntry    *entry,
	GCancellable        *cancellable,
	GError             **error
){
	g_autoptr(SoupSession) session = launch_media_http_session(server);
	g_autoptr(JsonNode) answer = NULL;
	g_autoptr(LaunchMediaEntry) fresh = NULL;
	g_autofree gchar *escaped = g_uri_escape_string(entry->ref, NULL, FALSE);
	g_autofree gchar *path = g_strdup_printf("/library/metadata/%s", escaped);
	g_autofree gchar *token_escaped = NULL;
	JsonArray *metadata;
	JsonArray *media;
	JsonArray *parts;
	JsonObject *item;
	JsonObject *part;
	LaunchMediaStream *stream;

	(void)backend;
	answer = plex_get(session, server, token, path, cancellable, error);
	if (answer == NULL)
		return NULL;
	metadata = array_member(container_of(answer), "Metadata");
	item = metadata != NULL && json_array_get_length(metadata) > 0 ? json_array_get_object_element(metadata, 0) : NULL;
	fresh = item != NULL ? entry_from_item(server, item) : NULL;
	if (fresh == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "%s has no item %s", server->url, entry->ref);
		return NULL;
	}
	/* the file: the first part of the first version */
	media = array_member(item, "Media");
	parts = media != NULL && json_array_get_length(media) > 0
	        ? array_member(json_array_get_object_element(media, 0), "Part") : NULL;
	part = parts != NULL && json_array_get_length(parts) > 0 ? json_array_get_object_element(parts, 0) : NULL;
	if (part == NULL || launch_media_json_string(part, "key") == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "%s is not something to play", fresh->title);
		return NULL;
	}

	stream = g_new0(LaunchMediaStream, 1);
	stream->ref = g_strdup(entry->ref);
	stream->title = launch_media_entry_get_label(fresh);
	stream->duration = fresh->duration;
	stream->start = fresh->played ? 0 : fresh->position;
	stream->session_id = launch_media_random_hex(24);
	stream->media_source = launch_media_json_int(part, "id") > 0
	                       ? g_strdup_printf("%" G_GINT64_FORMAT, launch_media_json_int(part, "id")) : NULL;
	stream->audio = fresh->kind == LAUNCH_MEDIA_ENTRY_TRACK;
	stream->url = launch_media_server_build_url(server, launch_media_json_string(part, "key"));
	stream->headers = client_headers(server, token);
	token_escaped = g_uri_escape_string(token != NULL ? token : "", NULL, FALSE);
	stream->token_url = g_strdup_printf("%s%sX-Plex-Token=%s", stream->url, strchr(stream->url, '?') != NULL ? "&" : "?",
	                                    token_escaped);
	return stream;
}

static gboolean
plex_report(
	LaunchMediaBackend  *backend,
	LaunchMediaServer   *server,
	const gchar         *token,
	LaunchMediaStream   *stream,
	LaunchMediaReport    report,
	gint64               position,
	gboolean             paused,
	GCancellable        *cancellable,
	GError             **error
){
	g_autoptr(SoupSession) session = launch_media_http_session(server);
	g_autofree gchar *escaped = g_uri_escape_string(stream->ref, NULL, FALSE);
	g_autofree gchar *path = NULL;
	g_autofree gchar *url = NULL;
	g_autofree gchar *session_header = NULL;
	const gchar *state;
	const gchar *extra[2];

	(void)backend;
	if (report == LAUNCH_MEDIA_REPORT_STOPPED)
		state = "stopped";
	else
		state = paused ? "paused" : "playing";
	path = g_strdup_printf("/:/timeline?ratingKey=%s&key=%%2Flibrary%%2Fmetadata%%2F%s&state=%s"
	                       "&time=%" G_GINT64_FORMAT "&duration=%" G_GINT64_FORMAT, escaped, escaped, state,
	                       MAX(position, 0), MAX(stream->duration, 0));
	url = launch_media_server_build_url(server, path);
	session_header = g_strdup_printf("X-Plex-Session-Identifier: %s",
	                                 stream->session_id != NULL ? stream->session_id : "");
	extra[0] = session_header;
	extra[1] = NULL;
	return plex_call(session, server, token, "POST", url, extra, NULL, NULL, cancellable, error);
}

static gboolean
plex_set_played(
	LaunchMediaBackend  *backend,
	LaunchMediaServer   *server,
	const gchar         *token,
	const gchar         *ref,
	gboolean             played,
	GCancellable        *cancellable,
	GError             **error
){
	g_autoptr(SoupSession) session = launch_media_http_session(server);
	g_autofree gchar *escaped = g_uri_escape_string(ref, NULL, FALSE);
	g_autofree gchar *path = NULL;
	g_autofree gchar *url = NULL;

	(void)backend;
	path = g_strdup_printf("/:/%s?identifier=" PLEX_LIBRARY_ID "&key=%s", played ? "scrobble" : "unscrobble", escaped);
	url = launch_media_server_build_url(server, path);
	return plex_call(session, server, token, "PUT", url, NULL, NULL, NULL, cancellable, error);
}

static gchar **
plex_get_image_headers(
	LaunchMediaBackend *backend,
	LaunchMediaServer  *server,
	const gchar        *token
){
	(void)backend;
	return client_headers(server, token);
}

/* -- identity ------------------------------------------------------------------- */

static const gchar *
plex_get_id(
	LaunchMediaBackend *backend
){
	(void)backend;
	return "plex";
}

static const gchar *
plex_get_name(
	LaunchMediaBackend *backend
){
	(void)backend;
	return "Plex";
}

static LaunchMediaCapabilities
plex_get_capabilities(
	LaunchMediaBackend *backend
){
	(void)backend;
	return LAUNCH_MEDIA_CAN_VIDEO | LAUNCH_MEDIA_CAN_MUSIC | LAUNCH_MEDIA_CAN_CONTINUE | LAUNCH_MEDIA_CAN_TOKEN |
	       LAUNCH_MEDIA_CAN_PIN | LAUNCH_MEDIA_CAN_DISCOVER;
}

static void
launch_media_plex_backend_init(
	LaunchMediaBackendInterface *iface
){
	iface->get_id = plex_get_id;
	iface->get_name = plex_get_name;
	iface->get_capabilities = plex_get_capabilities;
	iface->login_begin = plex_login_begin;
	iface->login_finish = plex_login_finish;
	iface->discover = plex_discover;
	iface->get_info = plex_get_info;
	iface->scan = plex_scan;
	iface->list_children = plex_list_children;
	iface->list_continue = plex_list_continue;
	iface->next_up = plex_next_up;
	iface->get_stream = plex_get_stream;
	iface->report = plex_report;
	iface->set_played = plex_set_played;
	iface->get_image_headers = plex_get_image_headers;
	iface->list_libraries = plex_list_libraries;
}

static void
launch_media_plex_class_init(
	LaunchMediaPlexClass *klass
){
	(void)klass;
}

static void
launch_media_plex_init(
	LaunchMediaPlex *self
){
	(void)self;
}

/* the built-in Plex backend */
LaunchMediaBackend *
launch_media_plex_new(
	void
){
	return LAUNCH_MEDIA_BACKEND(g_object_new(LAUNCH_TYPE_MEDIA_PLEX, NULL));
}
