/* launch-saves.c - save-game backup and restore
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Where a game keeps its saves comes from three places, merged:
 *
 *   1. the Ludusavi manifest (saves.manifest, or saves.manifest_url
 *      downloaded and cached, refreshed after saves.manifest_max_age_days),
 *      matched by Steam app id, else by normalised title;
 *   2. paths you add to an item (metadata "save_paths", one per line);
 *   3. the item's provider, for resolving the manifest's placeholders:
 *      Steam's library folder, install folder and Proton prefix; the wine
 *      provider's and a runner's prefix; Heroic's, Lutris's and Bottles's
 *      prefixes; a flatpak's ~/.var/app/ID data and config folders.
 *
 * A backup run is prepared on the main thread (everything that needs the
 * library and the configuration), done on a worker thread (the manifest,
 * globbing, fingerprints, archives), and recorded on the main thread
 * (rows, pruning, signals).  launch_saves_backup() does the same inline.
 *
 * Automation: saves.auto_backup backs up after a session ends and/or before
 * a launch (a launch hook), and saves.interval_hours runs the routine (every
 * item whose saves changed) in the primary instance.  Automatic backups use
 * the cached manifest only (they never wait on a download); manual runs,
 * the routine and `saves update-manifest` fetch it when missing or stale.
 */

#include <errno.h>
#include <string.h>
#include <sqlite3.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <yaml-glib.h>

#include "saves/launch-saves-private.h"
#include "info/launch-http-private.h"

/* how often the routine checks whether it is due */
#define ROUTINE_CHECK_SECONDS (15 * 60)

G_DEFINE_BOXED_TYPE(LaunchSaveResult, launch_save_result, launch_save_result_copy, launch_save_result_free)

/**
 * launch_save_result_copy:
 * @result: a #LaunchSaveResult
 *
 * Returns: (transfer full): an independent copy
 */
LaunchSaveResult *
launch_save_result_copy(
	const LaunchSaveResult *result
){
	LaunchSaveResult *copy;

	g_return_val_if_fail(result != NULL, NULL);
	copy = g_new0(LaunchSaveResult, 1);
	copy->item_id = g_strdup(result->item_id);
	copy->title = g_strdup(result->title);
	copy->status = result->status;
	copy->backup = result->backup != NULL ? launch_save_backup_copy(result->backup) : NULL;
	copy->message = g_strdup(result->message);
	return copy;
}

/**
 * launch_save_result_free:
 * @result: (nullable): a #LaunchSaveResult
 */
void
launch_save_result_free(
	LaunchSaveResult *result
){
	if (result == NULL)
		return;
	g_free(result->item_id);
	g_free(result->title);
	launch_save_backup_free(result->backup);
	g_free(result->message);
	g_free(result);
}

/**
 * launch_save_status_to_string:
 * @status: a #LaunchSaveStatus
 *
 * Returns: "created", "unchanged", "no-saves" or "failed"
 */
const gchar *
launch_save_status_to_string(
	LaunchSaveStatus status
){
	switch (status)
	{
	case LAUNCH_SAVE_CREATED: return "created";
	case LAUNCH_SAVE_UNCHANGED: return "unchanged";
	case LAUNCH_SAVE_NO_SAVES: return "no-saves";
	case LAUNCH_SAVE_FAILED:
	default: return "failed";
	}
}

struct _LaunchSaves
{
	GObject        parent_instance;

	LaunchConfig  *config;
	LaunchLibrary *library;
	LaunchService *service;
	guint          routine_source;
	gboolean       routine_running;
};

G_DEFINE_FINAL_TYPE(LaunchSaves, launch_saves, G_TYPE_OBJECT)

enum
{
	SIGNAL_BACKED_UP,
	SIGNAL_RESTORED,
	N_SIGNALS
};

static guint signals[N_SIGNALS];

/* -- where things are --------------------------------------------------------- */

/**
 * launch_saves_get_dir:
 * @self: a #LaunchSaves
 *
 * Returns: (transfer full): where backups are kept (`saves.dir`)
 */
gchar *
launch_saves_get_dir(
	LaunchSaves *self
){
	g_return_val_if_fail(LAUNCH_IS_SAVES(self), NULL);
	if (self->config->saves.dir != NULL && *self->config->saves.dir != '\0')
		return launch_config_expand_path(self->config->saves.dir);
	return g_build_filename(g_get_user_data_dir(), "librelaunch", "saves", NULL);
}

/* "Half-Life 2" -> "half-life-2" for a folder name */
static gchar *
slug(
	const gchar *title
){
	GString *out = g_string_new(NULL);
	const gchar *p;

	for (p = title != NULL ? title : ""; *p != '\0' && out->len < 48; p++)
	{
		if (g_ascii_isalnum(*p))
			g_string_append_c(out, g_ascii_tolower(*p));
		else if (out->len > 0 && out->str[out->len - 1] != '-')
			g_string_append_c(out, '-');
	}
	while (out->len > 0 && out->str[out->len - 1] == '-')
		g_string_truncate(out, out->len - 1);
	if (out->len == 0)
		g_string_append(out, "item");
	return g_string_free(out, FALSE);
}

/* -- the manifest ---------------------------------------------------------------- */

static gchar *
cached_manifest_path(void)
{
	return g_build_filename(g_get_user_cache_dir(), "librelaunch", "ludusavi-manifest.yaml", NULL);
}

/* downloads the manifest to the cache (ETag-aware); worker-thread safe */
static gboolean
download_manifest(
	const gchar   *url,
	const gchar   *target,
	GCancellable  *cancellable,
	GError       **error
){
	g_autoptr(SoupSession) session = launch_http_session_new();
	g_autoptr(SoupMessage) message = NULL;
	g_autoptr(GInputStream) input = NULL;
	g_autoptr(GFile) part = NULL;
	g_autoptr(GFileOutputStream) output = NULL;
	g_autofree gchar *part_path = g_strdup_printf("%s.part", target);
	g_autofree gchar *etag_path = g_strdup_printf("%s.etag", target);
	g_autofree gchar *etag = NULL;
	g_autofree gchar *dir = g_path_get_dirname(target);
	g_autoptr(GError) local = NULL;
	guint status;

	message = soup_message_new("GET", url);
	if (message == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "\"%s\" is not a URL", url);
		return FALSE;
	}
	if (g_file_test(target, G_FILE_TEST_IS_REGULAR) && g_file_get_contents(etag_path, &etag, NULL, NULL))
		soup_message_headers_append(soup_message_get_request_headers(message), "If-None-Match", g_strstrip(etag));
	input = soup_session_send(session, message, cancellable, &local);
	if (input == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NETWORK, "cannot download the save manifest: %s", local->message);
		return FALSE;
	}
	status = soup_message_get_status(message);
	if (status == 304)
	{
		/* not modified: the cached copy is fresh again */
		g_utime(target, NULL);
		return TRUE;
	}
	if (status != 200)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NETWORK, "cannot download the save manifest: HTTP %u", status);
		return FALSE;
	}
	if (g_mkdir_with_parents(dir, 0700) != 0)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot create %s", dir);
		return FALSE;
	}
	part = g_file_new_for_path(part_path);
	output = g_file_replace(part, NULL, FALSE, G_FILE_CREATE_PRIVATE, cancellable, error);
	if (output == NULL ||
	    g_output_stream_splice(G_OUTPUT_STREAM(output), input,
	                           G_OUTPUT_STREAM_SPLICE_CLOSE_SOURCE | G_OUTPUT_STREAM_SPLICE_CLOSE_TARGET, cancellable,
	                           error) < 0)
	{
		g_unlink(part_path);
		return FALSE;
	}
	if (g_rename(part_path, target) != 0)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot write %s: %s", target, g_strerror(errno));
		return FALSE;
	}
	{
		const gchar *new_etag = soup_message_headers_get_one(soup_message_get_response_headers(message), "ETag");

		if (new_etag != NULL)
			g_file_set_contents(etag_path, new_etag, -1, NULL);
	}
	return TRUE;
}

