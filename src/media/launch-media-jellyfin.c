/* launch-media-jellyfin.c - the "jellyfin" media-server backend
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Jellyfin 10.8 and newer, including 12.x.  Every request carries the
 * `Authorization: MediaBrowser Client=..., DeviceId=..., Token=...` header
 * (12.0 turned off the older `X-Emby-Token` header and `api_key` query by
 * default).  Sign-in is a password (/Users/AuthenticateByName), an API key
 * an administrator made, or Quick Connect (a code approved in another
 * signed-in client).  Listing is /Items with user data; seasons, episodes
 * and tracks are the children of their parent (/Items?parentId=); resume
 * and next-up are /UserItems/Resume and /Shows/NextUp; playback is
 * reported to /Sessions/Playing{,/Progress,/Stopped} in ticks (100 ns).
 * Images need no token.  Endpoints: docs/providers/jellyfin.org.
 */

#include <string.h>
#include "media/launch-media-private.h"

#define JF_PAGE              (200)
#define JF_TICKS_PER_MS      (10000)
#define JF_CONTINUE_LIMIT    (24)
#define JF_LIST_FIELDS       "Overview,Genres,DateLastSaved,ProductionYear,CommunityRating,ProviderIds,AlbumArtist"
#define JF_ENTRY_FIELDS      "Overview,ProductionYear,DateLastSaved"
#define JF_QUICK_CONNECT_TTL (600)

struct _LaunchMediaJellyfin
{
	GObject parent_instance;
};

#define LAUNCH_TYPE_MEDIA_JELLYFIN (launch_media_jellyfin_get_type ())
G_DECLARE_FINAL_TYPE(LaunchMediaJellyfin, launch_media_jellyfin, LAUNCH, MEDIA_JELLYFIN, GObject)

static void launch_media_jellyfin_backend_init(LaunchMediaBackendInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(LaunchMediaJellyfin, launch_media_jellyfin, G_TYPE_OBJECT,
                              G_IMPLEMENT_INTERFACE(LAUNCH_TYPE_MEDIA_BACKEND, launch_media_jellyfin_backend_init))

/* -- requests ------------------------------------------------------------------ */

/* one value of the MediaBrowser header: quoted and percent-escaped */
static void
append_field(
	GString     *header,
	const gchar *name,
	const gchar *value
){
	g_autofree gchar *escaped = g_uri_escape_string(value != NULL ? value : "", NULL, FALSE);

	g_string_append_printf(header, "%s%s=\"%s\"", header->len > strlen("Authorization: MediaBrowser ") ? ", " : "",
	                       name, escaped);
}

/* the Authorization header: who we are, and the token when signed in */
static gchar *
auth_header(
	const LaunchMediaServer *server,
	const gchar             *token
){
	GString *header = g_string_new("Authorization: MediaBrowser ");

	append_field(header, "Client", LAUNCH_MEDIA_CLIENT);
	append_field(header, "Device", g_get_host_name());
	append_field(header, "DeviceId", server->device_id != NULL && *server->device_id != '\0' ? server->device_id
	                                                                                           : "librelaunch");
	append_field(header, "Version", launch_get_version_string());
	if (token != NULL && *token != '\0')
		append_field(header, "Token", token);
	return g_string_free(header, FALSE);
}

/* sends one request to the server; @json may be NULL when no body is wanted */
static gboolean
jf_call(
	SoupSession              *session,
	const LaunchMediaServer  *server,
	const gchar              *token,
	const gchar              *method,
	const gchar              *path,
	const gchar              *body,
	JsonNode                **json,
	GCancellable             *cancellable,
	GError                  **error
){
	g_autofree gchar *url = launch_media_server_build_url(server, path);
	g_autofree gchar *auth = auth_header(server, token);
	const gchar *headers[2];

	headers[0] = auth;
	headers[1] = NULL;
	return launch_media_http_call(session, method, url, headers, body, json, NULL, cancellable, error);
}

/* a GET whose answer must be a JSON object */
static JsonNode *
jf_get(
	SoupSession              *session,
	const LaunchMediaServer  *server,
	const gchar              *token,
	const gchar              *path,
	GCancellable             *cancellable,
	GError                  **error
){
	JsonNode *json = NULL;

	if (!jf_call(session, server, token, "GET", path, NULL, &json, cancellable, error))
		return NULL;
	if (json == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NETWORK, "%s%s: empty answer", server->url, path);
		return NULL;
	}
	return json;
}

/* "&userId=ID" when the server has a user, else "" */
static gchar *
user_param(
	const LaunchMediaServer *server
){
	g_autofree gchar *escaped = NULL;

	if (server->user_id == NULL || *server->user_id == '\0')
		return g_strdup("");
	escaped = g_uri_escape_string(server->user_id, NULL, FALSE);
	return g_strdup_printf("&userId=%s", escaped);
}

/* the "Items" array of a query result, or the value itself when it is an array */
static JsonArray *
items_of(
	JsonNode *json
){
	if (json == NULL)
		return NULL;
	if (JSON_NODE_HOLDS_ARRAY(json))
		return json_node_get_array(json);
	if (JSON_NODE_HOLDS_OBJECT(json))
	{
		JsonObject *object = json_node_get_object(json);

		if (json_object_has_member(object, "Items") &&
		    JSON_NODE_HOLDS_ARRAY(json_object_get_member(object, "Items")))
			return json_object_get_array_member(object, "Items");
	}
	return NULL;
}

/* -- items ---------------------------------------------------------------------- */

