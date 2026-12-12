/* launch-provider-steam.c - the Steam library, read locally
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Reads Steam's own files; needs no account, API key or network:
 *
 *   ROOT/steamapps/libraryfolders.vdf   every library folder
 *   LIB/steamapps/appmanifest_ID.acf    one installed app: name, StateFlags
 *   ROOT/appcache/librarycache/ID/      library_600x900.jpg or library_capsule.jpg
 *                                       (cover), library_hero.jpg (hero), logo.png;
 *                                       newer clients one folder deeper
 *                                       (ID/HASH/NAME), older ones flat (ID_NAME)
 *
 * The item reference is the app id.  Launching asks the Steam client
 * (`steam -applaunch ID`, the flatpak's when Steam is the flatpak), which
 * starts the game itself, so the session follows the game's processes:
 * Steam runs every game under a `reaper ... AppId=ID` process.
 */

#include <stdlib.h>
#include <string.h>

#include "librelaunch.h"

#define STEAM_FLATPAK_ID "com.valvesoftware.Steam"

/* runtimes, redistributables and compatibility tools are not games */
static gboolean
is_tool(
	const gchar *name
){
	static const gchar *prefixes[] = {
		"Proton", "Steam Linux Runtime", "Steamworks Common Redistributables", "Steam Runtime",
		"Legacy Steam Runtime", "SteamVR", "Steamworks SDK",
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(prefixes); i++)
	{
		if (g_str_has_prefix(name, prefixes[i]))
			return TRUE;
	}
	return FALSE;
}

/**
 * launch_steam_get_root:
 * @config: the configuration
 *
 * Steam's data directory: `providers.steam.root`, else the first of
 * ~/.steam/steam, ~/.local/share/Steam and the flatpak's that holds a
 * steamapps folder.
 *
 * Returns: (transfer full) (nullable): the directory, or %NULL without Steam
 */
gchar *
launch_steam_get_root(
	LaunchConfig *config
){
	g_autofree gchar *home_steam = NULL;
	g_autofree gchar *share_steam = NULL;
	g_autofree gchar *flatpak_steam = NULL;
	const gchar *candidates[3];
	guint i;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(config), NULL);
	if (config->providers.steam_root != NULL && *config->providers.steam_root != '\0')
		return launch_config_expand_path(config->providers.steam_root);
	home_steam = g_build_filename(g_get_home_dir(), ".steam", "steam", NULL);
	share_steam = g_build_filename(g_get_home_dir(), ".local", "share", "Steam", NULL);
	flatpak_steam = g_build_filename(g_get_home_dir(), ".var", "app", STEAM_FLATPAK_ID, ".local", "share", "Steam", NULL);
	candidates[0] = home_steam;
	candidates[1] = share_steam;
	candidates[2] = flatpak_steam;
	for (i = 0; i < G_N_ELEMENTS(candidates); i++)
	{
		g_autofree gchar *apps = g_build_filename(candidates[i], "steamapps", NULL);

		if (g_file_test(apps, G_FILE_TEST_IS_DIR))
		{
			/* ~/.steam/steam is usually a link to the real directory */
			gchar *resolved = realpath(candidates[i], NULL);
			gchar *copy = g_strdup(resolved != NULL ? resolved : candidates[i]);

			free(resolved);
			return copy;
		}
	}
	return NULL;
}

/**
 * launch_steam_list_libraries:
 * @root: Steam's data directory
 *
 * The library folders of libraryfolders.vdf, @root first; a folder
 * listed twice appears once.
 *
 * Returns: (transfer full) (array zero-terminated=1): the folders
 */
