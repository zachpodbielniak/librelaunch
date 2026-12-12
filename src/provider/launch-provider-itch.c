/* launch-provider-itch.c - games installed by the itch.io app
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The itch app (through its butler daemon) records installs in an SQLite
 * database, butler.db, opened here read-only:
 *
 *   caves              one install: id, game_id, verdict (JSON), install_location_id,
 *                      install_folder_name, custom_install_folder
 *   games              id, title, classification (game, tool, assets, ...), short_text
 *   install_locations  id, path
 *
 * A cave's verdict lists the launch candidates butler found
 * ({"basePath": DIR, "candidates": [{"path": "game.x86_64", "flavor": "linux"}]}).
 * The item reference is the cave id; launching runs the best candidate
 * directly (a native build first; a Windows .exe gets the default Wine
 * runner like any Windows program; .jar, LÖVE and HTML games through java,
 * love and the browser), so the itch app need not be running.  The
 * session follows processes running from the install directory.
 */

#include <string.h>
#include <sqlite3.h>
#include <json-glib/json-glib.h>

#include "librelaunch.h"

#define ITCH_FLATPAK_ID "io.itch.itch"

/**
 * launch_itch_get_database:
 * @config: the configuration
 *
 * butler.db: `providers.itch.database`, else the native or the flatpak's.
 *
 * Returns: (transfer full) (nullable): the path, or %NULL without the itch app
 */
gchar *
launch_itch_get_database(
	LaunchConfig *config
){
	g_autofree gchar *native = NULL;
	g_autofree gchar *flatpak = NULL;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(config), NULL);
	if (config->providers.itch_database != NULL && *config->providers.itch_database != '\0')
		return launch_config_expand_path(config->providers.itch_database);
	native = g_build_filename(g_get_user_config_dir(), "itch", "db", "butler.db", NULL);
	if (g_file_test(native, G_FILE_TEST_IS_REGULAR))
		return g_steal_pointer(&native);
	flatpak = g_build_filename(g_get_home_dir(), ".var", "app", ITCH_FLATPAK_ID, "config", "itch", "db", "butler.db",
	                           NULL);
	if (g_file_test(flatpak, G_FILE_TEST_IS_REGULAR))
		return g_steal_pointer(&flatpak);
	return NULL;
}

/* opens @path read-only; butler may be writing it at the same time */
static sqlite3 *
open_database(
	const gchar  *path,
	GError      **error
){
	g_autofree gchar *escaped = g_uri_escape_string(path, "/", FALSE);
	g_autofree gchar *uri = g_strdup_printf("file:%s?mode=ro", escaped);
	sqlite3 *db = NULL;

	if (sqlite3_open_v2(uri, &db, SQLITE_OPEN_READONLY | SQLITE_OPEN_URI, NULL) != SQLITE_OK)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "cannot open %s: %s", path,
		            db != NULL ? sqlite3_errmsg(db) : "out of memory");
		sqlite3_close(db);
		return NULL;
	}
	sqlite3_busy_timeout(db, 2000);
	return db;
}

static const gchar *
column_text(
	sqlite3_stmt *stmt,
	gint          column
){
	const unsigned char *text = sqlite3_column_text(stmt, column);

	return text != NULL ? (const gchar *)text : "";
}

typedef struct
{
	gchar          *cave;
	gchar          *title;
	gchar          *description;
	LaunchItemKind  kind;
	gchar          *base;      /* the install directory */
	gchar          *program;   /* the chosen candidate, absolute */
	gchar          *flavor;
} ItchCave;

static void
itch_cave_free(
	gpointer data
){
	ItchCave *cave = data;

	g_free(cave->cave);
	g_free(cave->title);
	g_free(cave->description);
	g_free(cave->base);
	g_free(cave->program);
	g_free(cave->flavor);
	g_free(cave);
}

/* how much a candidate flavor is preferred: lower first; -1 never */
static gint
flavor_rank(
	const gchar *flavor
){
	static const gchar * const order[] = { "linux", "script", "windows", "jar", "love", "html", NULL };
	guint i;

	for (i = 0; order[i] != NULL; i++)
	{
		if (g_strcmp0(flavor, order[i]) == 0)
			return (gint)i;
	}
	return -1;
}