/* an image URL of an item, or NULL when the item has none of that type */
static gchar *
image_url(
	const LaunchMediaServer *server,
	JsonObject              *item,
	const gchar             *type,
	const gchar             *size
){
	const gchar *id = launch_media_json_string(item, "Id");
	const gchar *tag = NULL;
	g_autofree gchar *path = NULL;

	if (id == NULL)
		return NULL;
	if (g_strcmp0(type, "Backdrop") == 0)
	{
		if (json_object_has_member(item, "BackdropImageTags") &&
		    JSON_NODE_HOLDS_ARRAY(json_object_get_member(item, "BackdropImageTags")))
		{
			JsonArray *tags = json_object_get_array_member(item, "BackdropImageTags");

			if (json_array_get_length(tags) > 0)
				tag = json_array_get_string_element(tags, 0);
		}
		if (tag == NULL)
			return NULL;
		path = g_strdup_printf("/Items/%s/Images/Backdrop/0?tag=%s&%s", id, tag, size);
		return launch_media_server_build_url(server, path);
	}
	if (json_object_has_member(item, "ImageTags") && JSON_NODE_HOLDS_OBJECT(json_object_get_member(item, "ImageTags")))
		tag = launch_media_json_string(json_object_get_object_member(item, "ImageTags"), type);
	if (tag == NULL)
		return NULL;
	path = g_strdup_printf("/Items/%s/Images/%s?tag=%s&%s", id, type, tag, size);
	return launch_media_server_build_url(server, path);
}

/* the UserData object of an item, if any */
static JsonObject *
user_data(
	JsonObject *item
){
	if (json_object_has_member(item, "UserData") && JSON_NODE_HOLDS_OBJECT(json_object_get_member(item, "UserData")))
		return json_object_get_object_member(item, "UserData");
	return NULL;
}

/* a library kind for a Jellyfin type, or -1 for types not imported */
static gint
item_kind(
	const gchar *type
){
	if (g_strcmp0(type, "Movie") == 0)
		return LAUNCH_ITEM_KIND_MOVIE;
	if (g_strcmp0(type, "Series") == 0)
		return LAUNCH_ITEM_KIND_SHOW;
	if (g_strcmp0(type, "MusicAlbum") == 0)
		return LAUNCH_ITEM_KIND_ALBUM;
	return -1;
}

/* the media fields of an item (position, duration, watched state) */
static void
set_media_fields(
	LaunchScanResult *result,
	JsonObject       *item
){
	JsonObject *data = user_data(item);
	gint64 runtime = launch_media_json_int(item, "RunTimeTicks") / JF_TICKS_PER_MS;
	g_autofree gchar *duration = g_strdup_printf("%" G_GINT64_FORMAT, runtime);
	g_autofree gchar *minutes = runtime > 0 ? g_strdup_printf("%" G_GINT64_FORMAT, runtime / 60000) : NULL;
	g_autofree gchar *position = NULL;
	g_autofree gchar *count = NULL;
	g_autofree gchar *last = NULL;
	g_autofree gchar *unplayed = NULL;

	launch_scan_result_set_field(result, "media_duration", duration);
	launch_scan_result_set_field(result, "runtime", minutes);
	position = g_strdup_printf("%" G_GINT64_FORMAT,
	                           launch_media_json_bool(data, "Played") ? 0
	                           : launch_media_json_int(data, "PlaybackPositionTicks") / JF_TICKS_PER_MS);
	launch_scan_result_set_field(result, "media_position", position);
	launch_scan_result_set_field(result, "media_played", launch_media_json_bool(data, "Played") ? "true" : "false");
	count = g_strdup_printf("%" G_GINT64_FORMAT, launch_media_json_int(data, "PlayCount"));
	launch_scan_result_set_field(result, "media_play_count", count);
	if (launch_media_parse_date(launch_media_json_string(data, "LastPlayedDate")) > 0)
	{
		last = g_strdup_printf("%" G_GINT64_FORMAT, launch_media_parse_date(launch_media_json_string(data,
		                                                                                         "LastPlayedDate")));
		launch_scan_result_set_field(result, "media_last_played", last);
	}
	if (json_object_has_member(data != NULL ? data : item, "UnplayedItemCount") && data != NULL)
	{
		unplayed = g_strdup_printf("%" G_GINT64_FORMAT, launch_media_json_int(data, "UnplayedItemCount"));
		launch_scan_result_set_field(result, "media_unplayed", unplayed);
	}
}

/* one library item as a scan result, or NULL for types not imported */
static LaunchScanResult *
result_from_item(
	const LaunchMediaServer *server,
	JsonObject              *item
){
	const gchar *id = launch_media_json_string(item, "Id");
	const gchar *name = launch_media_json_string(item, "Name");
	gint kind = item_kind(launch_media_json_string(item, "Type"));
	LaunchScanResult *result;
	gint64 year;
	gdouble rating;

	if (id == NULL || name == NULL || kind < 0)
		return NULL;
	result = launch_scan_result_new(id, name, (LaunchItemKind)kind);
	result->description = g_strdup(launch_media_json_string(item, "Overview"));
	result->cover = image_url(server, item, "Primary", "maxHeight=900&quality=90");
	result->hero = image_url(server, item, "Backdrop", "maxWidth=1920&quality=85");
	result->logo = image_url(server, item, "Logo", "maxWidth=800");

	year = launch_media_json_int(item, "ProductionYear");
	if (year > 0)
	{
		g_autofree gchar *text = g_strdup_printf("%" G_GINT64_FORMAT, year);

		launch_scan_result_set_field(result, "year", text);
	}
	if (json_object_has_member(item, "Genres") && JSON_NODE_HOLDS_ARRAY(json_object_get_member(item, "Genres")))
	{
		JsonArray *genres = json_object_get_array_member(item, "Genres");
		g_autoptr(GString) joined = g_string_new(NULL);
		guint i;

		for (i = 0; i < json_array_get_length(genres); i++)
			g_string_append_printf(joined, "%s%s", i > 0 ? ", " : "", json_array_get_string_element(genres, i));
		launch_scan_result_set_field(result, "genres", joined->str);
	}
	rating = 0.0;
	if (json_object_has_member(item, "CommunityRating") &&
	    JSON_NODE_HOLDS_VALUE(json_object_get_member(item, "CommunityRating")))
		rating = json_node_get_double(json_object_get_member(item, "CommunityRating"));
	if (rating > 0.0)
	{
		gchar text[G_ASCII_DTOSTR_BUF_SIZE];

		g_ascii_formatd(text, sizeof(text), "%.1f", rating);
		launch_scan_result_set_field(result, "community_rating", text);
	}
	launch_scan_result_set_field(result, "artist", launch_media_json_string(item, "AlbumArtist"));
	set_media_fields(result, item);
	return result;
}

