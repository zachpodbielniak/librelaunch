/* launch-store.c - the SQLite database (library-private)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include <errno.h>
#include <string.h>
#include "librelaunch.h"
#include "store/launch-store-private.h"

struct _LaunchStore
{
	GObject         parent_instance;

	gchar          *path;
	OrmEngine      *engine;
	OrmConnection  *connection;
	OrmTransaction *transaction;
	guint           transaction_depth;
	gint64          schema_version;
};

G_DEFINE_FINAL_TYPE(LaunchStore, launch_store, G_TYPE_OBJECT)

/* -- schema --------------------------------------------------------------- */

/*
 * Migration 1: the whole first schema.  Never edit a released migration;
 * add migration N+1 instead (orm-glib checksums each one).
 *
 * - items: one row per library entry; (provider, provider_ref) is unique
 *   when the reference is set, which is what a rescan merges on.
 * - profiles: launch configurations, list fields stored as JSON arrays.
 * - tags / item_tags, collections / collection_items: organization.
 * - notes, links, metadata, artwork: per-item records.
 * - sessions: launch history (written by the tracker).
 * - scan_state: per-provider bookkeeping.
 * - items_fts: full-text search over title, description, tags and notes,
 *   maintained by the library on every write.
 */
static const gchar migration_1_up[] =
	"CREATE TABLE items ("
	"  id TEXT PRIMARY KEY, title TEXT NOT NULL, sort_title TEXT NOT NULL,"
	"  kind TEXT NOT NULL DEFAULT 'app', provider TEXT NOT NULL, provider_ref TEXT NOT NULL DEFAULT '',"
	"  icon TEXT NOT NULL DEFAULT '', description TEXT NOT NULL DEFAULT '',"
	"  favorite INTEGER NOT NULL DEFAULT 0, hidden INTEGER NOT NULL DEFAULT 0,"
	"  rating INTEGER NOT NULL DEFAULT 0, status TEXT NOT NULL DEFAULT 'none',"
	"  added_at INTEGER NOT NULL, updated_at INTEGER NOT NULL, last_played INTEGER NOT NULL DEFAULT 0,"
	"  playtime INTEGER NOT NULL DEFAULT 0, launch_count INTEGER NOT NULL DEFAULT 0,"
	"  user_fields TEXT NOT NULL DEFAULT '', version INTEGER NOT NULL DEFAULT 1);"
	"CREATE UNIQUE INDEX items_provider_ref ON items(provider, provider_ref) WHERE provider_ref != '';"
	"CREATE INDEX items_sort ON items(sort_title);"
	"CREATE TABLE profiles ("
	"  id TEXT PRIMARY KEY, item_id TEXT NOT NULL REFERENCES items(id) ON DELETE CASCADE,"
	"  name TEXT NOT NULL, position INTEGER NOT NULL DEFAULT 0, is_default INTEGER NOT NULL DEFAULT 0,"
	"  command TEXT NOT NULL DEFAULT '', args TEXT NOT NULL DEFAULT '[]', working_dir TEXT NOT NULL DEFAULT '',"
	"  env TEXT NOT NULL DEFAULT '[]', wrappers TEXT NOT NULL DEFAULT '[]', runner TEXT NOT NULL DEFAULT '',"
	"  sandbox TEXT NOT NULL DEFAULT '', gpu TEXT NOT NULL DEFAULT '', pre_launch TEXT NOT NULL DEFAULT '',"
	"  post_exit TEXT NOT NULL DEFAULT '', via_item TEXT NOT NULL DEFAULT '',"
	"  provider_data TEXT NOT NULL DEFAULT '', version INTEGER NOT NULL DEFAULT 1);"
	"CREATE INDEX profiles_item ON profiles(item_id, position);"
	"CREATE TABLE tags ("
	"  id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE COLLATE NOCASE, color TEXT NOT NULL DEFAULT '');"
	"CREATE TABLE item_tags ("
	"  item_id TEXT NOT NULL REFERENCES items(id) ON DELETE CASCADE,"
	"  tag_id INTEGER NOT NULL REFERENCES tags(id) ON DELETE CASCADE, PRIMARY KEY(item_id, tag_id));"
	"CREATE INDEX item_tags_tag ON item_tags(tag_id);"
	"CREATE TABLE collections ("
	"  id TEXT PRIMARY KEY, name TEXT NOT NULL UNIQUE, description TEXT NOT NULL DEFAULT '',"
	"  icon TEXT NOT NULL DEFAULT '', query TEXT NOT NULL DEFAULT '', position INTEGER NOT NULL DEFAULT 0,"
	"  created_at INTEGER NOT NULL);"
	"CREATE TABLE collection_items ("
	"  collection_id TEXT NOT NULL REFERENCES collections(id) ON DELETE CASCADE,"
	"  item_id TEXT NOT NULL REFERENCES items(id) ON DELETE CASCADE,"
	"  position INTEGER NOT NULL DEFAULT 0, PRIMARY KEY(collection_id, item_id));"
	"CREATE TABLE notes ("
	"  id INTEGER PRIMARY KEY, item_id TEXT NOT NULL REFERENCES items(id) ON DELETE CASCADE,"
	"  text TEXT NOT NULL, created_at INTEGER NOT NULL, updated_at INTEGER NOT NULL);"
	"CREATE INDEX notes_item ON notes(item_id, created_at);"
	"CREATE TABLE links ("
	"  id INTEGER PRIMARY KEY, item_id TEXT NOT NULL REFERENCES items(id) ON DELETE CASCADE,"
	"  url TEXT NOT NULL, label TEXT NOT NULL DEFAULT '', kind TEXT NOT NULL DEFAULT 'other',"
	"  position INTEGER NOT NULL DEFAULT 0);"
	"CREATE INDEX links_item ON links(item_id, position);"
	"CREATE TABLE metadata ("
	"  item_id TEXT NOT NULL REFERENCES items(id) ON DELETE CASCADE, key TEXT NOT NULL,"
	"  value TEXT NOT NULL, source TEXT NOT NULL DEFAULT 'user', updated_at INTEGER NOT NULL,"
	"  PRIMARY KEY(item_id, key));"
	"CREATE TABLE artwork ("
	"  item_id TEXT NOT NULL REFERENCES items(id) ON DELETE CASCADE, kind TEXT NOT NULL,"
	"  path TEXT NOT NULL DEFAULT '', url TEXT NOT NULL DEFAULT '', source TEXT NOT NULL DEFAULT 'user',"
	"  updated_at INTEGER NOT NULL, PRIMARY KEY(item_id, kind));"
	"CREATE TABLE sessions ("
	"  id INTEGER PRIMARY KEY, item_id TEXT NOT NULL REFERENCES items(id) ON DELETE CASCADE,"
	"  profile_id TEXT NOT NULL DEFAULT '', started_at INTEGER NOT NULL, ended_at INTEGER NOT NULL DEFAULT 0,"
	"  exit_status INTEGER NOT NULL DEFAULT -1, scope TEXT NOT NULL DEFAULT '', pid INTEGER NOT NULL DEFAULT 0,"
	"  log_path TEXT NOT NULL DEFAULT '', host TEXT NOT NULL DEFAULT '');"
	"CREATE INDEX sessions_item ON sessions(item_id, started_at);"
	"CREATE TABLE scan_state ("
	"  provider TEXT PRIMARY KEY, last_scan INTEGER NOT NULL DEFAULT 0, data TEXT NOT NULL DEFAULT '');"
	"CREATE VIRTUAL TABLE items_fts USING fts5("
	"  item_id UNINDEXED, title, description, tags, notes, tokenize = 'unicode61 remove_diacritics 2');";