/* the manifest's URL ($LAUNCH_INFO_BASE_URL replaces it in tests) */
static gchar *
manifest_url(
	LaunchConfig *config
){
	const gchar *override = g_getenv("LAUNCH_INFO_BASE_URL");

	if (override != NULL && *override != '\0')
		return g_strdup_printf("%s/ludusavi/manifest.yaml", override);
	return g_strdup(config->saves.manifest_url);
}

/* the manifest path, downloading or refreshing it when allowed; worker-safe */
static gchar *
resolve_manifest(
	const gchar   *configured,
	const gchar   *url,
	gint           max_age_days,
	gboolean       download,
	gboolean       force,
	GCancellable  *cancellable,
	GError       **error
){
	g_autofree gchar *cached = NULL;
	g_autoptr(GError) local = NULL;
	GStatBuf st;
	gboolean exists;
	gboolean stale;

	if (configured != NULL && *configured != '\0')
	{
		if (!g_file_test(configured, G_FILE_TEST_IS_REGULAR))
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "saves.manifest %s does not exist", configured);
			return NULL;
		}
		return g_strdup(configured);
	}
	cached = cached_manifest_path();
	exists = g_stat(cached, &st) == 0;
	stale = !exists || force ||
	        (max_age_days > 0 && g_get_real_time() / G_USEC_PER_SEC - st.st_mtime > (gint64)max_age_days * 86400);
	if (stale && download && !download_manifest(url, cached, cancellable, &local))
	{
		/* offline: an old copy still beats none */
		if (!exists)
		{
			g_propagate_error(error, g_steal_pointer(&local));
			return NULL;
		}
		g_debug("saves: %s; using the cached manifest", local->message);
	}
	if (!g_file_test(cached, G_FILE_TEST_IS_REGULAR))
	{
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND,
		                    "no save manifest yet (run `librelaunch saves update-manifest`)");
		return NULL;
	}
	return g_steal_pointer(&cached);
}

/**
 * launch_saves_get_manifest:
 * @self: a #LaunchSaves
 * @download: whether a missing or stale manifest may be downloaded
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * Returns: (transfer full) (nullable): the Ludusavi manifest in use
 */
gchar *
launch_saves_get_manifest(
	LaunchSaves   *self,
	gboolean       download,
	GCancellable  *cancellable,
	GError       **error
){
	g_autofree gchar *configured = NULL;
	g_autofree gchar *url = NULL;

	g_return_val_if_fail(LAUNCH_IS_SAVES(self), NULL);
	configured = self->config->saves.manifest != NULL && *self->config->saves.manifest != '\0'
	             ? launch_config_expand_path(self->config->saves.manifest) : NULL;
	url = manifest_url(self->config);
	return resolve_manifest(configured, url, self->config->saves.manifest_max_age_days, download, FALSE, cancellable,
	                        error);
}

/**
 * launch_saves_update_manifest:
 * @self: a #LaunchSaves
 * @force: download even when the cached copy is fresh
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * Downloads `saves.manifest_url` into the cache.  A configured local
 * `saves.manifest` is left alone.
 *
 * Returns: %TRUE when a manifest is available afterwards
 */
gboolean
launch_saves_update_manifest(
	LaunchSaves   *self,
	gboolean       force,
	GCancellable  *cancellable,
	GError       **error
){
	g_autofree gchar *configured = NULL;
	g_autofree gchar *url = NULL;
	g_autofree gchar *path = NULL;

	g_return_val_if_fail(LAUNCH_IS_SAVES(self), FALSE);
	configured = self->config->saves.manifest != NULL && *self->config->saves.manifest != '\0'
	             ? launch_config_expand_path(self->config->saves.manifest) : NULL;
	url = manifest_url(self->config);
	path = resolve_manifest(configured, url, self->config->saves.manifest_max_age_days, TRUE, force, cancellable,
	                        error);
	return path != NULL;
}

/* -- per-item context (main thread) ------------------------------------------- */

/* the user folder inside a Wine prefix: steamuser, else the first real one */
static gchar *
prefix_user(
	const gchar *prefix
){
	g_autofree gchar *users = g_build_filename(prefix, "drive_c", "users", NULL);
	g_autofree gchar *steamuser = g_build_filename(users, "steamuser", NULL);
	g_autoptr(GDir) dir = NULL;
	const gchar *name;

	if (g_file_test(steamuser, G_FILE_TEST_IS_DIR))
		return g_strdup("steamuser");
	dir = g_dir_open(users, 0, NULL);
	while (dir != NULL && (name = g_dir_read_name(dir)) != NULL)
	{
		if (g_strcmp0(name, "Public") != 0)
			return g_strdup(name);
	}
	return g_strdup(g_get_user_name());
}

/* @path when it is a Wine prefix (it has drive_c), or its pfx/ (Proton) */
static gchar *
as_prefix(
	const gchar *path
){
	g_autofree gchar *drive = NULL;
	g_autofree gchar *pfx = NULL;

	if (path == NULL || *path == '\0')
		return NULL;
	drive = g_build_filename(path, "drive_c", NULL);
	if (g_file_test(drive, G_FILE_TEST_IS_DIR))
		return g_strdup(path);
	pfx = g_build_filename(path, "pfx", NULL);
	g_free(drive);
	drive = g_build_filename(pfx, "drive_c", NULL);
	return g_file_test(drive, G_FILE_TEST_IS_DIR) ? g_steal_pointer(&pfx) : NULL;
}

/* Steam: the library holding the app, its install folder and Proton prefix */
static void
steam_context(
	LaunchConfig *config,
	const gchar  *appid,
	SaveContext  *context
){
	g_autofree gchar *root = launch_steam_get_root(config);
	g_auto(GStrv) libraries = NULL;
	guint i;

	if (root == NULL)
		return;
	libraries = launch_steam_list_libraries(root);
	for (i = 0; libraries[i] != NULL; i++)
	{
		g_autofree gchar *file = g_strdup_printf("appmanifest_%s.acf", appid);
		g_autofree gchar *acf = g_build_filename(libraries[i], "steamapps", file, NULL);
		g_autoptr(GVariant) vdf = NULL;
		const gchar *installdir;

		if (!g_file_test(acf, G_FILE_TEST_IS_REGULAR))
			continue;
		vdf = launch_vdf_parse_file(acf, NULL);
		installdir = vdf != NULL ? launch_vdf_lookup_string(vdf, "AppState/installdir") : NULL;
		context->root = g_strdup(libraries[i]);
		if (installdir != NULL)
		{
			context->game = g_strdup(installdir);
			context->base = g_build_filename(libraries[i], "steamapps", "common", installdir, NULL);
		}
		{
			g_autofree gchar *compat = g_build_filename(libraries[i], "steamapps", "compatdata", appid, NULL);

			context->prefix = as_prefix(compat);
		}
		return;
	}
}