/* an entry kind for a Jellyfin type */
static LaunchMediaEntryKind
entry_kind(
	const gchar *type
){
	if (g_strcmp0(type, "Movie") == 0)
		return LAUNCH_MEDIA_ENTRY_MOVIE;
	if (g_strcmp0(type, "Series") == 0)
		return LAUNCH_MEDIA_ENTRY_SHOW;
	if (g_strcmp0(type, "Season") == 0)
		return LAUNCH_MEDIA_ENTRY_SEASON;
	if (g_strcmp0(type, "Episode") == 0)
		return LAUNCH_MEDIA_ENTRY_EPISODE;
	if (g_strcmp0(type, "MusicAlbum") == 0)
		return LAUNCH_MEDIA_ENTRY_ALBUM;
	if (g_strcmp0(type, "Audio") == 0)
		return LAUNCH_MEDIA_ENTRY_TRACK;
	return LAUNCH_MEDIA_ENTRY_OTHER;
}

/* any item as an entry */
static LaunchMediaEntry *
entry_from_item(
	const LaunchMediaServer *server,
	JsonObject              *item
){
	const gchar *id = launch_media_json_string(item, "Id");
	JsonObject *data = user_data(item);
	LaunchMediaEntry *entry;

	if (id == NULL)
		return NULL;
	entry = launch_media_entry_new(id, entry_kind(launch_media_json_string(item, "Type")),
	                               launch_media_json_string(item, "Name"));
	entry->index = (gint)launch_media_json_int(item, "IndexNumber");
	entry->year = (gint)launch_media_json_int(item, "ProductionYear");
	entry->duration = launch_media_json_int(item, "RunTimeTicks") / JF_TICKS_PER_MS;
	entry->played = launch_media_json_bool(data, "Played");
	entry->position = entry->played ? 0 : launch_media_json_int(data, "PlaybackPositionTicks") / JF_TICKS_PER_MS;
	entry->play_count = (gint)launch_media_json_int(data, "PlayCount");
	entry->last_played = launch_media_parse_date(launch_media_json_string(data, "LastPlayedDate"));
	entry->unplayed = (gint)launch_media_json_int(data, "UnplayedItemCount");
	entry->image = image_url(server, item, "Primary", "maxWidth=480&quality=85");
	switch (entry->kind)
	{
	case LAUNCH_MEDIA_ENTRY_EPISODE:
		entry->parent_index = (gint)launch_media_json_int(item, "ParentIndexNumber");
		entry->series_title = g_strdup(launch_media_json_string(item, "SeriesName"));
		entry->series_ref = g_strdup(launch_media_json_string(item, "SeriesId"));
		entry->parent_ref = g_strdup(launch_media_json_string(item, "SeasonId"));
		/* an episode without its own still shows the series' */
		if (entry->image == NULL && entry->series_ref != NULL)
		{
			g_autofree gchar *path = g_strdup_printf("/Items/%s/Images/Primary?maxWidth=480", entry->series_ref);

			entry->image = launch_media_server_build_url(server, path);
		}
		break;
	case LAUNCH_MEDIA_ENTRY_SEASON:
		entry->series_title = g_strdup(launch_media_json_string(item, "SeriesName"));
		entry->series_ref = g_strdup(launch_media_json_string(item, "SeriesId"));
		break;
	case LAUNCH_MEDIA_ENTRY_TRACK:
		entry->parent_index = (gint)launch_media_json_int(item, "ParentIndexNumber");
		entry->series_title = g_strdup(launch_media_json_string(item, "Album"));
		entry->series_ref = g_strdup(launch_media_json_string(item, "AlbumId"));
		entry->parent_ref = g_strdup(entry->series_ref);
		break;
	default:
		break;
	}
	return entry;
}

/* entries of a query answer, in its order */
static GPtrArray *
entries_of(
	const LaunchMediaServer *server,
	JsonNode                *json
){
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)launch_media_entry_free);
	JsonArray *items = items_of(json);
	guint i;

	for (i = 0; items != NULL && i < json_array_get_length(items); i++)
	{
		JsonNode *node = json_array_get_element(items, i);
		LaunchMediaEntry *entry;

		if (!JSON_NODE_HOLDS_OBJECT(node))
			continue;
		entry = entry_from_item(server, json_node_get_object(node));
		if (entry != NULL)
			g_ptr_array_add(out, entry);
	}
	return out;
}

/* -- sign-in -------------------------------------------------------------------- */

/* takes the user and server ids from an AuthenticationResult */
static LaunchMediaLoginStatus
take_authentication(
	LaunchMediaServer  *server,
	JsonNode           *json,
	gchar             **token,
	GError            **error
){
	JsonObject *object;
	JsonObject *user;
	const gchar *access;

	object = json != NULL && JSON_NODE_HOLDS_OBJECT(json) ? json_node_get_object(json) : NULL;
	access = launch_media_json_string(object, "AccessToken");
	if (access == NULL || *access == '\0')
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_AUTH, "%s answered the sign-in without a token", server->url);
		return LAUNCH_MEDIA_LOGIN_FAILED;
	}
	user = object != NULL && json_object_has_member(object, "User") &&
	       JSON_NODE_HOLDS_OBJECT(json_object_get_member(object, "User"))
	       ? json_object_get_object_member(object, "User") : NULL;
	if (user != NULL)
	{
		g_free(server->user_id);
		server->user_id = g_strdup(launch_media_json_string(user, "Id"));
		g_free(server->user_name);
		server->user_name = g_strdup(launch_media_json_string(user, "Name"));
	}
	if (launch_media_json_string(object, "ServerId") != NULL)
	{
		g_free(server->machine_id);
		server->machine_id = g_strdup(launch_media_json_string(object, "ServerId"));
	}
	*token = g_strdup(access);
	return LAUNCH_MEDIA_LOGIN_DONE;
}

