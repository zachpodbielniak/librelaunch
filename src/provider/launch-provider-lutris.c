/* launch-provider-lutris.c - the Lutris library, read locally
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Lutris keeps its games in an SQLite database, pga.db (table `games`:
 * id, name, slug, runner, directory, installed, ...), opened here
 * read-only.  Art lives next to it: coverart/SLUG.jpg and
 * banners/SLUG.jpg.  The item reference is the Lutris game id; launching
 * asks Lutris (`lutris lutris:rungameid/ID`, the flatpak's when Lutris
 * is the flatpak), and the session follows processes running from the
 * game's directory.
 */

#include <string.h>
#include <sqlite3.h>

#include "librelaunch.h"

#define LUTRIS_FLATPAK_ID "net.lutris.Lutris"

/**
 * launch_lutris_get_database:
 * @config: the configuration
 *
 * Lutris's pga.db: `providers.lutris.database`, else the native
 * (~/.local/share/lutris) or the flatpak's location.
 *
 * Returns: (transfer full) (nullable): the path, or %NULL without Lutris
 */
gchar *
launch_lutris_get_database(
	LaunchConfig *config
){
	g_autofree gchar *native = NULL;
	g_autofree gchar *flatpak = NULL;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(config), NULL);
	if (config->providers.lutris_database != NULL && *config->providers.lutris_database != '\0')
		return launch_config_expand_path(config->providers.lutris_database);
	native = g_build_filename(g_get_user_data_dir(), "lutris", "pga.db", NULL);
	if (g_file_test(native, G_FILE_TEST_IS_REGULAR))
		return g_steal_pointer(&native);
	flatpak = g_build_filename(g_get_home_dir(), ".var", "app", LUTRIS_FLATPAK_ID, "data", "lutris", "pga.db", NULL);
	if (g_file_test(flatpak, G_FILE_TEST_IS_REGULAR))
		return g_steal_pointer(&flatpak);
	return NULL;
}

/* opens @path read-only; Lutris may be writing it at the same time */
static sqlite3 *
open_database(
	const gchar  *path,
	GError      **error
){
	g_autofree gchar *uri = NULL;
	g_autofree gchar *escaped = g_uri_escape_string(path, "/", FALSE);
	sqlite3 *db;

	uri = g_strdup_printf("file:%s?mode=ro", escaped);
	db = NULL;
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

/* -- the provider -------------------------------------------------------- */

#define LAUNCH_TYPE_LUTRIS_PROVIDER (launch_lutris_provider_get_type ())
G_DECLARE_FINAL_TYPE(LaunchLutrisProvider, launch_lutris_provider, LAUNCH, LUTRIS_PROVIDER, LaunchProvider)

struct _LaunchLutrisProvider
{
	LaunchProvider parent_instance;
};

static void launch_lutris_provider_importer_init(LaunchImporterInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(LaunchLutrisProvider, launch_lutris_provider, LAUNCH_TYPE_PROVIDER,
                              G_IMPLEMENT_INTERFACE(LAUNCH_TYPE_IMPORTER, launch_lutris_provider_importer_init))

static const gchar *
lutris_get_id(
	LaunchProvider *self
){
	(void)self;
	return LAUNCH_PROVIDER_LUTRIS;
}

static const gchar *
lutris_get_name(
	LaunchProvider *self
){
	(void)self;
	return "Lutris";
}

static LaunchProviderCapabilities
lutris_get_capabilities(
	LaunchProvider *self
){
	(void)self;
	return LAUNCH_PROVIDER_CAN_LAUNCH | LAUNCH_PROVIDER_CAN_IMPORT | LAUNCH_PROVIDER_TRACKS_EXTERNAL;
}

static gboolean
lutris_is_available(
	LaunchProvider  *self,
	GError         **error
){
	g_autofree gchar *db = launch_lutris_get_database(launch_provider_get_config(self));

	if (db == NULL)
	{
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "no Lutris installation found");
		return FALSE;
	}
	return TRUE;
}

static LaunchCommand *
lutris_build_command(
	LaunchProvider  *self,
	LaunchItem      *item,
	LaunchProfile   *profile,
	GError         **error
){
	g_autofree gchar *db = NULL;
	g_autofree gchar *url = NULL;
	const gchar *id;
	const gchar *argv[5];

	(void)profile;
	id = launch_item_get_provider_ref(item);
	if (id == NULL || *id == '\0' || strspn(id, "0123456789") != strlen(id))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "\"%s\" is not a Lutris game id", id != NULL ? id : "");
		return NULL;
	}
	url = g_strdup_printf("lutris:rungameid/%s", id);
	db = launch_lutris_get_database(launch_provider_get_config(self));
	if (db != NULL && strstr(db, "/.var/app/" LUTRIS_FLATPAK_ID "/") != NULL)
	{
		argv[0] = "flatpak";
		argv[1] = "run";
		argv[2] = LUTRIS_FLATPAK_ID;
		argv[3] = url;
		argv[4] = NULL;
		return launch_command_new(argv);
	}
	argv[0] = "lutris";
	argv[1] = url;
	argv[2] = NULL;
	return launch_command_new(argv);
}