/* Heroic: GamesConfig/APP.json names the game's prefix */
static gchar *
heroic_prefix(
	LaunchConfig *config,
	const gchar  *ref
){
	g_autofree gchar *root = launch_heroic_get_root(config);
	const gchar *colon = ref != NULL ? strchr(ref, ':') : NULL;
	g_autofree gchar *file = NULL;
	g_autofree gchar *path = NULL;
	g_autoptr(JsonParser) parser = json_parser_new();
	JsonNode *game;

	if (root == NULL || colon == NULL)
		return NULL;
	file = g_strdup_printf("%s.json", colon + 1);
	path = g_build_filename(root, "GamesConfig", file, NULL);
	if (!json_parser_load_from_file(parser, path, NULL) || !JSON_NODE_HOLDS_OBJECT(json_parser_get_root(parser)))
		return NULL;
	game = json_object_get_member(json_node_get_object(json_parser_get_root(parser)), colon + 1);
	if (game == NULL || !JSON_NODE_HOLDS_OBJECT(game))
		return NULL;
	return as_prefix(json_object_get_string_member_with_default(json_node_get_object(game), "winePrefix", NULL));
}

/* Lutris: the game's YAML (games/CONFIGPATH.yml) has game.prefix */
static gchar *
lutris_prefix(
	LaunchConfig *config,
	const gchar  *ref
){
	g_autofree gchar *db_path = launch_lutris_get_database(config);
	g_autofree gchar *configpath = NULL;
	g_autofree gchar *escaped = NULL;
	g_autofree gchar *uri = NULL;
	sqlite3_stmt *stmt;
	sqlite3 *db = NULL;
	guint i;

	if (db_path == NULL)
		return NULL;
	escaped = g_uri_escape_string(db_path, "/", FALSE);
	uri = g_strdup_printf("file:%s?mode=ro", escaped);
	if (sqlite3_open_v2(uri, &db, SQLITE_OPEN_READONLY | SQLITE_OPEN_URI, NULL) == SQLITE_OK &&
	    sqlite3_prepare_v2(db, "SELECT configpath FROM games WHERE id = ?", -1, &stmt, NULL) == SQLITE_OK)
	{
		sqlite3_bind_int64(stmt, 1, g_ascii_strtoll(ref, NULL, 10));
		if (sqlite3_step(stmt) == SQLITE_ROW && sqlite3_column_text(stmt, 0) != NULL)
			configpath = g_strdup((const gchar *)sqlite3_column_text(stmt, 0));
		sqlite3_finalize(stmt);
	}
	sqlite3_close(db);
	if (configpath == NULL || *configpath == '\0' || strchr(configpath, '/') != NULL)
		return NULL;
	/* newer Lutris keeps game configs in ~/.config/lutris, older beside the database */
	for (i = 0; i < 2; i++)
	{
		g_autofree gchar *file = g_strdup_printf("%s.yml", configpath);
		g_autofree gchar *data_dir = g_path_get_dirname(db_path);
		g_autofree gchar *path = i == 0 ? g_build_filename(g_get_user_config_dir(), "lutris", "games", file, NULL)
		                                : g_build_filename(data_dir, "games", file, NULL);
		g_autoptr(YamlParser) parser = NULL;
		YamlNode *root;
		YamlNode *game;
		YamlNode *prefix;

		if (!g_file_test(path, G_FILE_TEST_IS_REGULAR))
			continue;
		parser = yaml_parser_new();
		if (!yaml_parser_load_from_file(parser, path, NULL) || (root = yaml_parser_get_root(parser)) == NULL ||
		    yaml_node_get_node_type(root) != YAML_NODE_MAPPING)
			continue;
		game = yaml_mapping_get_member(yaml_node_get_mapping(root), "game");
		if (game == NULL || yaml_node_get_node_type(game) != YAML_NODE_MAPPING)
			continue;
		prefix = yaml_mapping_get_member(yaml_node_get_mapping(game), "prefix");
		if (prefix != NULL && yaml_node_get_node_type(prefix) == YAML_NODE_SCALAR)
		{
			g_autofree gchar *expanded = launch_config_expand_path(yaml_node_get_scalar(prefix));

			return as_prefix(expanded);
		}
	}
	return NULL;
}

/*
 * fill_context:
 *
 * Where @item's placeholders resolve: the user's folders, and from its
 * provider the install location and Wine prefix.
 */
static void
fill_context(
	LaunchSaves *self,
	LaunchItem  *item,
	SaveContext *context
){
	const gchar *provider = launch_item_get_provider(item);
	const gchar *ref = launch_item_get_provider_ref(item);
	g_autoptr(LaunchProfile) profile = launch_library_get_default_profile(self->library, launch_item_get_id(item));
	LaunchProvider *p;

	memset(context, 0, sizeof(*context));
	context->home = g_strdup(g_get_home_dir());
	context->xdg_data = g_strdup(g_get_user_data_dir());
	context->xdg_config = g_strdup(g_get_user_config_dir());
	context->user_name = g_strdup(g_get_user_name());

	if (g_strcmp0(provider, LAUNCH_PROVIDER_STEAM) == 0)
		steam_context(self->config, ref, context);
	else if (g_strcmp0(provider, LAUNCH_PROVIDER_FLATPAK) == 0)
	{
		/* a flatpak's XDG folders are under ~/.var/app/ID */
		const gchar *colon = strchr(ref, ':');
		const gchar *app = colon != NULL ? colon + 1 : ref;

		g_free(context->xdg_data);
		g_free(context->xdg_config);
		context->xdg_data = g_build_filename(context->home, ".var", "app", app, "data", NULL);
		context->xdg_config = g_build_filename(context->home, ".var", "app", app, "config", NULL);
	}
	else if (g_strcmp0(provider, LAUNCH_PROVIDER_WINE) == 0)
	{
		g_autofree gchar *exe = launch_config_expand_path(ref);

		context->base = g_path_get_dirname(exe);
	}
	else if (g_strcmp0(provider, LAUNCH_PROVIDER_HEROIC) == 0)
		context->prefix = heroic_prefix(self->config, ref);
	else if (g_strcmp0(provider, LAUNCH_PROVIDER_LUTRIS) == 0)
		context->prefix = lutris_prefix(self->config, ref);
	else if (g_strcmp0(provider, LAUNCH_PROVIDER_BOTTLES) == 0)
	{
		g_autofree gchar *root = launch_bottles_get_root(self->config);
		const gchar *colon = strchr(ref, ':');

		if (root != NULL && colon != NULL)
		{
			g_autofree gchar *bottle = g_strndup(ref, (gsize)(colon - ref));
			g_autofree gchar *path = g_build_filename(root, bottle, NULL);

			context->prefix = as_prefix(path);
		}
	}

	/* the install folder: what the provider tracks, or where the command runs */
	p = launch_provider_registry_lookup(launch_service_get_providers(self->service), provider);
	if (context->base == NULL && p != NULL)
	{
		g_autofree gchar *match = launch_provider_get_external_match(p, item);

		if (match != NULL && g_path_is_absolute(match) && g_file_test(match, G_FILE_TEST_IS_DIR))
			context->base = g_steal_pointer(&match);
	}
	if (context->base == NULL && g_strcmp0(provider, LAUNCH_PROVIDER_STEAM) != 0)
	{
		g_autoptr(LaunchCommand) command = launch_service_build_command(self->service, item, NULL, NULL);
		const gchar *cwd = command != NULL ? launch_command_get_cwd(command) : NULL;

		if (cwd != NULL && *cwd != '\0' && g_strcmp0(cwd, context->home) != 0)
			context->base = g_strdup(cwd);
	}
	if (context->base != NULL && context->game == NULL)
	{
		context->game = g_path_get_basename(context->base);
		context->root = g_path_get_dirname(context->base);
	}

	/* a runner in the profile has the item's own prefix */
	if (context->prefix == NULL && profile != NULL && *launch_profile_get_runner(profile) != '\0')
	{
		g_autofree gchar *prefix = launch_runner_get_prefix(self->config, item);

		context->prefix = as_prefix(prefix);
	}
	if (context->prefix == NULL && g_strcmp0(provider, LAUNCH_PROVIDER_WINE) == 0)
	{
		g_autofree gchar *prefix = launch_runner_get_prefix(self->config, item);

		context->prefix = as_prefix(prefix);
	}
	if (context->prefix != NULL)
		context->prefix_user = prefix_user(context->prefix);
}