/* names an unnamed server after itself (/System/Info/Public needs no token) */
static void
fill_name(
	SoupSession       *session,
	LaunchMediaServer *server,
	GCancellable      *cancellable
){
	g_autoptr(JsonNode) info = NULL;
	const gchar *name;

	if (server->name != NULL && *server->name != '\0')
		return;
	info = jf_get(session, server, NULL, "/System/Info/Public", cancellable, NULL);
	name = info != NULL && JSON_NODE_HOLDS_OBJECT(info) ? launch_media_json_string(json_node_get_object(info),
	                                                                              "ServerName") : NULL;
	g_free(server->name);
	server->name = g_strdup(name != NULL ? name : "Jellyfin");
	if (server->machine_id == NULL || *server->machine_id == '\0')
	{
		g_free(server->machine_id);
		server->machine_id = info != NULL && JSON_NODE_HOLDS_OBJECT(info)
		                     ? g_strdup(launch_media_json_string(json_node_get_object(info), "Id")) : NULL;
	}
}

static gboolean
jellyfin_login_begin(
	LaunchMediaBackend  *backend,
	LaunchMediaServer   *server,
	LaunchMediaLogin    *login,
	GCancellable        *cancellable,
	GError             **error
){
	g_autoptr(SoupSession) session = NULL;
	g_autoptr(JsonNode) enabled = NULL;
	g_autoptr(JsonNode) started = NULL;
	JsonObject *object;

	(void)backend;
	if (login->method != LAUNCH_MEDIA_LOGIN_QUICK_CONNECT)
		return TRUE;

	session = launch_media_http_session(server);
	enabled = jf_get(session, server, NULL, "/QuickConnect/Enabled", cancellable, error);
	if (enabled == NULL)
		return FALSE;
	if (!JSON_NODE_HOLDS_VALUE(enabled) || !json_node_get_boolean(enabled))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_SUPPORTED,
		            "Quick Connect is turned off on %s (Dashboard, General, Quick Connect)", server->url);
		return FALSE;
	}
	/* 12.0 removed the GET form: POST only */
	if (!jf_call(session, server, NULL, "POST", "/QuickConnect/Initiate", NULL, &started, cancellable, error))
		return FALSE;
	object = started != NULL && JSON_NODE_HOLDS_OBJECT(started) ? json_node_get_object(started) : NULL;
	if (launch_media_json_string(object, "Code") == NULL || launch_media_json_string(object, "Secret") == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NETWORK, "%s did not start Quick Connect", server->url);
		return FALSE;
	}
	g_free(login->code);
	login->code = g_strdup(launch_media_json_string(object, "Code"));
	g_free(login->handle);
	login->handle = g_strdup(launch_media_json_string(object, "Secret"));
	g_free(login->link);
	login->link = g_strdup(server->url);
	login->interval = 2;
	login->expires = g_get_real_time() / G_USEC_PER_SEC + JF_QUICK_CONNECT_TTL;
	return TRUE;
}

/* the user an API key acts for: the one named, else the only one */
static gboolean
key_user(
	SoupSession        *session,
	LaunchMediaServer  *server,
	const gchar        *key,
	const gchar        *wanted,
	GCancellable       *cancellable,
	GError            **error
){
	g_autoptr(JsonNode) users = NULL;
	JsonArray *list;
	JsonObject *chosen;
	guint i;

	users = jf_get(session, server, key, "/Users", cancellable, error);
	if (users == NULL)
		return FALSE;
	list = items_of(users);
	chosen = NULL;
	for (i = 0; list != NULL && i < json_array_get_length(list); i++)
	{
		JsonObject *user = json_array_get_object_element(list, i);

		if (wanted != NULL && *wanted != '\0')
		{
			if (g_ascii_strcasecmp(launch_media_json_string(user, "Name"), wanted) == 0)
				chosen = user;
		}
		else if (list != NULL && json_array_get_length(list) == 1)
			chosen = user;
	}
	if (chosen == NULL)
	{
		if (wanted != NULL && *wanted != '\0')
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "%s has no user \"%s\"", server->url, wanted);
		else
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID,
			            "%s has several users: name the one the API key is for", server->url);
		return FALSE;
	}
	g_free(server->user_id);
	server->user_id = g_strdup(launch_media_json_string(chosen, "Id"));
	g_free(server->user_name);
	server->user_name = g_strdup(launch_media_json_string(chosen, "Name"));
	return TRUE;
}

