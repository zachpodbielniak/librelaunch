/* launch-provider-heroic.c - games installed through the Heroic Games Launcher
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Heroic installs Epic games (through legendary), GOG games (gogdl) and
 * Amazon games (nile), and keeps side-loaded apps.  Everything is read
 * from its configuration directory (~/.config/heroic, or the flatpak's),
 * never from the network:
 *
 *   legendaryConfig/legendary/installed.json   {APP: {title, install_path, is_dlc}}
 *   gog_store/installed.json                   {installed: [{appName, install_path, is_dlc}]}
 *   store_cache/gog_library.json               {games: [{app_name, title}]}  (titles)
 *   nile_config/nile/installed.json            [{id, path}]
 *   store_cache/nile_library.json              {library: [{app_name, title}]}  (titles)
 *   sideload_apps/library.json                 {games: [{app_name, title, folder_name}]}
 *
 * The item reference is "RUNNER:APP" (legendary, gog, nile, sideload).
 * Launching asks Heroic (`heroic --no-gui heroic://launch?appName=APP&runner=RUNNER`),
 * so its Wine/Proton settings, cloud saves and updates apply; the session
 * follows processes running from the install directory.
 */

#include <string.h>
#include <json-glib/json-glib.h>

#include "librelaunch.h"

#define HEROIC_FLATPAK_ID "com.heroicgameslauncher.hgl"

/**
 * launch_heroic_get_root:
 * @config: the configuration
 *
 * Heroic's configuration directory: `providers.heroic.root`, else the
 * native or the flatpak's.
 *
 * Returns: (transfer full) (nullable): the directory, or %NULL without Heroic
 */
gchar *
launch_heroic_get_root(
	LaunchConfig *config
){
	g_autofree gchar *native = NULL;
	g_autofree gchar *flatpak = NULL;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(config), NULL);
	if (config->providers.heroic_root != NULL && *config->providers.heroic_root != '\0')
		return launch_config_expand_path(config->providers.heroic_root);
	native = g_build_filename(g_get_user_config_dir(), "heroic", NULL);
	if (g_file_test(native, G_FILE_TEST_IS_DIR))
		return g_steal_pointer(&native);
	flatpak = g_build_filename(g_get_home_dir(), ".var", "app", HEROIC_FLATPAK_ID, "config", "heroic", NULL);
	if (g_file_test(flatpak, G_FILE_TEST_IS_DIR))
		return g_steal_pointer(&flatpak);
	return NULL;
}

/* a JSON file under the root, or NULL (missing or malformed: that store is skipped) */
static JsonNode *
load_json(
	const gchar *root,
	const gchar *relative
){
	g_autofree gchar *path = g_build_filename(root, relative, NULL);
	g_autoptr(JsonParser) parser = NULL;
	g_autoptr(GError) error = NULL;

	if (!g_file_test(path, G_FILE_TEST_IS_REGULAR))
		return NULL;
	parser = json_parser_new();
	if (!json_parser_load_from_file(parser, path, &error))
	{
		g_warning("heroic: %s: %s", path, error->message);
		return NULL;
	}
	return json_parser_steal_root(parser);
}

static const gchar *
member_string(
	JsonObject  *object,
	const gchar *name
){
	JsonNode *node = object != NULL ? json_object_get_member(object, name) : NULL;

	return node != NULL && JSON_NODE_HOLDS_VALUE(node) && json_node_get_value_type(node) == G_TYPE_STRING
	       ? json_node_get_string(node) : NULL;
}

/* app name -> title from a store cache ({KEY: [{app_name, title}]}) */
static void
read_titles(
	GHashTable  *titles,
	const gchar *root,
	const gchar *relative,
	const gchar *key
){
	g_autoptr(JsonNode) node = load_json(root, relative);
	JsonArray *games;
	guint i;

	if (node == NULL || !JSON_NODE_HOLDS_OBJECT(node) ||
	    !json_object_has_member(json_node_get_object(node), key) ||
	    !JSON_NODE_HOLDS_ARRAY(json_object_get_member(json_node_get_object(node), key)))
		return;
	games = json_object_get_array_member(json_node_get_object(node), key);
	for (i = 0; i < json_array_get_length(games); i++)
	{
		JsonNode *element = json_array_get_element(games, i);
		const gchar *app;
		const gchar *title;

		if (!JSON_NODE_HOLDS_OBJECT(element))
			continue;
		app = member_string(json_node_get_object(element), "app_name");
		title = member_string(json_node_get_object(element), "title");
		if (app != NULL && title != NULL)
			g_hash_table_replace(titles, g_strdup(app), g_strdup(title));
	}
}

