/* launch-info-libretro.c - libretro-thumbnails, for ROMs
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * thumbnails.libretro.com/SYSTEM/Named_Boxarts/LABEL.png, where LABEL is
 * the ROM's file name without its extension (No-Intro names match) with
 * &*\/:`<>?| replaced by _.  Box art becomes the cover, the title screen
 * the hero, the in-game snap a screenshot.  No key needed.
 */

#include <string.h>

#include "info/launch-http-private.h"

#define LIBRETRO_BASE "https://thumbnails.libretro.com"

static const struct { const gchar *system; const gchar *name; } playlists[] = {
	{ "nes", "Nintendo - Nintendo Entertainment System" }, { "snes", "Nintendo - Super Nintendo Entertainment System" },
	{ "n64", "Nintendo - Nintendo 64" }, { "gb", "Nintendo - Game Boy" }, { "gbc", "Nintendo - Game Boy Color" },
	{ "gba", "Nintendo - Game Boy Advance" }, { "nds", "Nintendo - Nintendo DS" },
	{ "genesis", "Sega - Mega Drive - Genesis" }, { "megadrive", "Sega - Mega Drive - Genesis" },
	{ "mastersystem", "Sega - Master System - Mark III" }, { "gamegear", "Sega - Game Gear" },
	{ "segacd", "Sega - Mega-CD - Sega CD" }, { "saturn", "Sega - Saturn" }, { "dreamcast", "Sega - Dreamcast" },
	{ "psx", "Sony - PlayStation" }, { "psp", "Sony - PlayStation Portable" }, { "ps2", "Sony - PlayStation 2" },
	{ "pcengine", "NEC - PC Engine - TurboGrafx 16" }, { "atari2600", "Atari - 2600" }, { "arcade", "MAME" },
	{ "mame", "MAME" }, { "gc", "Nintendo - GameCube" }, { "gamecube", "Nintendo - GameCube" },
	{ "wii", "Nintendo - Wii" },
};

static const gchar *
playlist_for(
	const gchar *system
){
	guint i;

	for (i = 0; system != NULL && i < G_N_ELEMENTS(playlists); i++)
	{
		if (g_strcmp0(playlists[i].system, system) == 0)
			return playlists[i].name;
	}
	return NULL;
}

#define LAUNCH_TYPE_INFO_LIBRETRO (launch_info_libretro_get_type ())
G_DECLARE_FINAL_TYPE(LaunchInfoLibretro, launch_info_libretro, LAUNCH, INFO_LIBRETRO, GObject)

struct _LaunchInfoLibretro
{
	GObject parent_instance;
};

static void launch_info_libretro_iface_init(LaunchInfoProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(LaunchInfoLibretro, launch_info_libretro, G_TYPE_OBJECT,
                              G_IMPLEMENT_INTERFACE(LAUNCH_TYPE_INFO_PROVIDER, launch_info_libretro_iface_init))

static const gchar *
libretro_get_id(
	LaunchInfoProvider *self
){
	(void)self;
	return "libretro-thumbnails";
}

static const gchar *
libretro_get_name(
	LaunchInfoProvider *self
){
	(void)self;
	return "libretro-thumbnails";
}

static gboolean
libretro_handles(
	LaunchInfoProvider    *self,
	const LaunchInfoQuery *query
){
	(void)self;
	return query->file != NULL && playlist_for(query->system) != NULL;
}

/* the thumbnail label of a ROM file */
static gchar *
label_for(
	const gchar *file
){
	gchar *label = g_path_get_basename(file);
	gchar *dot = strrchr(label, '.');

	if (dot != NULL && dot != label)
		*dot = '\0';
	g_strdelimit(label, "&*/:`<>?\\|", '_');
	return label;
}

/* the URL of @folder/@label.png if the server has it */
static gchar *
thumbnail(
	SoupSession  *session,
	const gchar  *playlist,
	const gchar  *folder,
	const gchar  *label,
	GCancellable *cancellable
){
	g_autofree gchar *e_playlist = launch_http_escape(playlist);
	g_autofree gchar *e_label = launch_http_escape(label);
	g_autofree gchar *path = g_strdup_printf("/%s/%s/%s.png", e_playlist, folder, e_label);
	gchar *url = launch_http_url("libretro-thumbnails", LIBRETRO_BASE, path);

	if (!launch_http_exists(session, url, cancellable))
		g_clear_pointer(&url, g_free);
	return url;
}

static LaunchMetadataRecord *
libretro_fetch(
	LaunchInfoProvider     *self,
	const LaunchInfoQuery  *query,
	GObject                *session,
	GCancellable           *cancellable,
	GError                **error
){
	g_autoptr(LaunchMetadataRecord) record = NULL;
	g_autofree gchar *label = label_for(query->file);
	g_autofree gchar *snap = NULL;
	const gchar *playlist = playlist_for(query->system);
	SoupSession *soup = SOUP_SESSION(session);

	(void)self;
	(void)error;
	record = launch_metadata_record_new("libretro-thumbnails");
	record->cover = thumbnail(soup, playlist, "Named_Boxarts", label, cancellable);
	record->hero = thumbnail(soup, playlist, "Named_Titles", label, cancellable);
	snap = thumbnail(soup, playlist, "Named_Snaps", label, cancellable);
	launch_metadata_record_add_screenshot(record, snap);
	return launch_metadata_record_is_empty(record) ? NULL : g_steal_pointer(&record);
}

static void
launch_info_libretro_iface_init(
	LaunchInfoProviderInterface *iface
){
	iface->get_id = libretro_get_id;
	iface->get_name = libretro_get_name;
	iface->handles = libretro_handles;
	iface->fetch = libretro_fetch;
}

static void
launch_info_libretro_class_init(
	LaunchInfoLibretroClass *klass
){
	(void)klass;
}

static void
launch_info_libretro_init(
	LaunchInfoLibretro *self
){
	(void)self;
}

LaunchInfoProvider *
launch_info_libretro_new(
	void
){
	return g_object_new(LAUNCH_TYPE_INFO_LIBRETRO, NULL);
}