gchar **
launch_steam_list_libraries(
	const gchar *root
){
	g_autoptr(GPtrArray) out = g_ptr_array_new_with_free_func(g_free);
	g_autoptr(GVariant) vdf = NULL;
	g_autoptr(GVariant) folders = NULL;
	g_autofree gchar *path = NULL;

	g_return_val_if_fail(root != NULL, NULL);
	g_ptr_array_add(out, g_strdup(root));
	path = g_build_filename(root, "steamapps", "libraryfolders.vdf", NULL);
	vdf = launch_vdf_parse_file(path, NULL);
	folders = vdf != NULL ? launch_vdf_lookup_dict(vdf, "libraryfolders") : NULL;
	if (folders != NULL)
	{
		GVariantIter iter;
		const gchar *key;
		GVariant *value;

		g_variant_iter_init(&iter, folders);
		while (g_variant_iter_next(&iter, "{&sv}", &key, &value))
		{
			const gchar *folder = NULL;

			/* new format: "0" { "path" "..." }; old format: "1" "/path" */
			if (g_variant_is_of_type(value, G_VARIANT_TYPE_VARDICT))
				folder = launch_vdf_lookup_string(value, "path");
			else if (g_variant_is_of_type(value, G_VARIANT_TYPE_STRING) && g_ascii_isdigit(*key))
				folder = g_variant_get_string(value, NULL);
			if (folder != NULL && *folder != '\0' &&
			    !g_ptr_array_find_with_equal_func(out, folder, g_str_equal, NULL))
				g_ptr_array_add(out, g_strdup(folder));
			g_variant_unref(value);
		}
	}
	g_ptr_array_add(out, NULL);
	return (gchar **)g_ptr_array_free(g_steal_pointer(&out), FALSE);
}

/* @name in one of the folders directly under @dir (Steam's per-image
 * hash folders: librarycache/ID/HASH/NAME), or NULL */
static gchar *
find_in_subdirs(
	const gchar *dir,
	const gchar *name
){
	g_autoptr(GDir) listing = g_dir_open(dir, 0, NULL);
	const gchar *entry;

	while (listing != NULL && (entry = g_dir_read_name(listing)) != NULL)
	{
		g_autofree gchar *candidate = g_build_filename(dir, entry, name, NULL);

		if (g_file_test(candidate, G_FILE_TEST_IS_REGULAR))
			return g_steal_pointer(&candidate);
	}
	return NULL;
}

/*
 * the first existing artwork file for @appid among @names (best first).
 * Steam has kept three layouts of appcache/librarycache:
 * - ID_NAME (older clients);
 * - ID/NAME;
 * - ID/HASH/NAME, one folder per image (since 2025; old games keep ID/NAME
 *   until Steam refreshes their art).
 */
static gchar *
find_art(
	const gchar         *root,
	const gchar         *appid,
	const gchar * const *names
){
	g_autofree gchar *dir = g_build_filename(root, "appcache", "librarycache", appid, NULL);
	guint i;

	for (i = 0; names[i] != NULL; i++)
	{
		g_autofree gchar *nested = g_build_filename(dir, names[i], NULL);
		g_autofree gchar *flat_name = g_strdup_printf("%s_%s", appid, names[i]);
		g_autofree gchar *flat = g_build_filename(root, "appcache", "librarycache", flat_name, NULL);
		gchar *hashed;

		if (g_file_test(nested, G_FILE_TEST_IS_REGULAR))
			return g_steal_pointer(&nested);
		hashed = find_in_subdirs(dir, names[i]);
		if (hashed != NULL)
			return hashed;
		if (g_file_test(flat, G_FILE_TEST_IS_REGULAR))
			return g_steal_pointer(&flat);
	}
	return NULL;
}

/* -- the provider -------------------------------------------------------- */

#define LAUNCH_TYPE_STEAM_PROVIDER (launch_steam_provider_get_type ())
G_DECLARE_FINAL_TYPE(LaunchSteamProvider, launch_steam_provider, LAUNCH, STEAM_PROVIDER, LaunchProvider)

struct _LaunchSteamProvider
{
	LaunchProvider parent_instance;
};