typedef struct
{
	gchar *runner;
	gchar *app;
	gchar *title;
	gchar *install_path;
} HeroicGame;

static void
heroic_game_free(
	gpointer data
){
	HeroicGame *game = data;

	g_free(game->runner);
	g_free(game->app);
	g_free(game->title);
	g_free(game->install_path);
	g_free(game);
}

static void
add_game(
	GPtrArray   *games,
	const gchar *runner,
	const gchar *app,
	const gchar *title,
	const gchar *install_path
){
	HeroicGame *game;
	g_autofree gchar *fallback = NULL;

	if (app == NULL || *app == '\0')
		return;
	if (title == NULL || *title == '\0')
		title = fallback = install_path != NULL ? g_path_get_basename(install_path) : g_strdup(app);
	game = g_new0(HeroicGame, 1);
	game->runner = g_strdup(runner);
	game->app = g_strdup(app);
	game->title = g_strdup(title);
	game->install_path = g_strdup(install_path);
	g_ptr_array_add(games, game);
}

static gboolean
is_dlc(
	JsonObject *object
){
	JsonNode *node = json_object_get_member(object, "is_dlc");

	return node != NULL && JSON_NODE_HOLDS_VALUE(node) && json_node_get_value_type(node) == G_TYPE_BOOLEAN &&
	       json_node_get_boolean(node);
}

/* every installed game of every store, DLC left out */
static GPtrArray *
list_games(
	const gchar *root
){
	GPtrArray *games = g_ptr_array_new_with_free_func(heroic_game_free);
	g_autoptr(GHashTable) titles = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	g_autoptr(JsonNode) epic = NULL;
	g_autoptr(JsonNode) gog = NULL;
	g_autoptr(JsonNode) nile = NULL;
	g_autoptr(JsonNode) sideload = NULL;
	guint i;

	/* Epic: an object keyed by app name */
	epic = load_json(root, "legendaryConfig/legendary/installed.json");
	if (epic != NULL && JSON_NODE_HOLDS_OBJECT(epic))
	{
		JsonObject *object = json_node_get_object(epic);
		g_autoptr(GList) apps = json_object_get_members(object);
		GList *l;

		for (l = apps; l != NULL; l = l->next)
		{
			JsonNode *entry = json_object_get_member(object, l->data);

			if (!JSON_NODE_HOLDS_OBJECT(entry) || is_dlc(json_node_get_object(entry)))
				continue;
			add_game(games, "legendary", l->data, member_string(json_node_get_object(entry), "title"),
			         member_string(json_node_get_object(entry), "install_path"));
		}
	}

	/* GOG: a list; titles from the library cache (two places across versions) */
	read_titles(titles, root, "gog_store/library.json", "games");
	read_titles(titles, root, "store_cache/gog_library.json", "games");
	gog = load_json(root, "gog_store/installed.json");
	if (gog != NULL && JSON_NODE_HOLDS_OBJECT(gog) &&
	    json_object_has_member(json_node_get_object(gog), "installed") &&
	    JSON_NODE_HOLDS_ARRAY(json_object_get_member(json_node_get_object(gog), "installed")))
	{
		JsonArray *installed = json_object_get_array_member(json_node_get_object(gog), "installed");

		for (i = 0; i < json_array_get_length(installed); i++)
		{
			JsonNode *entry = json_array_get_element(installed, i);
			const gchar *app;

			if (!JSON_NODE_HOLDS_OBJECT(entry) || is_dlc(json_node_get_object(entry)))
				continue;
			app = member_string(json_node_get_object(entry), "appName");
			add_game(games, "gog", app, app != NULL ? g_hash_table_lookup(titles, app) : NULL,
			         member_string(json_node_get_object(entry), "install_path"));
		}
	}

	/* Amazon: a list of {id, path}; titles from its library cache */
	g_hash_table_remove_all(titles);
	read_titles(titles, root, "store_cache/nile_library.json", "library");
	nile = load_json(root, "nile_config/nile/installed.json");
	if (nile != NULL && JSON_NODE_HOLDS_ARRAY(nile))
	{
		JsonArray *installed = json_node_get_array(nile);

		for (i = 0; i < json_array_get_length(installed); i++)
		{
			JsonNode *entry = json_array_get_element(installed, i);
			const gchar *app;

			if (!JSON_NODE_HOLDS_OBJECT(entry))
				continue;
			app = member_string(json_node_get_object(entry), "id");
			add_game(games, "nile", app, app != NULL ? g_hash_table_lookup(titles, app) : NULL,
			         member_string(json_node_get_object(entry), "path"));
		}
	}

	/* side-loaded apps */
	sideload = load_json(root, "sideload_apps/library.json");
	if (sideload != NULL && JSON_NODE_HOLDS_OBJECT(sideload) &&
	    json_object_has_member(json_node_get_object(sideload), "games") &&
	    JSON_NODE_HOLDS_ARRAY(json_object_get_member(json_node_get_object(sideload), "games")))
	{
		JsonArray *list = json_object_get_array_member(json_node_get_object(sideload), "games");

		for (i = 0; i < json_array_get_length(list); i++)
		{
			JsonNode *entry = json_array_get_element(list, i);

			if (!JSON_NODE_HOLDS_OBJECT(entry))
				continue;
			add_game(games, "sideload", member_string(json_node_get_object(entry), "app_name"),
			         member_string(json_node_get_object(entry), "title"),
			         member_string(json_node_get_object(entry), "folder_name"));
		}
	}
	return games;
}