static LaunchMediaLoginStatus
jellyfin_login_finish(
	LaunchMediaBackend  *backend,
	LaunchMediaServer   *server,
	LaunchMediaLogin    *login,
	gchar              **token,
	GCancellable        *cancellable,
	GError             **error
){
	g_autoptr(SoupSession) session = NULL;
	g_autoptr(JsonNode) answer = NULL;
	LaunchMediaLoginStatus status;

	(void)backend;
	session = launch_media_http_session(server);
	switch (login->method)
	{
	case LAUNCH_MEDIA_LOGIN_PASSWORD:
	{
		g_autoptr(JsonBuilder) builder = json_builder_new();
		g_autoptr(JsonNode) root = NULL;
		g_autofree gchar *body = NULL;

		json_builder_begin_object(builder);
		json_builder_set_member_name(builder, "Username");
		json_builder_add_string_value(builder, login->user != NULL ? login->user : "");
		json_builder_set_member_name(builder, "Pw");
		json_builder_add_string_value(builder, login->secret != NULL ? login->secret : "");
		json_builder_end_object(builder);
		root = json_builder_get_root(builder);
		body = json_to_string(root, FALSE);
		if (!jf_call(session, server, NULL, "POST", "/Users/AuthenticateByName", body, &answer, cancellable, error))
			return LAUNCH_MEDIA_LOGIN_FAILED;
		status = take_authentication(server, answer, token, error);
		break;
	}
	case LAUNCH_MEDIA_LOGIN_TOKEN:
	{
		g_autoptr(JsonNode) me = NULL;
		g_autoptr(GError) local = NULL;

		if (login->secret == NULL || *login->secret == '\0')
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "no API key given");
			return LAUNCH_MEDIA_LOGIN_FAILED;
		}
		/* a user's own token knows its user; an API key acts for one */
		me = login->user == NULL ? jf_get(session, server, login->secret, "/Users/Me", cancellable, &local) : NULL;
		if (me != NULL && JSON_NODE_HOLDS_OBJECT(me))
		{
			g_free(server->user_id);
			server->user_id = g_strdup(launch_media_json_string(json_node_get_object(me), "Id"));
			g_free(server->user_name);
			server->user_name = g_strdup(launch_media_json_string(json_node_get_object(me), "Name"));
		}
		/* /Users/Me refuses an API key (servers answer 400 or 401): the
		 * user list says who it may act for; an unreachable server fails
		 * there too, with its own error */
		else if (!key_user(session, server, login->secret, login->user, cancellable, error))
			return LAUNCH_MEDIA_LOGIN_FAILED;
		*token = g_strdup(login->secret);
		status = LAUNCH_MEDIA_LOGIN_DONE;
		break;
	}
	case LAUNCH_MEDIA_LOGIN_QUICK_CONNECT:
	{
		g_autofree gchar *escaped = NULL;
		g_autofree gchar *path = NULL;
		g_autoptr(JsonNode) state = NULL;
		g_autoptr(JsonBuilder) builder = NULL;
		g_autoptr(JsonNode) root = NULL;
		g_autofree gchar *body = NULL;

		if (login->handle == NULL)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "Quick Connect was not started");
			return LAUNCH_MEDIA_LOGIN_FAILED;
		}
		escaped = g_uri_escape_string(login->handle, NULL, FALSE);
		path = g_strdup_printf("/QuickConnect/Connect?secret=%s", escaped);
		state = jf_get(session, server, NULL, path, cancellable, error);
		if (state == NULL)
			return LAUNCH_MEDIA_LOGIN_FAILED;
		if (!JSON_NODE_HOLDS_OBJECT(state) || !launch_media_json_bool(json_node_get_object(state), "Authenticated"))
		{
			if (login->expires > 0 && g_get_real_time() / G_USEC_PER_SEC > login->expires)
			{
				g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_AUTH, "the Quick Connect code %s expired", login->code);
				return LAUNCH_MEDIA_LOGIN_FAILED;
			}
			return LAUNCH_MEDIA_LOGIN_PENDING;
		}
		builder = json_builder_new();
		json_builder_begin_object(builder);
		json_builder_set_member_name(builder, "Secret");
		json_builder_add_string_value(builder, login->handle);
		json_builder_end_object(builder);
		root = json_builder_get_root(builder);
		body = json_to_string(root, FALSE);
		if (!jf_call(session, server, NULL, "POST", "/Users/AuthenticateWithQuickConnect", body, &answer, cancellable,
		             error))
			return LAUNCH_MEDIA_LOGIN_FAILED;
		status = take_authentication(server, answer, token, error);
		break;
	}
	default:
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_SUPPORTED,
		            "Jellyfin signs in with a password, an API key or Quick Connect");
		return LAUNCH_MEDIA_LOGIN_FAILED;
	}
	if (status == LAUNCH_MEDIA_LOGIN_DONE)
		fill_name(session, server, cancellable);
	return status;
}

static gchar *
jellyfin_get_info(
	LaunchMediaBackend  *backend,
	LaunchMediaServer   *server,
	const gchar         *token,
	GCancellable        *cancellable,
	GError             **error
){
	g_autoptr(SoupSession) session = launch_media_http_session(server);
	g_autoptr(JsonNode) info = NULL;
	JsonObject *object;

	(void)backend;
	/* /System/Info needs a token: it proves the token still works */
	info = jf_get(session, server, token, "/System/Info", cancellable, error);
	if (info == NULL)
		return NULL;
	object = JSON_NODE_HOLDS_OBJECT(info) ? json_node_get_object(info) : NULL;
	return g_strdup_printf("Jellyfin %s on %s%s%s",
	                       launch_media_json_string(object, "Version") != NULL ? launch_media_json_string(object, "Version")
	                                                                          : "?",
	                       launch_media_json_string(object, "ServerName") != NULL
	                       ? launch_media_json_string(object, "ServerName") : server->url,
	                       server->user_name != NULL && *server->user_name != '\0' ? ", signed in as " : "",
	                       server->user_name != NULL ? server->user_name : "");
}

/* -- library ---------------------------------------------------------------------- */

/* a view's CollectionType as a library kind; -1 for views that only
 * regroup items listed elsewhere (collections, playlists) or hold nothing
 * librelaunch imports (books, photos, live TV) */
static gint
library_kind(
	const gchar *collection_type
){
	if (collection_type == NULL || *collection_type == '\0' || g_strcmp0(collection_type, "mixed") == 0 ||
	    g_strcmp0(collection_type, "homevideos") == 0)
		return LAUNCH_MEDIA_LIBRARY_MIXED;
	if (g_strcmp0(collection_type, "movies") == 0)
		return LAUNCH_MEDIA_LIBRARY_MOVIES;
	if (g_strcmp0(collection_type, "tvshows") == 0)
		return LAUNCH_MEDIA_LIBRARY_SHOWS;
	if (g_strcmp0(collection_type, "music") == 0)
		return LAUNCH_MEDIA_LIBRARY_MUSIC;
	return -1;
}