static void launch_steam_provider_importer_init(LaunchImporterInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(LaunchSteamProvider, launch_steam_provider, LAUNCH_TYPE_PROVIDER,
                              G_IMPLEMENT_INTERFACE(LAUNCH_TYPE_IMPORTER, launch_steam_provider_importer_init))

static const gchar *
steam_get_id(
	LaunchProvider *self
){
	(void)self;
	return LAUNCH_PROVIDER_STEAM;
}

static const gchar *
steam_get_name(
	LaunchProvider *self
){
	(void)self;
	return "Steam";
}

static LaunchProviderCapabilities
steam_get_capabilities(
	LaunchProvider *self
){
	(void)self;
	return LAUNCH_PROVIDER_CAN_LAUNCH | LAUNCH_PROVIDER_CAN_IMPORT | LAUNCH_PROVIDER_TRACKS_EXTERNAL;
}

static gboolean
steam_is_available(
	LaunchProvider  *self,
	GError         **error
){
	g_autofree gchar *root = launch_steam_get_root(launch_provider_get_config(self));

	if (root == NULL)
	{
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "no Steam installation found");
		return FALSE;
	}
	return TRUE;
}

/* the Steam client asked to run the app: the flatpak's, steam, or the URL */
static LaunchCommand *
steam_build_command(
	LaunchProvider  *self,
	LaunchItem      *item,
	LaunchProfile   *profile,
	GError         **error
){
	g_autofree gchar *root = NULL;
	g_autofree gchar *steam = NULL;
	g_autofree gchar *url = NULL;
	const gchar *appid;
	const gchar *argv[6];

	(void)profile;
	appid = launch_item_get_provider_ref(item);
	if (appid == NULL || *appid == '\0' || strspn(appid, "0123456789") != strlen(appid))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "\"%s\" is not a Steam app id", appid != NULL ? appid : "");
		return NULL;
	}
	root = launch_steam_get_root(launch_provider_get_config(self));
	if (root != NULL && strstr(root, "/.var/app/" STEAM_FLATPAK_ID "/") != NULL)
	{
		argv[0] = "flatpak";
		argv[1] = "run";
		argv[2] = STEAM_FLATPAK_ID;
		argv[3] = "-applaunch";
		argv[4] = appid;
		argv[5] = NULL;
		return launch_command_new(argv);
	}
	steam = g_find_program_in_path("steam");
	if (steam != NULL)
	{
		argv[0] = "steam";
		argv[1] = "-applaunch";
		argv[2] = appid;
		argv[3] = NULL;
		return launch_command_new(argv);
	}
	url = g_strdup_printf("steam://rungameid/%s", appid);
	argv[0] = "xdg-open";
	argv[1] = url;
	argv[2] = NULL;
	return launch_command_new(argv);
}

/* Steam's reaper carries "AppId=ID" in its command line, and the game is its child */
static gchar *
steam_get_external_match(
	LaunchProvider *self,
	LaunchItem     *item
){
	(void)self;
	return g_strdup_printf("AppId=%s", launch_item_get_provider_ref(item));
}

/* one appmanifest_ID.acf as a scan result, or NULL when it is not a game */
static LaunchScanResult *
describe_manifest(
	const gchar *root,
	const gchar *path
){
	/* portrait covers first (library_capsule.jpg is the newer clients'
	 * name), the wide header only when there is none */
	static const gchar *cover_names[] = { "library_600x900_2x.jpg", "library_600x900.jpg", "library_capsule.jpg",
	                                      "header.jpg", "library_header.jpg", NULL };
	static const gchar *hero_names[] = { "library_hero_2x.jpg", "library_hero.jpg", NULL };
	static const gchar *logo_names[] = { "logo_2x.png", "logo.png", NULL };
	g_autoptr(GVariant) vdf = NULL;
	LaunchScanResult *result;
	const gchar *appid;
	const gchar *name;
	const gchar *flags;

	vdf = launch_vdf_parse_file(path, NULL);
	if (vdf == NULL)
		return NULL;
	appid = launch_vdf_lookup_string(vdf, "AppState/appid");
	name = launch_vdf_lookup_string(vdf, "AppState/name");
	flags = launch_vdf_lookup_string(vdf, "AppState/StateFlags");
	if (appid == NULL || name == NULL || is_tool(name))
		return NULL;
	/* StateFlags bit 2 (4): fully installed */
	if (flags != NULL && (g_ascii_strtoll(flags, NULL, 10) & 4) == 0)
		return NULL;
	result = launch_scan_result_new(appid, name, LAUNCH_ITEM_KIND_GAME);
	result->cover = find_art(root, appid, cover_names);
	result->hero = find_art(root, appid, hero_names);
	result->logo = find_art(root, appid, logo_names);
	return result;
}