/* "RUNNER:APP" into its halves */
static gboolean
split_ref(
	const gchar  *ref,
	gchar       **runner,
	gchar       **app
){
	const gchar *colon = ref != NULL ? strchr(ref, ':') : NULL;

	if (colon == NULL || colon == ref || colon[1] == '\0')
		return FALSE;
	*runner = g_strndup(ref, (gsize)(colon - ref));
	*app = g_strdup(colon + 1);
	return TRUE;
}

/* -- the provider -------------------------------------------------------- */

#define LAUNCH_TYPE_HEROIC_PROVIDER (launch_heroic_provider_get_type ())
G_DECLARE_FINAL_TYPE(LaunchHeroicProvider, launch_heroic_provider, LAUNCH, HEROIC_PROVIDER, LaunchProvider)

struct _LaunchHeroicProvider
{
	LaunchProvider parent_instance;
};

static void launch_heroic_provider_importer_init(LaunchImporterInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(LaunchHeroicProvider, launch_heroic_provider, LAUNCH_TYPE_PROVIDER,
                              G_IMPLEMENT_INTERFACE(LAUNCH_TYPE_IMPORTER, launch_heroic_provider_importer_init))

static const gchar *
heroic_get_id(
	LaunchProvider *self
){
	(void)self;
	return LAUNCH_PROVIDER_HEROIC;
}

static const gchar *
heroic_get_name(
	LaunchProvider *self
){
	(void)self;
	return "Heroic";
}

static LaunchProviderCapabilities
heroic_get_capabilities(
	LaunchProvider *self
){
	(void)self;
	return LAUNCH_PROVIDER_CAN_LAUNCH | LAUNCH_PROVIDER_CAN_IMPORT | LAUNCH_PROVIDER_TRACKS_EXTERNAL;
}

static gboolean
heroic_is_available(
	LaunchProvider  *self,
	GError         **error
){
	g_autofree gchar *root = launch_heroic_get_root(launch_provider_get_config(self));

	if (root == NULL)
	{
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "no Heroic installation found");
		return FALSE;
	}
	return TRUE;
}

static LaunchCommand *
heroic_build_command(
	LaunchProvider  *self,
	LaunchItem      *item,
	LaunchProfile   *profile,
	GError         **error
){
	g_autofree gchar *root = NULL;
	g_autofree gchar *runner = NULL;
	g_autofree gchar *app = NULL;
	g_autofree gchar *escaped = NULL;
	g_autofree gchar *url = NULL;
	const gchar *argv[6];

	(void)profile;
	if (!split_ref(launch_item_get_provider_ref(item), &runner, &app))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "\"%s\" is not a Heroic RUNNER:APP reference",
		            launch_item_get_provider_ref(item));
		return NULL;
	}
	escaped = g_uri_escape_string(app, NULL, FALSE);
	url = g_strdup_printf("heroic://launch?appName=%s&runner=%s", escaped, runner);
	root = launch_heroic_get_root(launch_provider_get_config(self));
	if (root != NULL && strstr(root, "/.var/app/" HEROIC_FLATPAK_ID "/") != NULL)
	{
		argv[0] = "flatpak";
		argv[1] = "run";
		argv[2] = HEROIC_FLATPAK_ID;
		argv[3] = "--no-gui";
		argv[4] = url;
		argv[5] = NULL;
		return launch_command_new(argv);
	}
	argv[0] = "heroic";
	argv[1] = "--no-gui";
	argv[2] = url;
	argv[3] = NULL;
	return launch_command_new(argv);
}