/* -- user paths ------------------------------------------------------------- */

/**
 * launch_saves_get_user_paths:
 * @self: a #LaunchSaves
 * @item: an item
 *
 * Returns: (transfer full) (array zero-terminated=1): the save paths
 *   added to @item by hand (globs and placeholders allowed)
 */
gchar **
launch_saves_get_user_paths(
	LaunchSaves *self,
	LaunchItem  *item
){
	g_autofree gchar *value = NULL;

	g_return_val_if_fail(LAUNCH_IS_SAVES(self), NULL);
	value = launch_library_get_metadata(self->library, launch_item_get_id(item), "save_paths");
	if (value == NULL || *value == '\0')
		return g_new0(gchar *, 1);
	return g_strsplit(value, "\n", -1);
}

static gboolean
set_user_paths(
	LaunchSaves          *self,
	LaunchItem           *item,
	const gchar * const  *paths,
	GError              **error
){
	g_autofree gchar *joined = g_strjoinv("\n", (gchar **)paths);

	return launch_library_set_metadata(self->library, launch_item_get_id(item), "save_paths",
	                                   *joined != '\0' ? joined : NULL, "user", error);
}

/**
 * launch_saves_add_user_path:
 * @self: a #LaunchSaves
 * @item: an item
 * @path: a file or folder (`~/`, globs and manifest placeholders allowed)
 * @error: return location for a #GError
 *
 * Returns: %TRUE when added (or already there)
 */
gboolean
launch_saves_add_user_path(
	LaunchSaves  *self,
	LaunchItem   *item,
	const gchar  *path,
	GError      **error
){
	g_auto(GStrv) paths = NULL;
	g_autoptr(GPtrArray) next = g_ptr_array_new_with_free_func(g_free);
	g_autofree gchar *expanded = NULL;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_SAVES(self), FALSE);
	if (path == NULL || *path == '\0' || strchr(path, '\n') != NULL)
	{
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "a save path is one line");
		return FALSE;
	}
	expanded = g_str_has_prefix(path, "~/") || g_path_is_absolute(path) || path[0] == '<'
	           ? g_strdup(path) : NULL;
	if (expanded == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "\"%s\" is not an absolute path, ~/ or <placeholder>", path);
		return FALSE;
	}
	paths = launch_saves_get_user_paths(self, item);
	for (i = 0; paths[i] != NULL; i++)
	{
		if (g_strcmp0(paths[i], path) == 0)
			return TRUE;
		g_ptr_array_add(next, g_strdup(paths[i]));
	}
	g_ptr_array_add(next, g_strdup(path));
	g_ptr_array_add(next, NULL);
	return set_user_paths(self, item, (const gchar * const *)next->pdata, error);
}

/**
 * launch_saves_remove_user_path:
 * @self: a #LaunchSaves
 * @item: an item
 * @path: a path added with launch_saves_add_user_path()
 * @error: return location for a #GError
 *
 * Returns: %TRUE when it is gone
 */
gboolean
launch_saves_remove_user_path(
	LaunchSaves  *self,
	LaunchItem   *item,
	const gchar  *path,
	GError      **error
){
	g_auto(GStrv) paths = NULL;
	g_autoptr(GPtrArray) next = g_ptr_array_new_with_free_func(g_free);
	guint i;

	g_return_val_if_fail(LAUNCH_IS_SAVES(self), FALSE);
	paths = launch_saves_get_user_paths(self, item);
	for (i = 0; paths[i] != NULL; i++)
	{
		if (g_strcmp0(paths[i], path) != 0)
			g_ptr_array_add(next, g_strdup(paths[i]));
	}
	g_ptr_array_add(next, NULL);
	return set_user_paths(self, item, (const gchar * const *)next->pdata, error);
}

/* -- a job (prepared on the main thread, run anywhere) --------------------------- */

typedef struct
{
	gchar        *item_id;
	gchar        *title;
	gint64        steam_id;
	gchar       **user_paths;
	SaveContext   context;
	gchar        *last_fingerprint;
	gchar        *archive;        /* where the backup goes */
	/* results */
	GPtrArray    *paths;
	gchar        *fingerprint;
	guint         files;
	LaunchSaveStatus status;
	gchar        *message;
} Job;

static void
job_free(
	gpointer data
){
	Job *job = data;

	g_free(job->item_id);
	g_free(job->title);
	g_strfreev(job->user_paths);
	launch_save_context_clear(&job->context);
	g_free(job->last_fingerprint);
	g_free(job->archive);
	if (job->paths != NULL)
		g_ptr_array_unref(job->paths);
	g_free(job->fingerprint);
	g_free(job->message);
	g_free(job);
}

typedef struct
{
	GPtrArray        *jobs;         /* Job */
	gchar            *manifest;     /* configured local path, or NULL */
	gchar            *manifest_url;
	gint              max_age;
	gboolean          include_config;
	gboolean          write;        /* FALSE: only locate */
	gboolean          download;     /* may fetch a missing or stale manifest */
	gchar            *format;
	gint              level;
	gchar            *reason;
	LaunchSavesFlags  flags;
} Run;

static void
run_free(
	gpointer data
){
	Run *run = data;

	g_ptr_array_unref(run->jobs);
	g_free(run->manifest);
	g_free(run->manifest_url);
	g_free(run->format);
	g_free(run->reason);
	g_free(run);
}

static const gchar *
run_reason_of(
	const gchar *reason
){
	return reason != NULL ? reason : "manual";
}