static GPtrArray *
steam_scan(
	LaunchImporter  *importer,
	GCancellable    *cancellable,
	GError         **error
){
	g_autofree gchar *root = NULL;
	g_auto(GStrv) libraries = NULL;
	g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	GPtrArray *results;
	guint i;

	results = g_ptr_array_new_with_free_func((GDestroyNotify)launch_scan_result_free);
	root = launch_steam_get_root(launch_provider_get_config(LAUNCH_PROVIDER(importer)));
	if (root == NULL)
		return results;     /* no Steam: nothing to import, not an error */
	libraries = launch_steam_list_libraries(root);
	for (i = 0; libraries[i] != NULL; i++)
	{
		g_autofree gchar *apps = g_build_filename(libraries[i], "steamapps", NULL);
		g_autoptr(GDir) dir = g_dir_open(apps, 0, NULL);
		const gchar *entry;

		while (dir != NULL && (entry = g_dir_read_name(dir)) != NULL)
		{
			g_autofree gchar *path = NULL;
			LaunchScanResult *result;

			if (g_cancellable_set_error_if_cancelled(cancellable, error))
			{
				g_ptr_array_unref(results);
				return NULL;
			}
			if (!g_str_has_prefix(entry, "appmanifest_") || !g_str_has_suffix(entry, ".acf"))
				continue;
			path = g_build_filename(apps, entry, NULL);
			result = describe_manifest(root, path);
			if (result == NULL)
				continue;
			if (!g_hash_table_add(seen, g_strdup(result->provider_ref)))
			{
				launch_scan_result_free(result);
				continue;
			}
			g_ptr_array_add(results, result);
		}
	}
	return results;
}

/* every library's steamapps folder: Steam writes an appmanifest per install */
static gchar **
steam_watch_paths(
	LaunchImporter *importer
){
	g_autofree gchar *root = launch_steam_get_root(launch_provider_get_config(LAUNCH_PROVIDER(importer)));
	g_auto(GStrv) libraries = NULL;
	GPtrArray *paths = g_ptr_array_new();
	guint i;

	if (root != NULL)
	{
		libraries = launch_steam_list_libraries(root);
		for (i = 0; libraries[i] != NULL; i++)
			g_ptr_array_add(paths, g_build_filename(libraries[i], "steamapps", NULL));
	}
	g_ptr_array_add(paths, NULL);
	return (gchar **)g_ptr_array_free(paths, FALSE);
}

static void
launch_steam_provider_importer_init(
	LaunchImporterInterface *iface
){
	iface->scan = steam_scan;
	iface->get_watch_paths = steam_watch_paths;
}

static void
launch_steam_provider_class_init(
	LaunchSteamProviderClass *klass
){
	LaunchProviderClass *provider_class = LAUNCH_PROVIDER_CLASS(klass);

	provider_class->get_id = steam_get_id;
	provider_class->get_name = steam_get_name;
	provider_class->get_capabilities = steam_get_capabilities;
	provider_class->is_available = steam_is_available;
	provider_class->build_command = steam_build_command;
	provider_class->get_external_match = steam_get_external_match;
}

static void
launch_steam_provider_init(
	LaunchSteamProvider *self
){
	(void)self;
}

/**
 * launch_steam_provider_new:
 * @config: (nullable): the configuration (`providers.steam.root`)
 *
 * The "steam" provider: installed Steam games, read from Steam's files.
 * The item reference is the app id.
 *
 * Returns: (transfer full): the provider
 */
LaunchProvider *
launch_steam_provider_new(
	LaunchConfig *config
){
	return g_object_new(LAUNCH_TYPE_STEAM_PROVIDER, "config", config, NULL);
}