/* the user's views (/UserViews) that hold items: the server's libraries */
static GPtrArray *
jf_libraries(
	SoupSession              *session,
	const LaunchMediaServer  *server,
	const gchar              *token,
	GCancellable             *cancellable,
	GError                  **error
){
	g_autoptr(JsonNode) answer = NULL;
	g_autofree gchar *path = NULL;
	GPtrArray *libraries;
	JsonArray *views;
	guint i;

	if (server->user_id != NULL && *server->user_id != '\0')
	{
		g_autofree gchar *escaped = g_uri_escape_string(server->user_id, NULL, FALSE);

		path = g_strdup_printf("/UserViews?userId=%s", escaped);
	}
	else
		path = g_strdup("/UserViews");
	answer = jf_get(session, server, token, path, cancellable, error);
	if (answer == NULL)
		return NULL;
	libraries = g_ptr_array_new_with_free_func((GDestroyNotify)launch_media_library_free);
	views = items_of(answer);
	for (i = 0; views != NULL && i < json_array_get_length(views); i++)
	{
		JsonNode *node = json_array_get_element(views, i);
		JsonObject *view;
		LaunchMediaLibrary *library;
		const gchar *id;
		gint kind;

		if (!JSON_NODE_HOLDS_OBJECT(node))
			continue;
		view = json_node_get_object(node);
		id = launch_media_json_string(view, "Id");
		kind = library_kind(launch_media_json_string(view, "CollectionType"));
		if (id == NULL || kind < 0)
			continue;
		library = launch_media_library_new(NULL, id, launch_media_json_string(view, "Name"),
		                                   (LaunchMediaLibraryKind)kind);
		library->position = (gint)libraries->len;
		g_ptr_array_add(libraries, library);
	}
	return libraries;
}

static GPtrArray *
jellyfin_list_libraries(
	LaunchMediaBackend  *backend,
	LaunchMediaServer   *server,
	const gchar         *token,
	GCancellable        *cancellable,
	GError             **error
){
	g_autoptr(SoupSession) session = launch_media_http_session(server);

	(void)backend;
	return jf_libraries(session, server, token, cancellable, error);
}

/* one listing pass of one library (or of everything when @library is
 * NULL): every item, or those changed after @since by @filter */
static gboolean
scan_pass(
	SoupSession               *session,
	const LaunchMediaServer   *server,
	const gchar               *token,
	const LaunchMediaLibrary  *library,
	const gchar               *filter,
	gint64                     since,
	GHashTable                *seen,
	GPtrArray                 *results,
	GCancellable              *cancellable,
	GError                   **error
){
	g_autofree gchar *user = user_param(server);
	g_autofree gchar *since_param = NULL;
	g_autofree gchar *parent_param = NULL;
	gint64 start;
	gint64 total;

	if (library != NULL)
	{
		g_autofree gchar *escaped = g_uri_escape_string(library->id, NULL, FALSE);

		parent_param = g_strdup_printf("&parentId=%s", escaped);
	}

	if (since > 0)
	{
		g_autoptr(GDateTime) date = g_date_time_new_from_unix_utc(since);
		g_autofree gchar *iso = g_date_time_format_iso8601(date);
		g_autofree gchar *escaped = g_uri_escape_string(iso, NULL, FALSE);

		since_param = g_strdup_printf("&%s=%s", filter, escaped);
	}

	/* page through, trusting TotalRecordCount and stopping on a short page */
	for (start = 0, total = -1; total < 0 || start < total; start += JF_PAGE)
	{
		g_autofree gchar *path = NULL;
		g_autoptr(JsonNode) page = NULL;
		JsonArray *items;
		guint i;
		guint n;

		path = g_strdup_printf("/Items?recursive=true&includeItemTypes=Movie,Series,MusicAlbum&fields=%s"
		                       "&enableUserData=true&enableTotalRecordCount=true&sortBy=SortName"
		                       "&startIndex=%" G_GINT64_FORMAT "&limit=%d%s%s%s", JF_LIST_FIELDS, start, JF_PAGE, user,
		                       since_param != NULL ? since_param : "", parent_param != NULL ? parent_param : "");
		page = jf_get(session, server, token, path, cancellable, error);
		if (page == NULL)
			return FALSE;
		items = items_of(page);
		n = items != NULL ? json_array_get_length(items) : 0;
		total = JSON_NODE_HOLDS_OBJECT(page) ? launch_media_json_int(json_node_get_object(page), "TotalRecordCount") : n;
		for (i = 0; i < n; i++)
		{
			JsonNode *node = json_array_get_element(items, i);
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
			/* the library it came from (the first, when two list it) */
			if (library != NULL)
			{
				launch_scan_result_set_field(result, "media_library", library->id);
				launch_scan_result_set_field(result, "media_library_name", library->name);
			}
			g_ptr_array_add(results, result);
		}
		if (n < JF_PAGE)
			break;
	}
	return TRUE;
}

static GPtrArray *
jellyfin_scan(
	LaunchMediaBackend  *backend,
	LaunchMediaServer   *server,
	const gchar         *token,
	gint64               since,
	GCancellable        *cancellable,
	GError             **error
){
	g_autoptr(SoupSession) session = launch_media_http_session(server);
	g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	g_autoptr(GPtrArray) results = g_ptr_array_new_with_free_func((GDestroyNotify)launch_scan_result_free);
	g_autoptr(GPtrArray) libraries = NULL;
	guint i;

	(void)backend;
	/* library by library, so each item knows where it came from; a
	 * server with no views (an old one, a user without libraries) is
	 * listed whole */
	libraries = jf_libraries(session, server, token, cancellable, error);
	if (libraries == NULL)
		return NULL;
	if (libraries->len == 0)
		g_ptr_array_add(libraries, NULL);
	for (i = 0; i < libraries->len; i++)
	{
		const LaunchMediaLibrary *library = g_ptr_array_index(libraries, i);

		/* metadata changes and watched-state changes are separate filters */
		if (!scan_pass(session, server, token, library, "minDateLastSaved", since, seen, results, cancellable, error))
			return NULL;
		if (since > 0 && !scan_pass(session, server, token, library, "minDateLastSavedForUser", since, seen, results,
		                            cancellable, error))
			return NULL;
	}
	return g_steal_pointer(&results);
}

