/* launch-info-igdb.c - IGDB (the Internet Game Database)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Needs a Twitch application (secrets "igdb_client_id" and
 * "igdb_client_secret"): an app access token comes from id.twitch.tv and
 * is reused until it expires.  Games are looked up by Steam app id when
 * there is one, else by title (Apicalypse queries POSTed to /v4/games).
 */

#include <string.h>

#include "info/launch-http-private.h"

#define IGDB_BASE   "https://api.igdb.com"
#define TWITCH_BASE "https://id.twitch.tv"
#define IGDB_IMAGES "https://images.igdb.com"

#define IGDB_FIELDS "fields name,summary,first_release_date,genres.name,involved_companies.company.name," \
                    "involved_companies.developer,involved_companies.publisher,cover.image_id,artworks.image_id," \
                    "screenshots.image_id,websites.url,websites.category,game_modes.name;"

#define LAUNCH_TYPE_INFO_IGDB (launch_info_igdb_get_type ())
G_DECLARE_FINAL_TYPE(LaunchInfoIgdb, launch_info_igdb, LAUNCH, INFO_IGDB, GObject)

struct _LaunchInfoIgdb
{
	GObject  parent_instance;

	GMutex   lock;          /* fetches run on worker threads */
	gchar   *token;
	gchar   *token_client;  /* the client id the token belongs to */
	gint64   expires;       /* monotonic, µs */
};

static void launch_info_igdb_iface_init(LaunchInfoProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(LaunchInfoIgdb, launch_info_igdb, G_TYPE_OBJECT,
                              G_IMPLEMENT_INTERFACE(LAUNCH_TYPE_INFO_PROVIDER, launch_info_igdb_iface_init))

static const gchar *secrets[] = { "igdb_client_id", "igdb_client_secret", NULL };

static const gchar *
igdb_get_id(
	LaunchInfoProvider *self
){
	(void)self;
	return "igdb";
}

static const gchar *
igdb_get_name(
	LaunchInfoProvider *self
){
	(void)self;
	return "IGDB";
}

static const gchar * const *
igdb_get_secrets(
	LaunchInfoProvider *self
){
	(void)self;
	return secrets;
}

static gboolean
igdb_handles(
	LaunchInfoProvider    *self,
	const LaunchInfoQuery *query
){
	(void)self;
	return query->kind == LAUNCH_ITEM_KIND_GAME || query->kind == LAUNCH_ITEM_KIND_ROM;
}

/* an app access token, cached until a minute before it expires */
static gchar *
get_token(
	LaunchInfoIgdb  *self,
	SoupSession     *session,
	const gchar     *client_id,
	const gchar     *client_secret,
	GCancellable    *cancellable,
	GError         **error
){
	g_autoptr(JsonNode) root = NULL;
	g_autofree gchar *id = NULL;
	g_autofree gchar *secret = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *url = NULL;
	const gchar *token;
	JsonNode *expires;
	gchar *copy;

	g_mutex_lock(&self->lock);
	if (self->token != NULL && g_strcmp0(self->token_client, client_id) == 0 && g_get_monotonic_time() < self->expires)
	{
		copy = g_strdup(self->token);
		g_mutex_unlock(&self->lock);
		return copy;
	}
	g_mutex_unlock(&self->lock);

	id = launch_http_escape(client_id);
	secret = launch_http_escape(client_secret);
	path = g_strdup_printf("/oauth2/token?client_id=%s&client_secret=%s&grant_type=client_credentials", id, secret);
	url = launch_http_url("twitch", TWITCH_BASE, path);
	root = launch_http_post_json(session, url, NULL, "application/x-www-form-urlencoded", "", cancellable, error);
	if (root == NULL)
		return NULL;
	token = launch_json_string(root, "access_token");
	if (token == NULL)
	{
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_NETWORK, "Twitch gave no access token (check the IGDB secrets)");
		return NULL;
	}
	expires = launch_json_member(root, "expires_in");
	g_mutex_lock(&self->lock);
	g_free(self->token);
	g_free(self->token_client);
	self->token = g_strdup(token);
	self->token_client = g_strdup(client_id);
	self->expires = g_get_monotonic_time() +
	                ((expires != NULL && JSON_NODE_HOLDS_VALUE(expires) ? json_node_get_int(expires) : 3600) - 60) *
	                G_USEC_PER_SEC;
	copy = g_strdup(self->token);
	g_mutex_unlock(&self->lock);
	return copy;
}