static Run *
prepare(
	LaunchSaves      *self,
	GPtrArray        *items,
	const gchar      *reason,
	LaunchSavesFlags  flags,
	gboolean          write
){
	Run *run = g_new0(Run, 1);
	g_autofree gchar *dir = launch_saves_get_dir(self);
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	g_autofree gchar *seconds = g_date_time_format(now, "%Y%m%d-%H%M%S");
	/* microseconds too: a newer backup never takes a pruned older one's name */
	g_autofree gchar *stamp = g_strdup_printf("%s-%06d", seconds, g_date_time_get_microsecond(now));
	guint i;

	run->jobs = g_ptr_array_new_with_free_func(job_free);
	run->manifest = self->config->saves.manifest != NULL && *self->config->saves.manifest != '\0'
	                ? launch_config_expand_path(self->config->saves.manifest) : NULL;
	run->manifest_url = manifest_url(self->config);
	run->max_age = self->config->saves.manifest_max_age_days;
	run->include_config = self->config->saves.include_config;
	run->write = write;
	/* automatic runs never wait on the network: they use the cached manifest */
	run->download = g_strcmp0(run_reason_of(reason), "after-exit") != 0 &&
	                g_strcmp0(run_reason_of(reason), "before-launch") != 0;
	run->format = g_strdup(launch_save_format_extension(self->config->saves.format));
	run->level = self->config->saves.compression_level;
	run->reason = g_strdup(reason != NULL ? reason : "manual");
	run->flags = flags;
	for (i = 0; i < items->len; i++)
	{
		LaunchItem *item = g_ptr_array_index(items, i);
		g_autoptr(GPtrArray) backups = launch_library_list_save_backups(self->library, launch_item_get_id(item));
		g_autofree gchar *folder = NULL;
		g_autofree gchar *name = NULL;
		g_autofree gchar *title_slug = slug(launch_item_get_title(item));
		Job *job = g_new0(Job, 1);

		job->item_id = g_strdup(launch_item_get_id(item));
		job->title = g_strdup(launch_item_get_title(item));
		if (g_strcmp0(launch_item_get_provider(item), LAUNCH_PROVIDER_STEAM) == 0)
			job->steam_id = g_ascii_strtoll(launch_item_get_provider_ref(item), NULL, 10);
		job->user_paths = launch_saves_get_user_paths(self, item);
		fill_context(self, item, &job->context);
		if (backups->len > 0)
			job->last_fingerprint = g_strdup(((LaunchSaveBackup *)g_ptr_array_index(backups, 0))->fingerprint);
		folder = g_strdup_printf("%s-%.8s", title_slug, job->item_id);
		/* two backups in one microsecond get a suffix */
		name = g_strdup_printf("%s-%s.%s", stamp, run->reason, run->format);
		job->archive = g_build_filename(dir, folder, name, NULL);
		if (g_file_test(job->archive, G_FILE_TEST_EXISTS))
		{
			guint n;

			for (n = 2; g_file_test(job->archive, G_FILE_TEST_EXISTS); n++)
			{
				g_autofree gchar *again = g_strdup_printf("%s-%s-%u.%s", stamp, run->reason, n, run->format);

				g_free(job->archive);
				job->archive = g_build_filename(dir, folder, again, NULL);
			}
		}
		g_ptr_array_add(run->jobs, job);
	}
	return run;
}

/* the worker: the manifest once, then each job's paths and archive */
static void
execute(
	Run          *run,
	GCancellable *cancellable,
	GError      **error
){
	g_autoptr(GPtrArray) wanted = g_ptr_array_new_with_free_func(g_free);
	g_autoptr(GPtrArray) games = NULL;
	g_autofree gchar *manifest = NULL;
	g_autoptr(GError) manifest_error = NULL;
	guint i;
	guint j;

	/* the manifest is optional: hand-added paths still work without it */
	manifest = resolve_manifest(run->manifest, run->manifest_url, run->max_age, run->download, FALSE, cancellable,
	                            &manifest_error);
	for (i = 0; i < run->jobs->len; i++)
	{
		Job *job = g_ptr_array_index(run->jobs, i);
		SaveWanted *w = g_new0(SaveWanted, 1);

		w->title = job->title;
		w->steam_id = job->steam_id;
		g_ptr_array_add(wanted, w);
	}
	if (manifest != NULL)
		games = launch_save_manifest_find(manifest, wanted, &manifest_error);
	if (manifest_error != NULL)
		g_debug("saves: %s", manifest_error->message);

	for (i = 0; i < run->jobs->len; i++)
	{
		Job *job = g_ptr_array_index(run->jobs, i);
		SaveGame *game = games != NULL ? g_ptr_array_index(games, i) : NULL;
		g_autoptr(GError) local = NULL;

		if (g_cancellable_set_error_if_cancelled(cancellable, error))
			return;
		job->paths = g_ptr_array_new_with_free_func(g_free);
		for (j = 0; game != NULL && j < game->rules->len; j++)
		{
			SaveRule *rule = g_ptr_array_index(game->rules, j);
			gboolean wanted_tag = rule->save || (run->include_config && rule->config);
			gboolean windows_path = strstr(rule->pattern, "<win") != NULL;

			if (!wanted_tag)
				continue;
			/* a Windows rule in the prefix; a Linux or any-OS rule natively */
			if ((rule->os & SAVE_OS_WINDOWS) != 0 || windows_path)
				launch_save_expand(rule->pattern, &job->context, TRUE, job->paths);
			if (!windows_path && (rule->os == SAVE_OS_ANY || (rule->os & SAVE_OS_LINUX) != 0))
				launch_save_expand(rule->pattern, &job->context, FALSE, job->paths);
		}
		for (j = 0; job->user_paths[j] != NULL; j++)
		{
			const gchar *path = job->user_paths[j];
			g_autofree gchar *expanded = g_str_has_prefix(path, "~/")
			                             ? g_build_filename(job->context.home, path + 2, NULL) : g_strdup(path);

			launch_save_expand(expanded, &job->context, strstr(expanded, "<win") != NULL, job->paths);
		}
		launch_save_paths_normalize(job->paths);
		if (!run->write)
			continue;

		if (job->paths->len == 0)
		{
			job->status = LAUNCH_SAVE_NO_SAVES;
			job->message = g_strdup(game == NULL && job->user_paths[0] == NULL
			                        ? "no save location known (add one with `librelaunch saves path`)"
			                        : "no save files found");
			continue;
		}
		job->fingerprint = launch_save_fingerprint(job->paths, &job->files);
		if (job->files == 0)
		{
			job->status = LAUNCH_SAVE_NO_SAVES;
			job->message = g_strdup("the save folders are empty");
			continue;
		}
		if ((run->flags & LAUNCH_SAVES_ONLY_CHANGED) && g_strcmp0(job->fingerprint, job->last_fingerprint) == 0)
		{
			job->status = LAUNCH_SAVE_UNCHANGED;
			continue;
		}
		if (!launch_save_archive_write(job->archive, run->format, run->level, job->item_id, job->title, job->paths,
		                               &job->files, &local))
		{
			job->status = LAUNCH_SAVE_FAILED;
			job->message = g_strdup(local->message);
			continue;
		}
		job->status = LAUNCH_SAVE_CREATED;
	}
}

/* records what the worker made; prunes; the results */
static GPtrArray *
complete(
	LaunchSaves *self,
	Run         *run
){
	GPtrArray *results = g_ptr_array_new_with_free_func((GDestroyNotify)launch_save_result_free);
	guint i;

	for (i = 0; i < run->jobs->len; i++)
	{
		Job *job = g_ptr_array_index(run->jobs, i);
		LaunchSaveResult *result = g_new0(LaunchSaveResult, 1);

		result->item_id = g_strdup(job->item_id);
		result->title = g_strdup(job->title);
		result->status = job->status;
		result->message = g_strdup(job->message);
		if (job->status == LAUNCH_SAVE_CREATED)
		{
			g_autoptr(GError) error = NULL;
			LaunchSaveBackup *backup = g_new0(LaunchSaveBackup, 1);
			GStatBuf st;

			backup->item_id = g_strdup(job->item_id);
			backup->path = g_strdup(job->archive);
			backup->created = g_get_real_time() / G_USEC_PER_SEC;
			backup->size = g_stat(job->archive, &st) == 0 ? (gint64)st.st_size : 0;
			backup->files = (gint)job->files;
			backup->format = g_strdup(run->format);
			backup->reason = g_strdup(run->reason);
			backup->fingerprint = g_strdup(job->fingerprint);
			if (!launch_library_add_save_backup(self->library, backup, &error))
			{
				result->status = LAUNCH_SAVE_FAILED;
				result->message = g_strdup(error->message);
				launch_save_backup_free(backup);
			}
			else
			{
				result->backup = backup;
				g_signal_emit(self, signals[SIGNAL_BACKED_UP], 0, backup);
				launch_saves_prune(self, job->item_id, NULL);
			}
		}
		g_ptr_array_add(results, result);
	}
	return results;
}