/* the verdict's base path and best candidate */
static void
read_verdict(
	ItchCave    *cave,
	const gchar *verdict
){
	g_autoptr(JsonParser) parser = json_parser_new();
	JsonObject *object;
	JsonArray *candidates;
	gint best = -1;
	guint i;

	if (verdict == NULL || *verdict == '\0' || !json_parser_load_from_data(parser, verdict, -1, NULL) ||
	    !JSON_NODE_HOLDS_OBJECT(json_parser_get_root(parser)))
		return;
	object = json_node_get_object(json_parser_get_root(parser));
	if (json_object_has_member(object, "basePath") && *json_object_get_string_member_with_default(object, "basePath", "") != '\0')
	{
		g_free(cave->base);
		cave->base = g_strdup(json_object_get_string_member(object, "basePath"));
	}
	if (!json_object_has_member(object, "candidates") || !JSON_NODE_HOLDS_ARRAY(json_object_get_member(object, "candidates")))
		return;
	candidates = json_object_get_array_member(object, "candidates");
	for (i = 0; i < json_array_get_length(candidates); i++)
	{
		JsonNode *node = json_array_get_element(candidates, i);
		const gchar *flavor;
		const gchar *path;
		gint rank;

		if (!JSON_NODE_HOLDS_OBJECT(node))
			continue;
		flavor = json_object_get_string_member_with_default(json_node_get_object(node), "flavor", "");
		path = json_object_get_string_member_with_default(json_node_get_object(node), "path", "");
		rank = flavor_rank(flavor);
		if (rank < 0 || *path == '\0' || (best >= 0 && rank >= best))
			continue;
		best = rank;
		g_free(cave->program);
		g_free(cave->flavor);
		cave->program = g_path_is_absolute(path) || cave->base == NULL ? g_strdup(path)
		                                                                : g_build_filename(cave->base, path, NULL);
		cave->flavor = g_strdup(flavor);
	}
}

/* every installed cave that is something to run */
static GPtrArray *
list_caves(
	const gchar  *path,
	GError      **error
){
	GPtrArray *caves;
	sqlite3_stmt *stmt;
	sqlite3 *db;

	db = open_database(path, error);
	if (db == NULL)
		return NULL;
	if (sqlite3_prepare_v2(db,
	                       "SELECT c.id, g.title, g.classification, c.verdict, l.path, c.install_folder_name, "
	                       "       c.custom_install_folder, g.short_text "
	                       "FROM caves c JOIN games g ON g.id = c.game_id "
	                       "LEFT JOIN install_locations l ON l.id = c.install_location_id ORDER BY g.title",
	                       -1, &stmt, NULL) != SQLITE_OK)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "%s: %s", path, sqlite3_errmsg(db));
		sqlite3_close(db);
		return NULL;
	}
	caves = g_ptr_array_new_with_free_func(itch_cave_free);
	while (sqlite3_step(stmt) == SQLITE_ROW)
	{
		const gchar *classification = column_text(stmt, 2);
		ItchCave *cave;

		/* assets, soundtracks, books and comics are not launched */
		if (*classification != '\0' && g_strcmp0(classification, "game") != 0 &&
		    g_strcmp0(classification, "tool") != 0)
			continue;
		cave = g_new0(ItchCave, 1);
		cave->cave = g_strdup(column_text(stmt, 0));
		cave->title = g_strdup(column_text(stmt, 1));
		cave->kind = g_strcmp0(classification, "tool") == 0 ? LAUNCH_ITEM_KIND_TOOL : LAUNCH_ITEM_KIND_GAME;
		cave->description = g_strdup(column_text(stmt, 7));
		if (*column_text(stmt, 6) != '\0')
			cave->base = g_strdup(column_text(stmt, 6));
		else if (*column_text(stmt, 4) != '\0' && *column_text(stmt, 5) != '\0')
			cave->base = g_build_filename(column_text(stmt, 4), column_text(stmt, 5), NULL);
		read_verdict(cave, column_text(stmt, 3));
		if (*cave->cave == '\0' || *cave->title == '\0')
		{
			itch_cave_free(cave);
			continue;
		}
		g_ptr_array_add(caves, cave);
	}
	sqlite3_finalize(stmt);
	sqlite3_close(db);
	return caves;
}

static ItchCave *
find_cave(
	GPtrArray   *caves,
	const gchar *id
){
	guint i;

	for (i = 0; caves != NULL && i < caves->len; i++)
	{
		ItchCave *cave = g_ptr_array_index(caves, i);

		if (g_strcmp0(cave->cave, id) == 0)
			return cave;
	}
	return NULL;
}

/* -- the provider -------------------------------------------------------- */

#define LAUNCH_TYPE_ITCH_PROVIDER (launch_itch_provider_get_type ())
G_DECLARE_FINAL_TYPE(LaunchItchProvider, launch_itch_provider, LAUNCH, ITCH_PROVIDER, LaunchProvider)

struct _LaunchItchProvider
{
	LaunchProvider parent_instance;
};

static void launch_itch_provider_importer_init(LaunchImporterInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(LaunchItchProvider, launch_itch_provider, LAUNCH_TYPE_PROVIDER,
                              G_IMPLEMENT_INTERFACE(LAUNCH_TYPE_IMPORTER, launch_itch_provider_importer_init))

static const gchar *
itch_get_id(
	LaunchProvider *self
){
	(void)self;
	return LAUNCH_PROVIDER_ITCH;
}

static const gchar *
itch_get_name(
	LaunchProvider *self
){
	(void)self;
	return "itch.io";
}

static LaunchProviderCapabilities
itch_get_capabilities(
	LaunchProvider *self
){
	(void)self;
	return LAUNCH_PROVIDER_CAN_LAUNCH | LAUNCH_PROVIDER_CAN_IMPORT;
}

static gboolean
itch_is_available(
	LaunchProvider  *self,
	GError         **error
){
	g_autofree gchar *db = launch_itch_get_database(launch_provider_get_config(self));

	if (db == NULL)
	{
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "no itch app installation found");
		return FALSE;
	}
	return TRUE;
}