static const gchar migration_1_down[] =
	"DROP TABLE items_fts; DROP TABLE scan_state; DROP TABLE sessions; DROP TABLE artwork;"
	"DROP TABLE metadata; DROP TABLE links; DROP TABLE notes; DROP TABLE collection_items;"
	"DROP TABLE collections; DROP TABLE item_tags; DROP TABLE tags; DROP TABLE profiles; DROP TABLE items;";

/*
 * Migration 2: aliases.  One item can stand for the same title found by
 * several providers (library.merge_duplicates): each other provider's
 * reference points at the item.
 */
static const gchar migration_2_up[] =
	"CREATE TABLE item_aliases ("
	"  provider TEXT NOT NULL, provider_ref TEXT NOT NULL,"
	"  item_id TEXT NOT NULL REFERENCES items(id) ON DELETE CASCADE,"
	"  PRIMARY KEY(provider, provider_ref));"
	"CREATE INDEX item_aliases_item ON item_aliases(item_id);";

static const gchar migration_2_down[] =
	"DROP TABLE item_aliases;";

/*
 * Migration 3: save-game backups.  The archives live on disk
 * (`saves.dir`); this is their index, so listing and pruning need no
 * directory walk.  Deleting the item deletes its rows, not its files.
 */
static const gchar migration_3_up[] =
	"CREATE TABLE save_backups ("
	"  id INTEGER PRIMARY KEY AUTOINCREMENT,"
	"  item_id TEXT NOT NULL REFERENCES items(id) ON DELETE CASCADE,"
	"  path TEXT NOT NULL, created_at INTEGER NOT NULL, size INTEGER NOT NULL DEFAULT 0,"
	"  files INTEGER NOT NULL DEFAULT 0, format TEXT NOT NULL, reason TEXT NOT NULL DEFAULT 'manual',"
	"  fingerprint TEXT NOT NULL DEFAULT '');"
	"CREATE INDEX save_backups_item ON save_backups(item_id, created_at);";