/**
 * launch_saves_locate:
 * @self: a #LaunchSaves
 * @item: an item
 * @error: return location for a #GError
 *
 * The save files and folders of @item that exist now: the manifest's
 * (downloading it when needed) and those added by hand.
 *
 * Returns: (transfer container) (element-type utf8): the paths
 */
GPtrArray *
launch_saves_locate(
	LaunchSaves   *self,
	LaunchItem    *item,
	GError       **error
){
	g_autoptr(GPtrArray) items = g_ptr_array_new();
	Run *run;
	GPtrArray *paths;

	g_return_val_if_fail(LAUNCH_IS_SAVES(self), NULL);
	g_ptr_array_add(items, item);
	run = prepare(self, items, "locate", LAUNCH_SAVES_NONE, FALSE);
	execute(run, NULL, error);
	paths = ((Job *)g_ptr_array_index(run->jobs, 0))->paths;
	paths = paths != NULL ? g_ptr_array_ref(paths) : NULL;
	run_free(run);
	return paths;
}

/**
 * launch_saves_locate_items:
 * @self: a #LaunchSaves
 * @items: (element-type LaunchItem): any number of items
 * @error: return location for a #GError
 *
 * launch_saves_locate() for many items, reading the manifest once.
 *
 * Returns: (transfer container) (element-type GPtrArray): for each item,
 *   in order, a #GPtrArray of its save paths
 */
GPtrArray *
launch_saves_locate_items(
	LaunchSaves   *self,
	GPtrArray     *items,
	GError       **error
){
	GPtrArray *out;
	Run *run;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_SAVES(self), NULL);
	g_return_val_if_fail(items != NULL, NULL);
	run = prepare(self, items, "locate", LAUNCH_SAVES_NONE, FALSE);
	execute(run, NULL, error);
	out = g_ptr_array_new_with_free_func((GDestroyNotify)g_ptr_array_unref);
	for (i = 0; i < run->jobs->len; i++)
	{
		Job *job = g_ptr_array_index(run->jobs, i);

		g_ptr_array_add(out, job->paths != NULL ? g_ptr_array_ref(job->paths)
		                                        : g_ptr_array_new_with_free_func(g_free));
	}
	run_free(run);
	return out;
}

/**
 * launch_saves_backup:
 * @self: a #LaunchSaves
 * @items: (element-type LaunchItem): the items to back up (any number)
 * @reason: (nullable): why: "manual" (the default), "after-exit", ...
 * @flags: #LaunchSavesFlags
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * Backs up the saves of every item in @items, each in its own archive in
 * the `saves.format`, then prunes to `saves.keep`.  Blocks; see
 * launch_saves_backup_async().
 *
 * Returns: (transfer container) (element-type LaunchSaveResult): one
 *   result per item, or %NULL when cancelled
 */
GPtrArray *
launch_saves_backup(
	LaunchSaves       *self,
	GPtrArray         *items,
	const gchar       *reason,
	LaunchSavesFlags   flags,
	GCancellable      *cancellable,
	GError           **error
){
	Run *run;
	GPtrArray *results;

	g_return_val_if_fail(LAUNCH_IS_SAVES(self), NULL);
	g_return_val_if_fail(items != NULL, NULL);
	run = prepare(self, items, reason, flags, TRUE);
	execute(run, cancellable, error);
	results = error != NULL && *error != NULL ? NULL : complete(self, run);
	run_free(run);
	return results;
}

typedef struct
{
	LaunchSaves *self;
	Run         *run;
} AsyncData;

static void
async_data_free(
	gpointer data
){
	AsyncData *async = data;

	g_object_unref(async->self);
	if (async->run != NULL)
		run_free(async->run);
	g_free(async);
}

static void
backup_thread(
	GTask        *task,
	gpointer      source,
	gpointer      task_data,
	GCancellable *cancellable
){
	AsyncData *async = task_data;
	GError *error = NULL;

	(void)source;
	execute(async->run, cancellable, &error);
	if (error != NULL)
		g_task_return_error(task, error);
	else
		g_task_return_boolean(task, TRUE);
}

/**
 * launch_saves_backup_async:
 * @self: a #LaunchSaves
 * @items: (element-type LaunchItem): the items to back up
 * @reason: (nullable): why
 * @flags: #LaunchSavesFlags
 * @cancellable: (nullable): a #GCancellable
 * @callback: (scope async): called when done
 * @user_data: data for @callback
 *
 * launch_saves_backup() with the work on a worker thread.
 */
void
launch_saves_backup_async(
	LaunchSaves         *self,
	GPtrArray           *items,
	const gchar         *reason,
	LaunchSavesFlags     flags,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autoptr(GTask) task = NULL;
	AsyncData *async;

	g_return_if_fail(LAUNCH_IS_SAVES(self));
	task = g_task_new(self, cancellable, callback, user_data);
	async = g_new0(AsyncData, 1);
	async->self = g_object_ref(self);
	async->run = prepare(self, items, reason, flags, TRUE);
	g_task_set_task_data(task, async, async_data_free);
	g_task_run_in_thread(task, backup_thread);
}

/**
 * launch_saves_backup_finish:
 * @self: a #LaunchSaves
 * @result: the #GAsyncResult
 * @error: return location for a #GError
 *
 * Returns: (transfer container) (element-type LaunchSaveResult) (nullable):
 *   one result per item
 */
GPtrArray *
launch_saves_backup_finish(
	LaunchSaves   *self,
	GAsyncResult  *result,
	GError       **error
){
	AsyncData *async;

	g_return_val_if_fail(g_task_is_valid(result, self), NULL);
	if (!g_task_propagate_boolean(G_TASK(result), error))
		return NULL;
	async = g_task_get_task_data(G_TASK(result));
	return complete(self, async->run);
}

/**
 * launch_saves_locate_items_async:
 * @self: a #LaunchSaves
 * @items: (element-type LaunchItem): any number of items
 * @cancellable: (nullable): a #GCancellable
 * @callback: (scope async): called when done
 * @user_data: data for @callback
 *
 * launch_saves_locate_items() on a worker thread (the manifest is large).
 */
void
launch_saves_locate_items_async(
	LaunchSaves         *self,
	GPtrArray           *items,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autoptr(GTask) task = NULL;
	AsyncData *async;

	g_return_if_fail(LAUNCH_IS_SAVES(self));
	task = g_task_new(self, cancellable, callback, user_data);
	async = g_new0(AsyncData, 1);
	async->self = g_object_ref(self);
	async->run = prepare(self, items, "locate", LAUNCH_SAVES_NONE, FALSE);
	/* looking never downloads: the window asks often */
	async->run->download = FALSE;
	g_task_set_task_data(task, async, async_data_free);
	g_task_run_in_thread(task, backup_thread);
}

/**
 * launch_saves_locate_items_finish:
 * @self: a #LaunchSaves
 * @result: the #GAsyncResult
 * @error: return location for a #GError
 *
 * Returns: (transfer container) (element-type GPtrArray) (nullable): for
 *   each item, a #GPtrArray of its save paths
 */
