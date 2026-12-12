/* launch-info-steamgriddb.c - SteamGridDB artwork
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Community artwork for any game: covers (600x900 grids), heroes, logos
 * and icons.  Needs an API key (secret "steamgriddb", from the site's
 * preferences).  Steam items are matched by app id, others by title.
 */

#include "info/launch-http-private.h"

#define STEAMGRIDDB_BASE "https://www.steamgriddb.com"

#define LAUNCH_TYPE_INFO_STEAMGRIDDB (launch_info_steamgriddb_get_type ())
G_DECLARE_FINAL_TYPE(LaunchInfoSteamgriddb, launch_info_steamgriddb, LAUNCH, INFO_STEAMGRIDDB, GObject)

struct _LaunchInfoSteamgriddb
{
	GObject parent_instance;
};

static void launch_info_steamgriddb_iface_init(LaunchInfoProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(LaunchInfoSteamgriddb, launch_info_steamgriddb, G_TYPE_OBJECT,
                              G_IMPLEMENT_INTERFACE(LAUNCH_TYPE_INFO_PROVIDER, launch_info_steamgriddb_iface_init))

static const gchar *secrets[] = { "steamgriddb", NULL };

static const gchar *
sgdb_get_id(
	LaunchInfoProvider *self
){
	(void)self;
	return "steamgriddb";
}

static const gchar *
sgdb_get_name(
	LaunchInfoProvider *self
){
	(void)self;
	return "SteamGridDB";
}

static const gchar * const *
sgdb_get_secrets(
	LaunchInfoProvider *self
){
	(void)self;
	return secrets;
}

/* games and ROMs: SteamGridDB knows games */
static gboolean
sgdb_handles(
	LaunchInfoProvider    *self,
	const LaunchInfoQuery *query
){
	(void)self;
	return query->kind == LAUNCH_ITEM_KIND_GAME || query->kind == LAUNCH_ITEM_KIND_ROM;
}

/* GET @path with the key; the "data" member, or NULL */
static JsonNode *
api(
	SoupSession   *session,
	const gchar   *header,
	const gchar   *path,
	GCancellable  *cancellable,
	GError       **error
){
	g_autofree gchar *url = launch_http_url("steamgriddb", STEAMGRIDDB_BASE, path);
	const gchar *headers[2];
	JsonNode *root;
	JsonNode *data;

	headers[0] = header;
	headers[1] = NULL;
	root = launch_http_get_json(session, url, headers, cancellable, error);
	if (root == NULL)
		return NULL;
	data = launch_json_member(root, "data");
	data = data != NULL ? json_node_copy(data) : NULL;
	json_node_unref(root);
	return data;
}

/* the first image URL of /KIND/game/ID[?QUERY] */
static gchar *
first_image(
	SoupSession  *session,
	const gchar  *header,
	const gchar  *kind,
	gint64        game,
	const gchar  *query,
	GCancellable *cancellable
){
	g_autofree gchar *path = g_strdup_printf("/api/v2/%s/game/%" G_GINT64_FORMAT "%s", kind, game, query);
	g_autoptr(JsonNode) data = api(session, header, path, cancellable, NULL);
	const gchar *url = data != NULL ? launch_json_string(data, "0/url") : NULL;

	return g_strdup(url);
}

static LaunchMetadataRecord *
sgdb_fetch(
	LaunchInfoProvider     *self,
	const LaunchInfoQuery  *query,
	GObject                *session,
	GCancellable           *cancellable,
	GError                **error
){
	g_autoptr(LaunchMetadataRecord) record = NULL;
	g_autoptr(JsonNode) game = NULL;
	g_autofree gchar *key = NULL;
	g_autofree gchar *header = NULL;
	g_autofree gchar *path = NULL;
	SoupSession *soup = SOUP_SESSION(session);
	JsonNode *id_node;
	gint64 id;

	(void)self;
	key = launch_secret_lookup("steamgriddb", NULL);
	if (key == NULL)
	{
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG, "no SteamGridDB key (librelaunch secret set steamgriddb)");
		return NULL;
	}
	header = g_strdup_printf("Authorization: Bearer %s", key);

	/* the game: by Steam app id, else the best title match */
	if (g_strcmp0(query->provider, LAUNCH_PROVIDER_STEAM) == 0)
	{
		path = g_strdup_printf("/api/v2/games/steam/%s", query->provider_ref);
		game = api(soup, header, path, cancellable, NULL);
		id_node = game != NULL ? launch_json_member(game, "id") : NULL;
	}
	else
		id_node = NULL;
	if (id_node == NULL)
	{
		g_autofree gchar *term = launch_http_escape(query->title);
		g_autoptr(GError) local = NULL;

		g_clear_pointer(&game, json_node_unref);
		g_free(path);
		path = g_strdup_printf("/api/v2/search/autocomplete/%s", term);
		game = api(soup, header, path, cancellable, &local);
		if (game == NULL)
		{
			if (!g_error_matches(local, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND))
				g_propagate_error(error, g_steal_pointer(&local));
			return NULL;
		}
		id_node = launch_json_member(game, "0/id");
	}
	if (id_node == NULL || !JSON_NODE_HOLDS_VALUE(id_node) || json_node_get_value_type(id_node) != G_TYPE_INT64)
		return NULL;
	id = json_node_get_int(id_node);

	record = launch_metadata_record_new("steamgriddb");
	record->cover = first_image(soup, header, "grids", id, "?dimensions=600x900", cancellable);
	record->hero = first_image(soup, header, "heroes", id, "", cancellable);
	record->logo = first_image(soup, header, "logos", id, "", cancellable);
	record->icon = first_image(soup, header, "icons", id, "", cancellable);
	return launch_metadata_record_is_empty(record) ? NULL : g_steal_pointer(&record);
}

static void
launch_info_steamgriddb_iface_init(
	LaunchInfoProviderInterface *iface
){
	iface->get_id = sgdb_get_id;
	iface->get_name = sgdb_get_name;
	iface->get_secrets = sgdb_get_secrets;
	iface->handles = sgdb_handles;
	iface->fetch = sgdb_fetch;
}

static void
launch_info_steamgriddb_class_init(
	LaunchInfoSteamgriddbClass *klass
){
	(void)klass;
}

static void
launch_info_steamgriddb_init(
	LaunchInfoSteamgriddb *self
){
	(void)self;
}

LaunchInfoProvider *
launch_info_steamgriddb_new(
	void
){
	return g_object_new(LAUNCH_TYPE_INFO_STEAMGRIDDB, NULL);
}