static const gchar migration_3_down[] =
	"DROP TABLE save_backups;";

/*
 * Migration 4: media servers (Jellyfin, Plex, ...).  One row per server
 * you added; its items are ordinary rows of `items` whose provider is
 * the backend ("jellyfin") and whose reference starts with the server's
 * id ("1a2b3c4d:ITEM").  Tokens are never stored here: they live in the
 * secret store as `media-<id>`.
 */
static const gchar migration_4_up[] =
	"CREATE TABLE media_servers ("
	"  id TEXT PRIMARY KEY, backend TEXT NOT NULL, name TEXT NOT NULL, url TEXT NOT NULL,"
	"  user_id TEXT NOT NULL DEFAULT '', user_name TEXT NOT NULL DEFAULT '',"
	"  device_id TEXT NOT NULL DEFAULT '', machine_id TEXT NOT NULL DEFAULT '',"
	"  verify_tls INTEGER NOT NULL DEFAULT 1, enabled INTEGER NOT NULL DEFAULT 1,"
	"  last_sync INTEGER NOT NULL DEFAULT 0, added_at INTEGER NOT NULL);"
	"CREATE INDEX media_servers_backend ON media_servers(backend);";

static const gchar migration_4_down[] =
	"DROP TABLE media_servers;";

/*
 * Migration 5: a media server's libraries (Jellyfin views, Plex
 * sections), refreshed by every sync.  in_all_items is yours: whether the
 * library's items show in "All items"; a sync never changes it.  An
 * item's library is its `media_library` metadata.
 */
static const gchar migration_5_up[] =
	"CREATE TABLE media_libraries ("
	"  server_id TEXT NOT NULL REFERENCES media_servers(id) ON DELETE CASCADE,"
	"  id TEXT NOT NULL, name TEXT NOT NULL, kind TEXT NOT NULL DEFAULT 'other',"
	"  in_all_items INTEGER NOT NULL DEFAULT 1, position INTEGER NOT NULL DEFAULT 0,"
	"  PRIMARY KEY (server_id, id));";

static const gchar migration_5_down[] =
	"DROP TABLE media_libraries;";

/* applies every pending migration */
static gboolean
migrate(
	LaunchStore  *self,
	GError      **error
){
	g_autoptr(OrmMigrator) migrator = NULL;
	g_autoptr(GArray) applied = NULL;
	g_autoptr(GArray) pending = NULL;
	OrmMigration *migrations[LAUNCH_STORE_SCHEMA_VERSION];
	GError *cause;
	gboolean ok;
	guint i;

	migrations[0] = orm_migration_new(1, "initial library schema", migration_1_up, migration_1_down);
	migrations[1] = orm_migration_new(2, "item aliases (merged duplicates)", migration_2_up, migration_2_down);
	migrations[2] = orm_migration_new(3, "save-game backups", migration_3_up, migration_3_down);
	migrations[3] = orm_migration_new(4, "media servers", migration_4_up, migration_4_down);
	migrations[4] = orm_migration_new(5, "media libraries", migration_5_up, migration_5_down);

	cause = NULL;
	migrator = orm_migrator_new(self->connection, (OrmMigration * const *)migrations, G_N_ELEMENTS(migrations),
	                            &cause);
	ok = migrator != NULL && orm_migrator_up(migrator, 0, &cause) &&
	     orm_migrator_status(migrator, &applied, &pending, &cause);
	for (i = 0; i < G_N_ELEMENTS(migrations); i++)
		orm_migration_free(migrations[i]);
	if (!ok)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_STORE, "cannot bring the database %s up to date: %s",
		            self->path, cause != NULL ? cause->message : "unknown error");
		g_clear_error(&cause);
		return FALSE;
	}
	self->schema_version = applied->len > 0 ? g_array_index(applied, gint64, applied->len - 1) : 0;
	return TRUE;
}