static GPtrArray *
jellyfin_list_children(
	LaunchMediaBackend  *backend,
	LaunchMediaServer   *server,
	const gchar         *token,
	const gchar         *ref,
	GCancellable        *cancellable,
	GError             **error
){
	g_autoptr(SoupSession) session = launch_media_http_session(server);
	g_autoptr(JsonNode) answer = NULL;
	g_autofree gchar *user = user_param(server);
	g_autofree gchar *escaped = g_uri_escape_string(ref, NULL, FALSE);
	g_autofree gchar *path = NULL;

	(void)backend;
	/* a show's children are its seasons, a season's its episodes, an
	 * album's its tracks: one query for all three */
	path = g_strdup_printf("/Items?parentId=%s&fields=%s&enableUserData=true"
	                       "&sortBy=ParentIndexNumber,IndexNumber,SortName%s", escaped, JF_ENTRY_FIELDS, user);
	answer = jf_get(session, server, token, path, cancellable, error);
	if (answer == NULL)
		return NULL;
	return entries_of(server, answer);
}

static GPtrArray *
jellyfin_list_continue(
	LaunchMediaBackend  *backend,
	LaunchMediaServer   *server,
	const gchar         *token,
	GCancellable        *cancellable,
	GError             **error
){
	g_autoptr(SoupSession) session = launch_media_http_session(server);
	g_autoptr(JsonNode) resume = NULL;
	g_autoptr(JsonNode) next = NULL;
	g_autoptr(GPtrArray) out = NULL;
	g_autoptr(GPtrArray) more = NULL;
	g_autoptr(GHashTable) seen = g_hash_table_new(g_str_hash, g_str_equal);
	g_autofree gchar *user = user_param(server);
	g_autofree gchar *path = NULL;
	guint i;

	(void)backend;
	/* in progress first, then the next episode of shows being watched */
	path = g_strdup_printf("/UserItems/Resume?limit=%d&mediaTypes=Video&fields=%s&enableUserData=true%s",
	                       JF_CONTINUE_LIMIT, JF_ENTRY_FIELDS, user);
	resume = jf_get(session, server, token, path, cancellable, error);
	if (resume == NULL)
		return NULL;
	g_free(path);
	path = g_strdup_printf("/Shows/NextUp?limit=%d&fields=%s&enableUserData=true%s", JF_CONTINUE_LIMIT,
	                       JF_ENTRY_FIELDS, user);
	next = jf_get(session, server, token, path, cancellable, error);
	if (next == NULL)
		return NULL;

	out = entries_of(server, resume);
	for (i = 0; i < out->len; i++)
		g_hash_table_add(seen, ((LaunchMediaEntry *)g_ptr_array_index(out, i))->ref);
	more = entries_of(server, next);
	for (i = 0; i < more->len; i++)
	{
		LaunchMediaEntry *entry = g_ptr_array_index(more, i);

		if (!g_hash_table_contains(seen, entry->ref))
			g_ptr_array_add(out, launch_media_entry_copy(entry));
	}
	return g_steal_pointer(&out);
}

static LaunchMediaEntry *
jellyfin_next_up(
	LaunchMediaBackend  *backend,
	LaunchMediaServer   *server,
	const gchar         *token,
	const gchar         *show_ref,
	GCancellable        *cancellable,
	GError             **error
){
	g_autoptr(SoupSession) session = launch_media_http_session(server);
	g_autoptr(JsonNode) answer = NULL;
	g_autoptr(GPtrArray) entries = NULL;
	g_autofree gchar *user = user_param(server);
	g_autofree gchar *escaped = g_uri_escape_string(show_ref, NULL, FALSE);
	g_autofree gchar *path = NULL;

	(void)backend;
	path = g_strdup_printf("/Shows/NextUp?seriesId=%s&limit=1&fields=%s&enableUserData=true&enableResumable=true%s",
	                       escaped, JF_ENTRY_FIELDS, user);
	answer = jf_get(session, server, token, path, cancellable, error);
	if (answer == NULL)
		return NULL;
	entries = entries_of(server, answer);
	if (entries->len == 0)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no next episode");
		return NULL;
	}
	return launch_media_entry_copy(g_ptr_array_index(entries, 0));
}

/* -- playback ------------------------------------------------------------------- */

static LaunchMediaStream *
jellyfin_get_stream(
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
	g_autofree gchar *user = user_param(server);
	g_autofree gchar *escaped = g_uri_escape_string(entry->ref, NULL, FALSE);
	g_autofree gchar *path = NULL;
	g_autofree gchar *source_escaped = NULL;
	g_autofree gchar *token_escaped = NULL;
	JsonObject *object;
	const gchar *source;
	const gchar *media_type;
	LaunchMediaStream *stream;

	(void)backend;
	/* the item now: its resume point, length and file */
	path = g_strdup_printf("/Items/%s?fields=MediaSources%s", escaped, user);
	answer = jf_get(session, server, token, path, cancellable, error);
	if (answer == NULL)
		return NULL;
	object = JSON_NODE_HOLDS_OBJECT(answer) ? json_node_get_object(answer) : NULL;
	fresh = object != NULL ? entry_from_item(server, object) : NULL;
	if (fresh == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NETWORK, "%s answered no item %s", server->url, entry->ref);
		return NULL;
	}
	if (fresh->kind == LAUNCH_MEDIA_ENTRY_SHOW || fresh->kind == LAUNCH_MEDIA_ENTRY_SEASON ||
	    fresh->kind == LAUNCH_MEDIA_ENTRY_ALBUM)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "%s is not something to play", fresh->title);
		return NULL;
	}

	/* the first media source is the default version of the file */
	source = entry->ref;
	if (json_object_has_member(object, "MediaSources") &&
	    JSON_NODE_HOLDS_ARRAY(json_object_get_member(object, "MediaSources")) &&
	    json_array_get_length(json_object_get_array_member(object, "MediaSources")) > 0)
	{
		JsonObject *first = json_array_get_object_element(json_object_get_array_member(object, "MediaSources"), 0);

		if (launch_media_json_string(first, "Id") != NULL)
			source = launch_media_json_string(first, "Id");
	}
	media_type = launch_media_json_string(object, "MediaType");

	stream = g_new0(LaunchMediaStream, 1);
	stream->ref = g_strdup(entry->ref);
	stream->title = launch_media_entry_get_label(fresh);
	stream->duration = fresh->duration;
	stream->start = fresh->played ? 0 : fresh->position;
	stream->session_id = launch_media_random_hex(32);
	stream->media_source = g_strdup(source);
	stream->audio = g_strcmp0(media_type, "Audio") == 0 || fresh->kind == LAUNCH_MEDIA_ENTRY_TRACK;

	/* the original file, not transcoded; the token goes in a header */
	source_escaped = g_uri_escape_string(source, NULL, FALSE);
	g_free(path);
	if (stream->audio)
		path = g_strdup_printf("/Audio/%s/stream?static=true&mediaSourceId=%s&playSessionId=%s", escaped,
		                       source_escaped, stream->session_id);
	else
		path = g_strdup_printf("/Videos/%s/stream?static=true&mediaSourceId=%s&playSessionId=%s", escaped,
		                       source_escaped, stream->session_id);
	stream->url = launch_media_server_build_url(server, path);
	stream->headers = g_new0(gchar *, 2);
	stream->headers[0] = auth_header(server, token);
	token_escaped = g_uri_escape_string(token != NULL ? token : "", NULL, FALSE);
	stream->token_url = g_strdup_printf("%s&ApiKey=%s", stream->url, token_escaped);
	return stream;
}

