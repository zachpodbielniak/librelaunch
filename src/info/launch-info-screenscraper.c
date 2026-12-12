/* launch-info-screenscraper.c - ScreenScraper, for ROMs
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * ScreenScraper identifies a ROM by system, file name, size and CRC32
 * (jeuInfos.php) and returns names, synopsis, genres, dates, developer,
 * publisher, players and media (box art, fan art, wheel logo,
 * screenshots).  Needs developer credentials (secrets
 * "screenscraper_devid" and "screenscraper_devpassword"); a user account
 * ("screenscraper_user", "screenscraper_password") raises the quota.
 */

#include <string.h>

#include "info/launch-http-private.h"

#define SCREENSCRAPER_BASE "https://api.screenscraper.fr"

/* emulator systems and ScreenScraper's system ids */
static const struct { const gchar *system; gint id; } system_ids[] = {
	{ "megadrive", 1 }, { "genesis", 1 }, { "mastersystem", 2 }, { "nes", 3 }, { "snes", 4 }, { "gb", 9 },
	{ "gbc", 10 }, { "gba", 12 }, { "gc", 13 }, { "gamecube", 13 }, { "n64", 14 }, { "nds", 15 }, { "wii", 16 },
	{ "segacd", 20 }, { "gamegear", 21 }, { "saturn", 22 }, { "dreamcast", 23 }, { "atari2600", 26 },
	{ "pcengine", 31 }, { "psx", 57 }, { "ps2", 58 }, { "psp", 61 }, { "arcade", 75 }, { "mame", 75 },
};

static gint
system_id(
	const gchar *system
){
	guint i;

	for (i = 0; system != NULL && i < G_N_ELEMENTS(system_ids); i++)
	{
		if (g_strcmp0(system_ids[i].system, system) == 0)
			return system_ids[i].id;
	}
	return 0;
}

#define LAUNCH_TYPE_INFO_SCREENSCRAPER (launch_info_screenscraper_get_type ())
G_DECLARE_FINAL_TYPE(LaunchInfoScreenscraper, launch_info_screenscraper, LAUNCH, INFO_SCREENSCRAPER, GObject)

struct _LaunchInfoScreenscraper
{
	GObject parent_instance;
};