/* -- GObject ---------------------------------------------------------------- */

static void
launch_store_dispose(
	GObject *object
){
	LaunchStore *self;

	self = LAUNCH_STORE(object);
	/* an abandoned transaction rolls back rather than half-commits */
	if (self->transaction != NULL)
		orm_transaction_rollback(self->transaction, NULL);
	g_clear_object(&self->transaction);
	g_clear_object(&self->connection);
	g_clear_object(&self->engine);
	G_OBJECT_CLASS(launch_store_parent_class)->dispose(object);
}

static void
launch_store_finalize(
	GObject *object
){
	g_free(LAUNCH_STORE(object)->path);
	G_OBJECT_CLASS(launch_store_parent_class)->finalize(object);
}

static void
launch_store_class_init(
	LaunchStoreClass *klass
){
	G_OBJECT_CLASS(klass)->dispose = launch_store_dispose;
	G_OBJECT_CLASS(klass)->finalize = launch_store_finalize;
}

static void
launch_store_init(
	LaunchStore *self
){
	(void)self;
}

/* restates an orm-glib failure as LAUNCH_ERROR_STORE (or CONFLICT) */
static void
store_error(
	GError      **error,
	GError       *cause,
	const gchar  *sql
){
	gint code;

	/* a uniqueness violation is a conflict the caller reports as such */
	code = cause != NULL && strstr(cause->message, "UNIQUE") != NULL ? LAUNCH_ERROR_CONFLICT : LAUNCH_ERROR_STORE;
	g_set_error(error, LAUNCH_ERROR, code, "database error: %s", cause != NULL ? cause->message : "unknown");
	g_debug("failing SQL: %s", sql);
	g_clear_error(&cause);
}

/* -- API ------------------------------------------------------------------------ */

/*
 * launch_store_open:
 *
 * Opens (creating) the database at @path, or ":memory:", enables WAL so a
 * CLI and the GUI can share it, and applies pending migrations.
 */
LaunchStore *
launch_store_open(
	const gchar  *path,
	GError      **error
){
	g_autoptr(LaunchStore) self = NULL;
	GError *cause;

	g_return_val_if_fail(path != NULL, NULL);

	if (strcmp(path, ":memory:") != 0)
	{
		g_autofree gchar *dir = g_path_get_dirname(path);

		if (g_mkdir_with_parents(dir, 0700) != 0)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot create %s: %s", dir, g_strerror(errno));
			return NULL;
		}
	}

	self = g_object_new(LAUNCH_TYPE_STORE, NULL);
	self->path = g_strdup(path);
	cause = NULL;
	self->engine = orm_engine_new_sqlite(path, &cause);
	if (self->engine != NULL)
		self->connection = orm_engine_connect(self->engine, &cause);
	if (self->connection == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_STORE, "cannot open the database %s: %s", path,
		            cause != NULL ? cause->message : "unknown error");
		g_clear_error(&cause);
		return NULL;
	}

	/* WAL: readers never block the writer; wait briefly on a busy lock
	 * instead of failing when another process writes */
	if (strcmp(path, ":memory:") != 0 &&
	    !orm_connection_execute(self->connection, "PRAGMA journal_mode = WAL", &cause))
	{
		store_error(error, cause, "PRAGMA journal_mode");
		return NULL;
	}
	orm_connection_execute(self->connection, "PRAGMA busy_timeout = 5000", NULL);
	orm_connection_execute(self->connection, "PRAGMA foreign_keys = ON", NULL);
	if (!migrate(self, error))
		return NULL;
	return g_steal_pointer(&self);
}

const gchar *
launch_store_get_path(
	LaunchStore *self
){
	g_return_val_if_fail(LAUNCH_IS_STORE(self), NULL);
	return self->path;
}

gint64
launch_store_get_schema_version(
	LaunchStore *self
){
	g_return_val_if_fail(LAUNCH_IS_STORE(self), 0);
	return self->schema_version;
}

/* collects the NULL-terminated OrmValue arguments (transfer full) */
static GList *
collect_params(
	va_list args
){
	GList *params;
	OrmValue *value;

	params = NULL;
	while ((value = va_arg(args, OrmValue *)) != NULL)
		params = g_list_prepend(params, value);
	return g_list_reverse(params);
}