/* the install directory: the game's processes run from there */
static gchar *
heroic_get_external_match(
	LaunchProvider *self,
	LaunchItem     *item
){
	g_autofree gchar *root = launch_heroic_get_root(launch_provider_get_config(self));
	g_autoptr(GPtrArray) games = NULL;
	guint i;

	if (root == NULL)
		return NULL;
	games = list_games(root);
	for (i = 0; i < games->len; i++)
	{
		HeroicGame *game = g_ptr_array_index(games, i);
		g_autofree gchar *ref = g_strdup_printf("%s:%s", game->runner, game->app);

		if (g_strcmp0(ref, launch_item_get_provider_ref(item)) == 0 && game->install_path != NULL &&
		    g_path_is_absolute(game->install_path))
			return g_strdup(game->install_path);
	}
	return NULL;
}

static GPtrArray *
heroic_scan(
	LaunchImporter  *importer,
	GCancellable    *cancellable,
	GError         **error
){
	g_autofree gchar *root = launch_heroic_get_root(launch_provider_get_config(LAUNCH_PROVIDER(importer)));
	g_autoptr(GPtrArray) games = NULL;
	GPtrArray *results = g_ptr_array_new_with_free_func((GDestroyNotify)launch_scan_result_free);
	guint i;

	if (root == NULL)
		return results;
	games = list_games(root);
	for (i = 0; i < games->len; i++)
	{
		HeroicGame *game = g_ptr_array_index(games, i);
		g_autofree gchar *ref = g_strdup_printf("%s:%s", game->runner, game->app);

		g_ptr_array_add(results, launch_scan_result_new(ref, game->title, LAUNCH_ITEM_KIND_GAME));
	}
	if (g_cancellable_set_error_if_cancelled(cancellable, error))
	{
		g_ptr_array_unref(results);
		return NULL;
	}
	return results;
}

/* the files that list installed games */
static gchar **
heroic_watch_paths(
	LaunchImporter *importer
){
	static const gchar * const files[] = {
		"legendaryConfig/legendary/installed.json", "gog_store/installed.json", "nile_config/nile/installed.json",
		"sideload_apps/library.json", NULL
	};
	g_autofree gchar *root = launch_heroic_get_root(launch_provider_get_config(LAUNCH_PROVIDER(importer)));
	GPtrArray *paths = g_ptr_array_new();
	guint i;

	for (i = 0; root != NULL && files[i] != NULL; i++)
		g_ptr_array_add(paths, g_build_filename(root, files[i], NULL));
	g_ptr_array_add(paths, NULL);
	return (gchar **)g_ptr_array_free(paths, FALSE);
}

static void
launch_heroic_provider_importer_init(
	LaunchImporterInterface *iface
){
	iface->scan = heroic_scan;
	iface->get_watch_paths = heroic_watch_paths;
}

static void
launch_heroic_provider_class_init(
	LaunchHeroicProviderClass *klass
){
	LaunchProviderClass *provider_class = LAUNCH_PROVIDER_CLASS(klass);

	provider_class->get_id = heroic_get_id;
	provider_class->get_name = heroic_get_name;
	provider_class->get_capabilities = heroic_get_capabilities;
	provider_class->is_available = heroic_is_available;
	provider_class->build_command = heroic_build_command;
	provider_class->get_external_match = heroic_get_external_match;
}

static void
launch_heroic_provider_init(
	LaunchHeroicProvider *self
){
	(void)self;
}

/**
 * launch_heroic_provider_new:
 * @config: (nullable): the configuration (`providers.heroic.root`)
 *
 * The "heroic" provider: Epic, GOG and Amazon games and side-loaded apps
 * installed through the Heroic Games Launcher.  The item reference is
 * "RUNNER:APP".
 *
 * Returns: (transfer full): the provider
 */
LaunchProvider *
launch_heroic_provider_new(
	LaunchConfig *config
){
	return g_object_new(LAUNCH_TYPE_HEROIC_PROVIDER, "config", config, NULL);
}