GPtrArray *
launch_saves_locate_items_finish(
	LaunchSaves   *self,
	GAsyncResult  *result,
	GError       **error
){
	AsyncData *async;
	GPtrArray *out;
	guint i;

	g_return_val_if_fail(g_task_is_valid(result, self), NULL);
	if (!g_task_propagate_boolean(G_TASK(result), error))
		return NULL;
	async = g_task_get_task_data(G_TASK(result));
	out = g_ptr_array_new_with_free_func((GDestroyNotify)g_ptr_array_unref);
	for (i = 0; i < async->run->jobs->len; i++)
	{
		Job *job = g_ptr_array_index(async->run->jobs, i);

		g_ptr_array_add(out, job->paths != NULL ? g_ptr_array_ref(job->paths)
		                                        : g_ptr_array_new_with_free_func(g_free));
	}
	return out;
}

/* -- restore, prune, delete ---------------------------------------------------- */

/**
 * launch_saves_restore:
 * @self: a #LaunchSaves
 * @item: an item
 * @backup_id: the backup to restore, or 0 for the newest
 * @safety: back up the current saves first (reason "before-restore")
 * @restored: (out) (optional) (transfer container) (element-type utf8):
 *   the files written
 * @error: return location for a #GError
 *
 * Writes a backup's files back where they came from (under this user's
 * home when they came from a home folder).  Files the backup does not hold
 * are left alone.
 *
 * Returns: %TRUE when restored
 */
gboolean
launch_saves_restore(
	LaunchSaves   *self,
	LaunchItem    *item,
	gint64         backup_id,
	gboolean       safety,
	GPtrArray    **restored,
	GError       **error
){
	g_autoptr(LaunchSaveBackup) backup = NULL;
	g_autoptr(GPtrArray) files = g_ptr_array_new_with_free_func(g_free);

	g_return_val_if_fail(LAUNCH_IS_SAVES(self), FALSE);
	g_return_val_if_fail(LAUNCH_IS_ITEM(item), FALSE);
	if (backup_id > 0)
		backup = launch_library_get_save_backup(self->library, backup_id);
	else
	{
		g_autoptr(GPtrArray) all = launch_library_list_save_backups(self->library, launch_item_get_id(item));

		if (all->len > 0)
			backup = launch_save_backup_copy(g_ptr_array_index(all, 0));
	}
	if (backup == NULL || g_strcmp0(backup->item_id, launch_item_get_id(item)) != 0)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "\"%s\" has no such backup", launch_item_get_title(item));
		return FALSE;
	}
	if (!g_file_test(backup->path, G_FILE_TEST_IS_REGULAR))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "the backup %s is gone", backup->path);
		return FALSE;
	}
	/* check it reads before touching anything */
	if (!launch_save_archive_restore(backup->path, TRUE, NULL, error))
		return FALSE;
	if (safety)
	{
		g_autoptr(GPtrArray) items = g_ptr_array_new();
		g_autoptr(GPtrArray) results = NULL;
		LaunchSaveResult *result;

		g_ptr_array_add(items, item);
		results = launch_saves_backup(self, items, "before-restore", LAUNCH_SAVES_NONE, NULL, error);
		if (results == NULL)
			return FALSE;
		result = g_ptr_array_index(results, 0);
		if (result->status == LAUNCH_SAVE_FAILED)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "the safety backup failed, nothing restored: %s",
			            result->message);
			return FALSE;
		}
	}
	if (!launch_save_archive_restore(backup->path, FALSE, files, error))
		return FALSE;
	g_signal_emit(self, signals[SIGNAL_RESTORED], 0, backup);
	if (restored != NULL)
		*restored = g_steal_pointer(&files);
	return TRUE;
}

/**
 * launch_saves_delete_backup:
 * @self: a #LaunchSaves
 * @backup_id: a backup
 * @error: return location for a #GError
 *
 * Deletes a backup's archive and forgets it.
 *
 * Returns: %TRUE when it is gone
 */
gboolean
launch_saves_delete_backup(
	LaunchSaves  *self,
	gint64        backup_id,
	GError      **error
){
	g_autoptr(LaunchSaveBackup) backup = NULL;

	g_return_val_if_fail(LAUNCH_IS_SAVES(self), FALSE);
	backup = launch_library_get_save_backup(self->library, backup_id);
	if (backup == NULL)
		return TRUE;
	if (g_unlink(backup->path) != 0 && errno != ENOENT)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot delete %s: %s", backup->path, g_strerror(errno));
		return FALSE;
	}
	return launch_library_remove_save_backup(self->library, backup_id, error);
}

/**
 * launch_saves_prune:
 * @self: a #LaunchSaves
 * @item_id: (nullable): one item, or every item
 * @error: return location for a #GError
 *
 * Deletes the oldest backups beyond `saves.keep` per item.
 *
 * Returns: how many were deleted
 */
guint
launch_saves_prune(
	LaunchSaves  *self,
	const gchar  *item_id,
	GError      **error
){
	g_autoptr(GPtrArray) backups = NULL;
	g_autoptr(GHashTable) seen = g_hash_table_new(g_str_hash, g_str_equal);
	guint deleted = 0;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_SAVES(self), 0);
	if (self->config->saves.keep <= 0)
		return 0;
	backups = launch_library_list_save_backups(self->library, item_id);
	for (i = 0; i < backups->len; i++)
	{
		LaunchSaveBackup *backup = g_ptr_array_index(backups, i);
		guint count = GPOINTER_TO_UINT(g_hash_table_lookup(seen, backup->item_id)) + 1;

		g_hash_table_insert(seen, backup->item_id, GUINT_TO_POINTER(count));
		if (count <= (guint)self->config->saves.keep)
			continue;
		if (!launch_saves_delete_backup(self, backup->id, error))
			return deleted;
		deleted++;
	}
	return deleted;
}

/* -- automation ---------------------------------------------------------------- */

static gboolean
auto_mode(
	LaunchSaves *self,
	const gchar *when
){
	const gchar *mode = self->config->saves.auto_backup;

	return self->config->saves.enabled &&
	       (g_strcmp0(mode, when) == 0 || g_strcmp0(mode, "both") == 0);
}

static void
on_auto_backed_up(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) results = launch_saves_backup_finish(LAUNCH_SAVES(source), result, &error);
	guint i;

	(void)user_data;
	if (results == NULL)
	{
		g_warning("saves: %s", error->message);
		return;
	}
	for (i = 0; i < results->len; i++)
	{
		LaunchSaveResult *r = g_ptr_array_index(results, i);

		if (r->status == LAUNCH_SAVE_CREATED)
			g_message("saves: backed up %s (%d files)", r->title, r->backup->files);
		else if (r->status == LAUNCH_SAVE_FAILED)
			g_warning("saves: %s: %s", r->title, r->message);
	}
}

/* after a game exits: its saves, unless unchanged */
static void
on_session_ended(
	LaunchService *service,
	LaunchSession *session,
	gpointer       user_data
){
	LaunchSaves *self = user_data;
	g_autoptr(GPtrArray) items = g_ptr_array_new();

	(void)service;
	if (!auto_mode(self, "after-exit") || launch_session_get_item(session) == NULL)
		return;
	g_ptr_array_add(items, launch_session_get_item(session));
	launch_saves_backup_async(self, items, "after-exit",
	                          self->config->saves.only_changed ? LAUNCH_SAVES_ONLY_CHANGED : LAUNCH_SAVES_NONE, NULL,
	                          on_auto_backed_up, NULL);
}