/* the game's install directory: its processes run from there */
static gchar *
lutris_get_external_match(
	LaunchProvider *self,
	LaunchItem     *item
){
	g_autofree gchar *path = NULL;
	sqlite3_stmt *stmt;
	sqlite3 *db;
	gchar *directory;

	path = launch_lutris_get_database(launch_provider_get_config(self));
	if (path == NULL)
		return NULL;
	db = open_database(path, NULL);
	if (db == NULL)
		return NULL;
	directory = NULL;
	if (sqlite3_prepare_v2(db, "SELECT directory FROM games WHERE id = ?", -1, &stmt, NULL) == SQLITE_OK)
	{
		sqlite3_bind_int64(stmt, 1, g_ascii_strtoll(launch_item_get_provider_ref(item), NULL, 10));
		if (sqlite3_step(stmt) == SQLITE_ROW && *column_text(stmt, 0) != '\0')
			directory = g_strdup(column_text(stmt, 0));
		sqlite3_finalize(stmt);
	}
	sqlite3_close(db);
	return directory;
}

/* @dir/@sub/@slug.EXT for the first existing extension */
static gchar *
art_path(
	const gchar *dir,
	const gchar *sub,
	const gchar *slug
){
	static const gchar *extensions[] = { "jpg", "png", "jpeg", NULL };
	guint i;

	for (i = 0; extensions[i] != NULL; i++)
	{
		g_autofree gchar *file = g_strdup_printf("%s.%s", slug, extensions[i]);
		g_autofree gchar *path = g_build_filename(dir, sub, file, NULL);

		if (g_file_test(path, G_FILE_TEST_IS_REGULAR))
			return g_steal_pointer(&path);
	}
	return NULL;
}

static GPtrArray *
lutris_scan(
	LaunchImporter  *importer,
	GCancellable    *cancellable,
	GError         **error
){
	g_autofree gchar *path = NULL;
	g_autofree gchar *data_dir = NULL;
	sqlite3_stmt *stmt;
	sqlite3 *db;
	GPtrArray *results;
	gint rc;

	results = g_ptr_array_new_with_free_func((GDestroyNotify)launch_scan_result_free);
	path = launch_lutris_get_database(launch_provider_get_config(LAUNCH_PROVIDER(importer)));
	if (path == NULL)
		return results;     /* no Lutris: nothing to import */
	db = open_database(path, error);
	if (db == NULL)
	{
		g_ptr_array_unref(results);
		return NULL;
	}
	data_dir = g_path_get_dirname(path);
	if (sqlite3_prepare_v2(db, "SELECT id, name, slug, runner FROM games WHERE installed = 1 ORDER BY id", -1, &stmt,
	                       NULL) != SQLITE_OK)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "%s: %s", path, sqlite3_errmsg(db));
		sqlite3_close(db);
		g_ptr_array_unref(results);
		return NULL;
	}
	while ((rc = sqlite3_step(stmt)) == SQLITE_ROW)
	{
		g_autofree gchar *id = g_strdup_printf("%" G_GINT64_FORMAT, (gint64)sqlite3_column_int64(stmt, 0));
		const gchar *name = column_text(stmt, 1);
		const gchar *slug = column_text(stmt, 2);
		LaunchScanResult *result;

		if (g_cancellable_is_cancelled(cancellable))
			break;
		if (*name == '\0')
			continue;
		/* a "linux" or "steam" runner game is still a game; Lutris runners are emulators too */
		result = launch_scan_result_new(id, name, LAUNCH_ITEM_KIND_GAME);
		if (*slug != '\0')
		{
			result->cover = art_path(data_dir, "coverart", slug);
			result->hero = art_path(data_dir, "banners", slug);
		}
		g_ptr_array_add(results, result);
	}
	sqlite3_finalize(stmt);
	sqlite3_close(db);
	if (g_cancellable_set_error_if_cancelled(cancellable, error))
	{
		g_ptr_array_unref(results);
		return NULL;
	}
	return results;
}

/* the database file */
static gchar **
lutris_watch_paths(
	LaunchImporter *importer
){
	gchar *path = launch_lutris_get_database(launch_provider_get_config(LAUNCH_PROVIDER(importer)));
	gchar **paths = g_new0(gchar *, 2);

	paths[0] = path;
	return paths;
}

static void
launch_lutris_provider_importer_init(
	LaunchImporterInterface *iface
){
	iface->scan = lutris_scan;
	iface->get_watch_paths = lutris_watch_paths;
}

static void
launch_lutris_provider_class_init(
	LaunchLutrisProviderClass *klass
){
	LaunchProviderClass *provider_class = LAUNCH_PROVIDER_CLASS(klass);

	provider_class->get_id = lutris_get_id;
	provider_class->get_name = lutris_get_name;
	provider_class->get_capabilities = lutris_get_capabilities;
	provider_class->is_available = lutris_is_available;
	provider_class->build_command = lutris_build_command;
	provider_class->get_external_match = lutris_get_external_match;
}

static void
launch_lutris_provider_init(
	LaunchLutrisProvider *self
){
	(void)self;
}

/**
 * launch_lutris_provider_new:
 * @config: (nullable): the configuration (`providers.lutris.database`)
 *
 * The "lutris" provider: games installed through Lutris.  The item
 * reference is the Lutris game id.
 *
 * Returns: (transfer full): the provider
 */
LaunchProvider *
launch_lutris_provider_new(
	LaunchConfig *config
){
	return g_object_new(LAUNCH_TYPE_LUTRIS_PROVIDER, "config", config, NULL);
}