static gboolean
jellyfin_report(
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
	g_autoptr(JsonBuilder) builder = json_builder_new();
	g_autoptr(JsonNode) root = NULL;
	g_autofree gchar *body = NULL;
	const gchar *path;

	(void)backend;
	json_builder_begin_object(builder);
	json_builder_set_member_name(builder, "ItemId");
	json_builder_add_string_value(builder, stream->ref);
	json_builder_set_member_name(builder, "MediaSourceId");
	json_builder_add_string_value(builder, stream->media_source != NULL ? stream->media_source : stream->ref);
	json_builder_set_member_name(builder, "PlaySessionId");
	json_builder_add_string_value(builder, stream->session_id != NULL ? stream->session_id : "");
	json_builder_set_member_name(builder, "PositionTicks");
	json_builder_add_int_value(builder, MAX(position, 0) * JF_TICKS_PER_MS);
	if (report != LAUNCH_MEDIA_REPORT_STOPPED)
	{
		json_builder_set_member_name(builder, "IsPaused");
		json_builder_add_boolean_value(builder, paused);
		json_builder_set_member_name(builder, "CanSeek");
		json_builder_add_boolean_value(builder, TRUE);
		json_builder_set_member_name(builder, "PlayMethod");
		json_builder_add_string_value(builder, "DirectPlay");
	}
	json_builder_end_object(builder);
	root = json_builder_get_root(builder);
	body = json_to_string(root, FALSE);

	switch (report)
	{
	case LAUNCH_MEDIA_REPORT_STARTED:
		path = "/Sessions/Playing";
		break;
	case LAUNCH_MEDIA_REPORT_STOPPED:
		path = "/Sessions/Playing/Stopped";
		break;
	default:
		path = "/Sessions/Playing/Progress";
		break;
	}
	return jf_call(session, server, token, "POST", path, body, NULL, cancellable, error);
}

static gboolean
jellyfin_set_played(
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
	g_autofree gchar *user = user_param(server);
	g_autofree gchar *path = NULL;

	(void)backend;
	/* user_param starts with "&": the first parameter needs "?" */
	path = g_strdup_printf("/UserPlayedItems/%s%s%s", escaped, *user != '\0' ? "?" : "",
	                       *user != '\0' ? user + 1 : "");
	return jf_call(session, server, token, played ? "POST" : "DELETE", path, NULL, NULL, cancellable, error);
}

/* -- identity ------------------------------------------------------------------- */

static const gchar *
jellyfin_get_id(
	LaunchMediaBackend *backend
){
	(void)backend;
	return "jellyfin";
}

static const gchar *
jellyfin_get_name(
	LaunchMediaBackend *backend
){
	(void)backend;
	return "Jellyfin";
}

static LaunchMediaCapabilities
jellyfin_get_capabilities(
	LaunchMediaBackend *backend
){
	(void)backend;
	return LAUNCH_MEDIA_CAN_VIDEO | LAUNCH_MEDIA_CAN_MUSIC | LAUNCH_MEDIA_CAN_CONTINUE | LAUNCH_MEDIA_CAN_PASSWORD |
	       LAUNCH_MEDIA_CAN_TOKEN | LAUNCH_MEDIA_CAN_QUICK_CONNECT;
}

static void
launch_media_jellyfin_backend_init(
	LaunchMediaBackendInterface *iface
){
	iface->get_id = jellyfin_get_id;
	iface->get_name = jellyfin_get_name;
	iface->get_capabilities = jellyfin_get_capabilities;
	iface->login_begin = jellyfin_login_begin;
	iface->login_finish = jellyfin_login_finish;
	iface->get_info = jellyfin_get_info;
	iface->scan = jellyfin_scan;
	iface->list_children = jellyfin_list_children;
	iface->list_continue = jellyfin_list_continue;
	iface->next_up = jellyfin_next_up;
	iface->get_stream = jellyfin_get_stream;
	iface->report = jellyfin_report;
	iface->set_played = jellyfin_set_played;
	iface->list_libraries = jellyfin_list_libraries;
}

static void
launch_media_jellyfin_class_init(
	LaunchMediaJellyfinClass *klass
){
	(void)klass;
}

static void
launch_media_jellyfin_init(
	LaunchMediaJellyfin *self
){
	(void)self;
}

/* the built-in Jellyfin backend */
LaunchMediaBackend *
launch_media_jellyfin_new(
	void
){
	return LAUNCH_MEDIA_BACKEND(g_object_new(LAUNCH_TYPE_MEDIA_JELLYFIN, NULL));
}