/*
 * launch_store_exec:
 *
 * Runs a statement returning no rows.  The varargs are OrmValue
 * (transfer full), one per `?`, then NULL.
 */
gboolean
launch_store_exec(
	LaunchStore  *self,
	GError      **error,
	const gchar  *sql,
	...
){
	GList *params;
	GError *cause;
	gboolean ok;
	va_list args;

	g_return_val_if_fail(LAUNCH_IS_STORE(self), FALSE);

	va_start(args, sql);
	params = collect_params(args);
	va_end(args);

	/* execute, not query: a query result may only run its statement when
	 * stepped, and nobody steps the result of an INSERT */
	cause = NULL;
	ok = params != NULL ? orm_connection_execute_with_params(self->connection, sql, params, &cause)
	                    : orm_connection_execute(self->connection, sql, &cause);
	g_list_free_full(params, (GDestroyNotify)orm_value_free);
	if (!ok)
		store_error(error, cause, sql);
	return ok;
}

/*
 * launch_store_query:
 *
 * Runs a query; varargs as for launch_store_exec().
 */
OrmResult *
launch_store_query(
	LaunchStore  *self,
	GError      **error,
	const gchar  *sql,
	...
){
	OrmResult *result;
	GList *params;
	GError *cause;
	va_list args;

	g_return_val_if_fail(LAUNCH_IS_STORE(self), NULL);

	va_start(args, sql);
	params = collect_params(args);
	va_end(args);

	cause = NULL;
	result = orm_connection_query_prepared(self->connection, sql, params, &cause);
	g_list_free_full(params, (GDestroyNotify)orm_value_free);
	if (result == NULL)
		store_error(error, cause, sql);
	return result;
}

/* rows changed by the last statement */
gint
launch_store_changes(
	LaunchStore *self
){
	g_return_val_if_fail(LAUNCH_IS_STORE(self), 0);
	return orm_connection_get_changes(self->connection);
}

gint64
launch_store_last_insert_rowid(
	LaunchStore *self
){
	g_return_val_if_fail(LAUNCH_IS_STORE(self), 0);
	return orm_connection_get_last_insert_rowid(self->connection);
}

/*
 * launch_store_data_version:
 *
 * SQLite's `PRAGMA data_version`: it changes when another connection
 * (another librelaunch process) commits, so a long-running instance can
 * notice CLI edits and reload.
 */
gint64
launch_store_data_version(
	LaunchStore *self
){
	g_autoptr(OrmResult) result = NULL;
	gint64 version;

	g_return_val_if_fail(LAUNCH_IS_STORE(self), 0);
	result = launch_store_query(self, NULL, "PRAGMA data_version", NULL);
	version = 0;
	if (result != NULL && orm_result_next(result))
		version = orm_row_get_integer(orm_result_get_row(result), 0);
	return version;
}

/*
 * launch_store_begin:
 *
 * Starts a transaction; nested calls join the outer one and only the
 * outermost commit or rollback ends it.
 */
gboolean
launch_store_begin(
	LaunchStore  *self,
	GError      **error
){
	GError *cause;

	g_return_val_if_fail(LAUNCH_IS_STORE(self), FALSE);

	if (self->transaction_depth++ > 0)
		return TRUE;
	cause = NULL;
	self->transaction = orm_connection_begin_transaction(self->connection, &cause);
	if (self->transaction == NULL)
	{
		self->transaction_depth = 0;
		store_error(error, cause, "BEGIN");
		return FALSE;
	}
	return TRUE;
}

gboolean
launch_store_commit(
	LaunchStore  *self,
	GError      **error
){
	GError *cause;
	gboolean ok;

	g_return_val_if_fail(LAUNCH_IS_STORE(self), FALSE);
	g_return_val_if_fail(self->transaction_depth > 0, FALSE);

	if (--self->transaction_depth > 0)
		return TRUE;
	cause = NULL;
	ok = orm_transaction_commit(self->transaction, &cause);
	g_clear_object(&self->transaction);
	if (!ok)
		store_error(error, cause, "COMMIT");
	return ok;
}

/*
 * launch_store_rollback:
 *
 * Rolls the whole (outermost) transaction back, whatever the nesting.
 */
void
launch_store_rollback(
	LaunchStore *self
){
	g_return_if_fail(LAUNCH_IS_STORE(self));

	if (self->transaction_depth == 0)
		return;
	self->transaction_depth = 0;
	if (self->transaction != NULL)
		orm_transaction_rollback(self->transaction, NULL);
	g_clear_object(&self->transaction);
}