/* an IGDB image URL of @size for @image_id */
static gchar *
image_url(
	const gchar *size,
	const gchar *image_id
){
	g_autofree gchar *path = NULL;

	if (image_id == NULL)
		return NULL;
	path = g_strdup_printf("/igdb/image/upload/%s/%s.jpg", size, image_id);
	return launch_http_url("igdb-images", IGDB_IMAGES, path);
}

/* the title as an Apicalypse string: backslash and quotes escaped */
static gchar *
quote(
	const gchar *text
){
	GString *out = g_string_new("\"");
	const gchar *p;

	for (p = text; *p != '\0'; p++)
	{
		if (*p == '"' || *p == '\\')
			g_string_append_c(out, '\\');
		g_string_append_c(out, *p);
	}
	g_string_append_c(out, '"');
	return g_string_free(out, FALSE);
}

static JsonNode *
query_games(
	SoupSession   *session,
	const gchar   *client_id,
	const gchar   *token,
	const gchar   *body,
	GCancellable  *cancellable,
	GError       **error
){
	g_autofree gchar *url = launch_http_url("igdb", IGDB_BASE, "/v4/games");
	g_autofree gchar *client_header = g_strdup_printf("Client-ID: %s", client_id);
	g_autofree gchar *auth_header = g_strdup_printf("Authorization: Bearer %s", token);
	const gchar *headers[4];

	headers[0] = client_header;
	headers[1] = auth_header;
	headers[2] = "Accept: application/json";
	headers[3] = NULL;
	return launch_http_post_json(session, url, headers, "text/plain", body, cancellable, error);
}