/* before a launch: a synchronous backup, so the game starts from a known point */
static gboolean
before_launch(
	LaunchService  *service,
	LaunchItem     *item,
	LaunchCommand  *command,
	gpointer        user_data,
	GError        **error
){
	LaunchSaves *self = user_data;
	g_autoptr(GPtrArray) items = g_ptr_array_new();
	g_autoptr(GPtrArray) results = NULL;
	g_autoptr(GError) local = NULL;

	(void)service;
	(void)command;
	(void)error;
	if (!auto_mode(self, "before-launch"))
		return TRUE;
	g_ptr_array_add(items, item);
	results = launch_saves_backup(self, items, "before-launch",
	                              self->config->saves.only_changed ? LAUNCH_SAVES_ONLY_CHANGED : LAUNCH_SAVES_NONE, NULL,
	                              &local);
	/* a failed backup never stops the game */
	if (results == NULL)
		g_warning("saves: before launching %s: %s", launch_item_get_title(item), local->message);
	return TRUE;
}

static gchar *
routine_stamp_path(void)
{
	return g_build_filename(g_get_user_state_dir(), "librelaunch", "saves-routine", NULL);
}

static void
on_routine_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	LaunchSaves *self = LAUNCH_SAVES(source);
	g_autofree gchar *stamp = routine_stamp_path();
	g_autofree gchar *dir = g_path_get_dirname(stamp);
	g_autofree gchar *now = g_strdup_printf("%" G_GINT64_FORMAT "\n", g_get_real_time() / G_USEC_PER_SEC);

	self->routine_running = FALSE;
	on_auto_backed_up(source, result, user_data);
	g_mkdir_with_parents(dir, 0700);
	g_file_set_contents(stamp, now, -1, NULL);
}

/**
 * launch_saves_run_routine:
 * @self: a #LaunchSaves
 *
 * The scheduled routine, now: every item with saves, backed up when they
 * changed since its last backup (reason "scheduled"), on a worker thread.
 */
void
launch_saves_run_routine(
	LaunchSaves *self
){
	g_autoptr(GPtrArray) items = NULL;
	GListModel *model;
	guint i;

	g_return_if_fail(LAUNCH_IS_SAVES(self));
	if (self->routine_running || !self->config->saves.enabled)
		return;
	model = G_LIST_MODEL(self->library);
	items = g_ptr_array_new_with_free_func(g_object_unref);
	for (i = 0; i < g_list_model_get_n_items(model); i++)
		g_ptr_array_add(items, g_list_model_get_item(model, i));
	if (items->len == 0)
		return;
	self->routine_running = TRUE;
	launch_saves_backup_async(self, items, "scheduled", LAUNCH_SAVES_ONLY_CHANGED, NULL, on_routine_done, NULL);
}

/* due when saves.interval_hours passed since the last run (even across restarts) */
static gboolean
on_routine_check(
	gpointer user_data
){
	LaunchSaves *self = user_data;
	g_autofree gchar *stamp = routine_stamp_path();
	g_autofree gchar *text = NULL;
	gint64 last = 0;

	if (self->config->saves.interval_hours <= 0)
		return G_SOURCE_CONTINUE;
	if (g_file_get_contents(stamp, &text, NULL, NULL))
		last = g_ascii_strtoll(text, NULL, 10);
	else
	{
		/* never ran: the first run is one interval from now, not at start-up */
		g_autofree gchar *dir = g_path_get_dirname(stamp);
		g_autofree gchar *now = g_strdup_printf("%" G_GINT64_FORMAT "\n", g_get_real_time() / G_USEC_PER_SEC);

		g_mkdir_with_parents(dir, 0700);
		g_file_set_contents(stamp, now, -1, NULL);
		return G_SOURCE_CONTINUE;
	}
	if (g_get_real_time() / G_USEC_PER_SEC - last >= (gint64)self->config->saves.interval_hours * 3600)
		launch_saves_run_routine(self);
	return G_SOURCE_CONTINUE;
}

/**
 * launch_saves_set_scheduled:
 * @self: a #LaunchSaves
 * @scheduled: run the routine every `saves.interval_hours`
 *
 * The primary instance (the GTK window or `--daemon`) schedules the
 * routine; it checks every quarter of an hour whether a run is due, and
 * once at start.
 */
void
launch_saves_set_scheduled(
	LaunchSaves *self,
	gboolean     scheduled
){
	g_return_if_fail(LAUNCH_IS_SAVES(self));
	g_clear_handle_id(&self->routine_source, g_source_remove);
	if (!scheduled)
		return;
	self->routine_source = g_timeout_add_seconds(ROUTINE_CHECK_SECONDS, on_routine_check, self);
	on_routine_check(self);
}

/**
 * launch_saves_get_scheduled:
 * @self: a #LaunchSaves
 *
 * Returns: whether the routine is scheduled
 */
gboolean
launch_saves_get_scheduled(
	LaunchSaves *self
){
	g_return_val_if_fail(LAUNCH_IS_SAVES(self), FALSE);
	return self->routine_source != 0;
}

/* -- GObject -------------------------------------------------------------- */

static void
launch_saves_dispose(
	GObject *object
){
	LaunchSaves *self = LAUNCH_SAVES(object);

	g_clear_handle_id(&self->routine_source, g_source_remove);
	if (self->service != NULL)
	{
		g_signal_handlers_disconnect_by_data(self->service, self);
		launch_service_remove_launch_hook(self->service, before_launch, self);
	}
	g_clear_object(&self->service);
	g_clear_object(&self->library);
	g_clear_object(&self->config);
	G_OBJECT_CLASS(launch_saves_parent_class)->dispose(object);
}

static void
launch_saves_class_init(
	LaunchSavesClass *klass
){
	GObjectClass *object_class = G_OBJECT_CLASS(klass);

	object_class->dispose = launch_saves_dispose;

	/**
	 * LaunchSaves::backed-up:
	 * @self: the saves
	 * @backup: the new backup
	 */
	signals[SIGNAL_BACKED_UP] = g_signal_new("backed-up", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL,
	                                         NULL, G_TYPE_NONE, 1, LAUNCH_TYPE_SAVE_BACKUP);

	/**
	 * LaunchSaves::restored:
	 * @self: the saves
	 * @backup: the backup written back
	 */
	signals[SIGNAL_RESTORED] = g_signal_new("restored", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL,
	                                        NULL, G_TYPE_NONE, 1, LAUNCH_TYPE_SAVE_BACKUP);
}

static void
launch_saves_init(
	LaunchSaves *self
){
	(void)self;
}

/**
 * launch_saves_new:
 * @config: the configuration (`saves.*`)
 * @library: the library
 * @service: the service (its sessions drive the automatic backups)
 *
 * Returns: (transfer full): the save-game manager
 */
LaunchSaves *
launch_saves_new(
	LaunchConfig  *config,
	LaunchLibrary *library,
	LaunchService *service
){
	LaunchSaves *self;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(config), NULL);
	g_return_val_if_fail(LAUNCH_IS_LIBRARY(library), NULL);
	g_return_val_if_fail(LAUNCH_IS_SERVICE(service), NULL);
	self = g_object_new(LAUNCH_TYPE_SAVES, NULL);
	self->config = g_object_ref(config);
	self->library = g_object_ref(library);
	self->service = g_object_ref(service);
	g_signal_connect(service, "session-ended", G_CALLBACK(on_session_ended), self);
	launch_service_add_launch_hook(service, before_launch, self, NULL);
	return self;
}