static void launch_info_screenscraper_iface_init(LaunchInfoProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(LaunchInfoScreenscraper, launch_info_screenscraper, G_TYPE_OBJECT,
                              G_IMPLEMENT_INTERFACE(LAUNCH_TYPE_INFO_PROVIDER, launch_info_screenscraper_iface_init))

static const gchar *secrets[] = { "screenscraper_devid", "screenscraper_devpassword", NULL };

static const gchar *
ss_get_id(
	LaunchInfoProvider *self
){
	(void)self;
	return "screenscraper";
}

static const gchar *
ss_get_name(
	LaunchInfoProvider *self
){
	(void)self;
	return "ScreenScraper";
}

static const gchar * const *
ss_get_secrets(
	LaunchInfoProvider *self
){
	(void)self;
	return secrets;
}

static gboolean
ss_handles(
	LaunchInfoProvider    *self,
	const LaunchInfoQuery *query
){
	(void)self;
	return query->file != NULL && system_id(query->system) != 0;
}

/* CRC-32 (IEEE) of a file, for files up to 256 MiB; 0 when unreadable */
static guint32
file_crc32(
	const gchar  *path,
	goffset      *size
){
	static guint32 table[256];
	static gsize table_ready = 0;
	g_autoptr(GFile) file = g_file_new_for_path(path);
	g_autoptr(GFileInputStream) stream = NULL;
	g_autoptr(GFileInfo) info = NULL;
	guint8 buffer[65536];
	guint32 crc;
	gssize got;

	if (g_once_init_enter(&table_ready))
	{
		guint32 i;

		for (i = 0; i < 256; i++)
		{
			guint32 c = i;
			gint k;

			for (k = 0; k < 8; k++)
				c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
			table[i] = c;
		}
		g_once_init_leave(&table_ready, 1);
	}
	*size = 0;
	info = g_file_query_info(file, G_FILE_ATTRIBUTE_STANDARD_SIZE, G_FILE_QUERY_INFO_NONE, NULL, NULL);
	if (info == NULL)
		return 0;
	*size = g_file_info_get_size(info);
	if (*size > (goffset)256 * 1024 * 1024)
		return 0;
	stream = g_file_read(file, NULL, NULL);
	if (stream == NULL)
		return 0;
	crc = 0xFFFFFFFFu;
	while ((got = g_input_stream_read(G_INPUT_STREAM(stream), buffer, sizeof(buffer), NULL, NULL)) > 0)
	{
		gssize i;

		for (i = 0; i < got; i++)
			crc = table[(crc ^ buffer[i]) & 0xFF] ^ (crc >> 8);
	}
	return crc ^ 0xFFFFFFFFu;
}

/* the text for @language (or "en", or the first) in a [{langue, text}] list */
static const gchar *
localized(
	JsonNode    *list,
	const gchar *key,
	const gchar *wanted
){
	JsonArray *array;
	const gchar *fallback;
	guint i;

	if (list == NULL || !JSON_NODE_HOLDS_ARRAY(list))
		return NULL;
	array = json_node_get_array(list);
	fallback = NULL;
	for (i = 0; i < json_array_get_length(array); i++)
	{
		JsonNode *entry = json_array_get_element(array, i);
		const gchar *lang = launch_json_string(entry, key);
		const gchar *text = launch_json_string(entry, "text");

		if (text == NULL)
			continue;
		if (g_strcmp0(lang, wanted) == 0)
			return text;
		if (fallback == NULL || g_strcmp0(lang, "en") == 0 || g_strcmp0(lang, "us") == 0 || g_strcmp0(lang, "wor") == 0)
			fallback = text;
	}
	return fallback;
}

/* the first media of @type (world, US, Europe, else any region) */
static const gchar *
media(
	JsonNode    *medias,
	const gchar *type
){
	static const gchar *regions[] = { "wor", "us", "eu", "ss", NULL };
	JsonArray *array;
	guint r;
	guint i;

	if (medias == NULL || !JSON_NODE_HOLDS_ARRAY(medias))
		return NULL;
	array = json_node_get_array(medias);
	for (r = 0; r <= G_N_ELEMENTS(regions) - 1; r++)
	{
		for (i = 0; i < json_array_get_length(array); i++)
		{
			JsonNode *entry = json_array_get_element(array, i);

			if (g_strcmp0(launch_json_string(entry, "type"), type) != 0)
				continue;
			if (regions[r] == NULL || g_strcmp0(launch_json_string(entry, "region"), regions[r]) == 0)
				return launch_json_string(entry, "url");
		}
	}
	return NULL;
}

static LaunchMetadataRecord *
ss_fetch(
	LaunchInfoProvider     *self,
	const LaunchInfoQuery  *query,
	GObject                *session,
	GCancellable           *cancellable,
	GError                **error
){
	g_autoptr(LaunchMetadataRecord) record = NULL;
	g_autoptr(JsonNode) root = NULL;
	g_autoptr(GError) local = NULL;
	g_autofree gchar *devid = launch_secret_lookup("screenscraper_devid", NULL);
	g_autofree gchar *devpassword = launch_secret_lookup("screenscraper_devpassword", NULL);
	g_autofree gchar *user = launch_secret_lookup("screenscraper_user", NULL);
	g_autofree gchar *password = launch_secret_lookup("screenscraper_password", NULL);
	g_autofree gchar *name = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *url = NULL;
	g_autofree gchar *genres = NULL;
	g_autoptr(GString) params = g_string_new(NULL);
	JsonNode *game;
	JsonNode *list;
	JsonNode *medias;
	goffset size;
	guint32 crc;
	guint i;

	(void)self;
	if (devid == NULL || devpassword == NULL)
	{
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG,
		                    "no ScreenScraper developer credentials (librelaunch secret set screenscraper_devid ...)");
		return NULL;
	}
	{
		g_autofree gchar *e_devid = launch_http_escape(devid);
		g_autofree gchar *e_devpassword = launch_http_escape(devpassword);
		g_autofree gchar *base = g_path_get_basename(query->file);

		name = launch_http_escape(base);
		g_string_append_printf(params, "devid=%s&devpassword=%s&softname=librelaunch&output=json&systemeid=%d"
		                       "&romtype=rom&romnom=%s", e_devid, e_devpassword, system_id(query->system), name);
	}
	if (user != NULL && password != NULL)
	{
		g_autofree gchar *e_user = launch_http_escape(user);
		g_autofree gchar *e_password = launch_http_escape(password);

		g_string_append_printf(params, "&ssid=%s&sspassword=%s", e_user, e_password);
	}
	crc = file_crc32(query->file, &size);
	if (size > 0)
		g_string_append_printf(params, "&romtaille=%" G_GINT64_FORMAT, (gint64)size);
	if (crc != 0)
		g_string_append_printf(params, "&crc=%08X", crc);
	path = g_strdup_printf("/api2/jeuInfos.php?%s", params->str);
	url = launch_http_url("screenscraper", SCREENSCRAPER_BASE, path);
	root = launch_http_get_json(SOUP_SESSION(session), url, NULL, cancellable, &local);
	if (root == NULL)
	{
		/* an unknown ROM is a 404 */
		if (!g_error_matches(local, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND))
			g_propagate_error(error, g_steal_pointer(&local));
		return NULL;
	}
	game = launch_json_member(root, "response/jeu");
	if (game == NULL)
		return NULL;

	record = launch_metadata_record_new("screenscraper");
	record->title = g_strdup(localized(launch_json_member(game, "noms"), "region", "wor"));
	record->description = g_strdup(localized(launch_json_member(game, "synopsis"), "langue", query->language));
	launch_metadata_record_set_field(record, "developer", launch_json_string(game, "developpeur/text"));
	launch_metadata_record_set_field(record, "publisher", launch_json_string(game, "editeur/text"));
	launch_metadata_record_set_field(record, "players", launch_json_string(game, "joueurs/text"));
	launch_metadata_record_set_field(record, "release_date",
	                                 localized(launch_json_member(game, "dates"), "region", "wor"));
	{
		g_autoptr(GString) names = g_string_new(NULL);

		list = launch_json_member(game, "genres");
		for (i = 0; list != NULL && JSON_NODE_HOLDS_ARRAY(list) && i < json_array_get_length(json_node_get_array(list));
		     i++)
		{
			const gchar *genre = localized(launch_json_member(json_array_get_element(json_node_get_array(list), i),
			                                                  "noms"), "langue", query->language);

			if (genre != NULL)
				g_string_append_printf(names, "%s%s", names->len > 0 ? ", " : "", genre);
		}
		genres = g_string_free(g_steal_pointer(&names), FALSE);
	}
	launch_metadata_record_set_field(record, "genres", genres);
	medias = launch_json_member(game, "medias");
	record->cover = g_strdup(media(medias, "box-2D"));
	record->hero = g_strdup(media(medias, "fanart"));
	record->logo = g_strdup(media(medias, "wheel"));
	launch_metadata_record_add_screenshot(record, media(medias, "ss"));
	return g_steal_pointer(&record);
}

static void
launch_info_screenscraper_iface_init(
	LaunchInfoProviderInterface *iface
){
	iface->get_id = ss_get_id;
	iface->get_name = ss_get_name;
	iface->get_secrets = ss_get_secrets;
	iface->handles = ss_handles;
	iface->fetch = ss_fetch;
}

static void
launch_info_screenscraper_class_init(
	LaunchInfoScreenscraperClass *klass
){
	(void)klass;
}

static void
launch_info_screenscraper_init(
	LaunchInfoScreenscraper *self
){
	(void)self;
}

LaunchInfoProvider *
launch_info_screenscraper_new(
	void
){
	return g_object_new(LAUNCH_TYPE_INFO_SCREENSCRAPER, NULL);
}