static LaunchCommand *
itch_build_command(
	LaunchProvider  *self,
	LaunchItem      *item,
	LaunchProfile   *profile,
	GError         **error
){
	g_autofree gchar *path = launch_itch_get_database(launch_provider_get_config(self));
	g_autoptr(GPtrArray) caves = NULL;
	g_autoptr(LaunchCommand) command = NULL;
	ItchCave *cave;
	const gchar *argv[4];

	(void)profile;
	if (path == NULL)
	{
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "no itch app installation found");
		return NULL;
	}
	caves = list_caves(path, error);
	if (caves == NULL)
		return NULL;
	cave = find_cave(caves, launch_item_get_provider_ref(item));
	if (cave == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "\"%s\" is no longer installed by itch",
		            launch_item_get_title(item));
		return NULL;
	}
	if (cave->program == NULL || !g_file_test(cave->program, G_FILE_TEST_EXISTS))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER,
		            "itch found nothing to launch for \"%s\" (open it once in the itch app)", cave->title);
		return NULL;
	}

	/* the flavor decides how it runs */
	if (g_strcmp0(cave->flavor, "jar") == 0)
	{
		argv[0] = "java";
		argv[1] = "-jar";
		argv[2] = cave->program;
		argv[3] = NULL;
	}
	else if (g_strcmp0(cave->flavor, "love") == 0)
	{
		argv[0] = "love";
		argv[1] = cave->program;
		argv[2] = NULL;
	}
	else if (g_strcmp0(cave->flavor, "html") == 0)
	{
		argv[0] = "xdg-open";
		argv[1] = cave->program;
		argv[2] = NULL;
	}
	else
	{
		/* native and scripts directly; a .exe gets the default Wine runner */
		argv[0] = cave->program;
		argv[1] = NULL;
	}
	command = launch_command_new(argv);
	if (cave->base != NULL)
		launch_command_set_cwd(command, cave->base);
	return g_steal_pointer(&command);
}

static GPtrArray *
itch_scan(
	LaunchImporter  *importer,
	GCancellable    *cancellable,
	GError         **error
){
	g_autofree gchar *path = launch_itch_get_database(launch_provider_get_config(LAUNCH_PROVIDER(importer)));
	g_autoptr(GPtrArray) caves = NULL;
	GPtrArray *results = g_ptr_array_new_with_free_func((GDestroyNotify)launch_scan_result_free);
	guint i;

	if (path == NULL)
		return results;
	caves = list_caves(path, error);
	if (caves == NULL)
	{
		g_ptr_array_unref(results);
		return NULL;
	}
	for (i = 0; i < caves->len; i++)
	{
		ItchCave *cave = g_ptr_array_index(caves, i);
		LaunchScanResult *result = launch_scan_result_new(cave->cave, cave->title, cave->kind);

		if (*cave->description != '\0')
			result->description = g_strdup(cave->description);
		g_ptr_array_add(results, result);
	}
	if (g_cancellable_set_error_if_cancelled(cancellable, error))
	{
		g_ptr_array_unref(results);
		return NULL;
	}
	return results;
}

/* the database (its write-ahead log changes too: watch the directory) */
static gchar **
itch_watch_paths(
	LaunchImporter *importer
){
	g_autofree gchar *path = launch_itch_get_database(launch_provider_get_config(LAUNCH_PROVIDER(importer)));
	gchar **paths = g_new0(gchar *, 2);

	if (path != NULL)
		paths[0] = g_path_get_dirname(path);
	return paths;
}

static void
launch_itch_provider_importer_init(
	LaunchImporterInterface *iface
){
	iface->scan = itch_scan;
	iface->get_watch_paths = itch_watch_paths;
}

static void
launch_itch_provider_class_init(
	LaunchItchProviderClass *klass
){
	LaunchProviderClass *provider_class = LAUNCH_PROVIDER_CLASS(klass);

	provider_class->get_id = itch_get_id;
	provider_class->get_name = itch_get_name;
	provider_class->get_capabilities = itch_get_capabilities;
	provider_class->is_available = itch_is_available;
	provider_class->build_command = itch_build_command;
}

static void
launch_itch_provider_init(
	LaunchItchProvider *self
){
	(void)self;
}

/**
 * launch_itch_provider_new:
 * @config: (nullable): the configuration (`providers.itch.database`)
 *
 * The "itch" provider: games and tools installed by the itch.io app.  The
 * item reference is the itch cave id.
 *
 * Returns: (transfer full): the provider
 */
LaunchProvider *
launch_itch_provider_new(
	LaunchConfig *config
){
	return g_object_new(LAUNCH_TYPE_ITCH_PROVIDER, "config", config, NULL);
}