static LaunchMetadataRecord *
igdb_fetch(
	LaunchInfoProvider     *self,
	const LaunchInfoQuery  *query,
	GObject                *session,
	GCancellable           *cancellable,
	GError                **error
){
	g_autoptr(LaunchMetadataRecord) record = NULL;
	g_autoptr(JsonNode) games = NULL;
	g_autofree gchar *client_id = launch_secret_lookup("igdb_client_id", NULL);
	g_autofree gchar *client_secret = launch_secret_lookup("igdb_client_secret", NULL);
	g_autofree gchar *token = NULL;
	g_autofree gchar *body = NULL;
	g_autofree gchar *genres = NULL;
	g_autofree gchar *modes = NULL;
	g_autoptr(GString) developers = g_string_new(NULL);
	g_autoptr(GString) publishers = g_string_new(NULL);
	SoupSession *soup = SOUP_SESSION(session);
	JsonNode *game;
	JsonNode *list;
	JsonNode *release;
	guint i;

	if (client_id == NULL || client_secret == NULL)
	{
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG,
		                    "no IGDB credentials (librelaunch secret set igdb_client_id / igdb_client_secret)");
		return NULL;
	}
	token = get_token(LAUNCH_INFO_IGDB(self), soup, client_id, client_secret, cancellable, error);
	if (token == NULL)
		return NULL;

	/* a Steam game by its app id (external_games category 1 is Steam) */
	if (g_strcmp0(query->provider, LAUNCH_PROVIDER_STEAM) == 0)
	{
		body = g_strdup_printf("%s where external_games.uid = \"%s\" & external_games.category = 1; limit 1;",
		                       IGDB_FIELDS, query->provider_ref);
		games = query_games(soup, client_id, token, body, cancellable, NULL);
	}
	if (games == NULL || !JSON_NODE_HOLDS_ARRAY(games) || json_array_get_length(json_node_get_array(games)) == 0)
	{
		g_autofree gchar *quoted = quote(query->title);

		g_clear_pointer(&games, json_node_unref);
		g_free(body);
		body = g_strdup_printf("search %s; %s limit 1;", quoted, IGDB_FIELDS);
		games = query_games(soup, client_id, token, body, cancellable, error);
		if (games == NULL)
			return NULL;
	}
	game = launch_json_member(games, "0");
	if (game == NULL)
		return NULL;

	record = launch_metadata_record_new("igdb");
	record->title = g_strdup(launch_json_string(game, "name"));
	record->description = g_strdup(launch_json_string(game, "summary"));
	genres = launch_json_join(launch_json_member(game, "genres"), "name", ", ");
	modes = launch_json_join(launch_json_member(game, "game_modes"), "name", ", ");
	launch_metadata_record_set_field(record, "genres", genres);
	launch_metadata_record_set_field(record, "modes", modes);
	release = launch_json_member(game, "first_release_date");
	if (release != NULL && JSON_NODE_HOLDS_VALUE(release))
	{
		g_autoptr(GDateTime) when = g_date_time_new_from_unix_utc(json_node_get_int(release));
		g_autofree gchar *text = when != NULL ? g_date_time_format(when, "%Y-%m-%d") : NULL;

		launch_metadata_record_set_field(record, "release_date", text);
	}
	list = launch_json_member(game, "involved_companies");
	for (i = 0; list != NULL && JSON_NODE_HOLDS_ARRAY(list) && i < json_array_get_length(json_node_get_array(list)); i++)
	{
		JsonNode *company = json_array_get_element(json_node_get_array(list), i);
		const gchar *name = launch_json_string(company, "company/name");
		JsonObject *object = JSON_NODE_HOLDS_OBJECT(company) ? json_node_get_object(company) : NULL;

		if (name == NULL || object == NULL)
			continue;
		if (json_object_get_boolean_member_with_default(object, "developer", FALSE))
			g_string_append_printf(developers, "%s%s", developers->len > 0 ? ", " : "", name);
		if (json_object_get_boolean_member_with_default(object, "publisher", FALSE))
			g_string_append_printf(publishers, "%s%s", publishers->len > 0 ? ", " : "", name);
	}
	launch_metadata_record_set_field(record, "developer", developers->str);
	launch_metadata_record_set_field(record, "publisher", publishers->str);

	record->cover = image_url("t_cover_big_2x", launch_json_string(game, "cover/image_id"));
	record->hero = image_url("t_1080p", launch_json_string(game, "artworks/0/image_id"));
	if (record->hero == NULL)
		record->hero = image_url("t_1080p", launch_json_string(game, "screenshots/0/image_id"));
	list = launch_json_member(game, "screenshots");
	for (i = 0; list != NULL && JSON_NODE_HOLDS_ARRAY(list) && i < json_array_get_length(json_node_get_array(list)) &&
	            i < 6; i++)
	{
		g_autofree gchar *shot = image_url("t_screenshot_big",
		                                   launch_json_string(json_array_get_element(json_node_get_array(list), i),
		                                                      "image_id"));

		launch_metadata_record_add_screenshot(record, shot);
	}
	/* websites: category 1 official, 3 Wikipedia, 13 Steam, 16 Epic, 17 GOG */
	list = launch_json_member(game, "websites");
	for (i = 0; list != NULL && JSON_NODE_HOLDS_ARRAY(list) && i < json_array_get_length(json_node_get_array(list)); i++)
	{
		JsonNode *site = json_array_get_element(json_node_get_array(list), i);
		JsonNode *category = launch_json_member(site, "category");
		gint64 kind = category != NULL && JSON_NODE_HOLDS_VALUE(category) ? json_node_get_int(category) : 0;

		launch_metadata_record_add_link(record, kind == 1 ? "Homepage" : kind == 3 ? "Wikipedia" : kind == 13 ? "Steam store"
		                                        : kind == 17 ? "GOG" : "Website",
		                                launch_json_string(site, "url"));
	}
	return g_steal_pointer(&record);
}

static void
launch_info_igdb_iface_init(
	LaunchInfoProviderInterface *iface
){
	iface->get_id = igdb_get_id;
	iface->get_name = igdb_get_name;
	iface->get_secrets = igdb_get_secrets;
	iface->handles = igdb_handles;
	iface->fetch = igdb_fetch;
}

static void
launch_info_igdb_finalize(
	GObject *object
){
	LaunchInfoIgdb *self = LAUNCH_INFO_IGDB(object);

	g_free(self->token);
	g_free(self->token_client);
	g_mutex_clear(&self->lock);
	G_OBJECT_CLASS(launch_info_igdb_parent_class)->finalize(object);
}

static void
launch_info_igdb_class_init(
	LaunchInfoIgdbClass *klass
){
	G_OBJECT_CLASS(klass)->finalize = launch_info_igdb_finalize;
}

static void
launch_info_igdb_init(
	LaunchInfoIgdb *self
){
	g_mutex_init(&self->lock);
}

LaunchInfoProvider *
launch_info_igdb_new(
	void
){
	return g_object_new(LAUNCH_TYPE_INFO_IGDB, NULL);
}
