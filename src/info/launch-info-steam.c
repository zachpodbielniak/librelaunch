/* launch-info-steam.c - the Steam store's app details
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * For Steam items only: store.steampowered.com/api/appdetails gives the
 * description, developers, publishers, genres, release date, website and
 * screenshots; the CDN holds the library art (library_600x900.jpg,
 * library_hero.jpg, logo.png).  No key needed.
 */

#include <string.h>

#include "info/launch-http-private.h"

#define LAUNCH_TYPE_INFO_STEAM (launch_info_steam_get_type ())
G_DECLARE_FINAL_TYPE(LaunchInfoSteam, launch_info_steam, LAUNCH, INFO_STEAM, GObject)

struct _LaunchInfoSteam
{
	GObject parent_instance;
};

static void launch_info_steam_iface_init(LaunchInfoProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(LaunchInfoSteam, launch_info_steam, G_TYPE_OBJECT,
                              G_IMPLEMENT_INTERFACE(LAUNCH_TYPE_INFO_PROVIDER, launch_info_steam_iface_init))

static const gchar *
steam_get_id(
	LaunchInfoProvider *self
){
	(void)self;
	return "steam";
}

static const gchar *
steam_get_name(
	LaunchInfoProvider *self
){
	(void)self;
	return "Steam store";
}

static gboolean
steam_handles(
	LaunchInfoProvider    *self,
	const LaunchInfoQuery *query
){
	(void)self;
	return g_strcmp0(query->provider, LAUNCH_PROVIDER_STEAM) == 0 && query->provider_ref != NULL &&
	       strspn(query->provider_ref, "0123456789") == strlen(query->provider_ref);
}

/* Steam names its languages */
static const gchar *
steam_language(
	const gchar *code
){
	static const struct { const gchar *code; const gchar *name; } names[] = {
		{ "de", "german" }, { "fr", "french" }, { "es", "spanish" }, { "it", "italian" }, { "ja", "japanese" },
		{ "pt", "portuguese" }, { "ru", "russian" }, { "zh", "schinese" }, { "pl", "polish" }, { "nl", "dutch" },
		{ "ko", "koreana" }, { "sv", "swedish" }, { "fi", "finnish" }, { "da", "danish" }, { "no", "norwegian" },
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(names); i++)
	{
		if (g_str_has_prefix(code, names[i].code))
			return names[i].name;
	}
	return "english";
}

static LaunchMetadataRecord *
steam_fetch(
	LaunchInfoProvider     *self,
	const LaunchInfoQuery  *query,
	GObject                *session,
	GCancellable           *cancellable,
	GError                **error
){
	g_autoptr(LaunchMetadataRecord) record = NULL;
	g_autoptr(JsonNode) root = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *url = NULL;
	g_autofree gchar *developers = NULL;
	g_autofree gchar *publishers = NULL;
	g_autofree gchar *genres = NULL;
	g_autofree gchar *store = NULL;
	JsonNode *app;
	JsonNode *data;
	JsonNode *shots;
	JsonNode *score;
	const gchar *id;
	guint i;
	static const struct { const gchar *file; gsize offset; } art[] = {
		{ "library_600x900.jpg", G_STRUCT_OFFSET(LaunchMetadataRecord, cover) },
		{ "library_hero.jpg", G_STRUCT_OFFSET(LaunchMetadataRecord, hero) },
		{ "logo.png", G_STRUCT_OFFSET(LaunchMetadataRecord, logo) },
	};

	(void)self;
	id = query->provider_ref;
	path = g_strdup_printf("/api/appdetails?appids=%s&l=%s", id, steam_language(query->language));
	url = launch_http_url("steam", "https://store.steampowered.com", path);
	root = launch_http_get_json(SOUP_SESSION(session), url, NULL, cancellable, error);
	if (root == NULL)
		return NULL;
	app = launch_json_member(root, id);
	if (app == NULL || !JSON_NODE_HOLDS_OBJECT(app) ||
	    !json_object_get_boolean_member_with_default(json_node_get_object(app), "success", FALSE))
		return NULL;    /* the store does not know it (removed, region-locked) */
	data = launch_json_member(app, "data");

	record = launch_metadata_record_new("steam");
	record->title = g_strdup(launch_json_string(data, "name"));
	record->description = g_strdup(launch_json_string(data, "short_description"));
	developers = launch_json_join(launch_json_member(data, "developers"), NULL, ", ");
	publishers = launch_json_join(launch_json_member(data, "publishers"), NULL, ", ");
	genres = launch_json_join(launch_json_member(data, "genres"), "description", ", ");
	launch_metadata_record_set_field(record, "developer", developers);
	launch_metadata_record_set_field(record, "publisher", publishers);
	launch_metadata_record_set_field(record, "genres", genres);
	launch_metadata_record_set_field(record, "release_date", launch_json_string(data, "release_date/date"));
	score = launch_json_member(data, "metacritic/score");
	if (score != NULL && JSON_NODE_HOLDS_VALUE(score) && json_node_get_value_type(score) == G_TYPE_INT64)
	{
		g_autofree gchar *text = g_strdup_printf("%" G_GINT64_FORMAT, json_node_get_int(score));

		launch_metadata_record_set_field(record, "metacritic", text);
	}
	launch_metadata_record_add_link(record, "Homepage", launch_json_string(data, "website"));
	store = g_strdup_printf("https://store.steampowered.com/app/%s/", id);
	launch_metadata_record_add_link(record, "Steam store", store);
	shots = launch_json_member(data, "screenshots");
	for (i = 0; shots != NULL && JSON_NODE_HOLDS_ARRAY(shots) && i < json_array_get_length(json_node_get_array(shots)) &&
	            i < 6; i++)
		launch_metadata_record_add_screenshot(record, launch_json_string(json_array_get_element(json_node_get_array(shots), i),
		                                                                 "path_full"));

	/* the library art lives on the CDN under the app id */
	for (i = 0; i < G_N_ELEMENTS(art); i++)
	{
		g_autofree gchar *art_path = g_strdup_printf("/steam/apps/%s/%s", id, art[i].file);
		gchar **slot = G_STRUCT_MEMBER_P(record, art[i].offset);

		*slot = launch_http_url("steam-cdn", "https://cdn.cloudflare.steamstatic.com", art_path);
	}
	return g_steal_pointer(&record);
}

/*
 * a Steam game's library art, straight from the CDN by its app id (no
 * key needed): the 2x and 1x portrait covers, the hero, the logo
 */
static GPtrArray *
steam_list_artwork(
	LaunchInfoProvider     *self,
	const LaunchInfoQuery  *query,
	LaunchArtworkKind       kind,
	GObject                *session,
	GCancellable           *cancellable,
	GError                **error
){
	GPtrArray *choices = g_ptr_array_new_with_free_func((GDestroyNotify)launch_artwork_choice_free);
	static const struct { LaunchArtworkKind kind; const gchar *file; gint width; gint height; } art[] = {
		{ LAUNCH_ARTWORK_COVER, "library_600x900_2x.jpg", 1200, 1800 },
		{ LAUNCH_ARTWORK_COVER, "library_600x900.jpg", 600, 900 },
		{ LAUNCH_ARTWORK_HERO, "library_hero.jpg", 3840, 1240 },
		{ LAUNCH_ARTWORK_LOGO, "logo.png", 0, 0 },
	};
	guint i;

	(void)self; (void)session; (void)cancellable; (void)error;
	if (g_strcmp0(query->provider, LAUNCH_PROVIDER_STEAM) != 0 || query->provider_ref == NULL)
		return choices;
	for (i = 0; i < G_N_ELEMENTS(art); i++)
	{
		g_autofree gchar *art_path = NULL;
		g_autofree gchar *url = NULL;

		if (art[i].kind != kind)
			continue;
		art_path = g_strdup_printf("/steam/apps/%s/%s", query->provider_ref, art[i].file);
		url = launch_http_url("steam-cdn", "https://cdn.cloudflare.steamstatic.com", art_path);
		g_ptr_array_add(choices, launch_artwork_choice_new("steam", url, NULL, art[i].width, art[i].height,
		                                                   "Steam library art"));
	}
	return choices;
}

static void
launch_info_steam_iface_init(
	LaunchInfoProviderInterface *iface
){
	iface->get_id = steam_get_id;
	iface->get_name = steam_get_name;
	iface->handles = steam_handles;
	iface->fetch = steam_fetch;
	iface->list_artwork = steam_list_artwork;
}

static void
launch_info_steam_class_init(
	LaunchInfoSteamClass *klass
){
	(void)klass;
}

static void
launch_info_steam_init(
	LaunchInfoSteam *self
){
	(void)self;
}

LaunchInfoProvider *
launch_info_steam_new(
	void
){
	return g_object_new(LAUNCH_TYPE_INFO_STEAM, NULL);
}
