/* launch-library-saves.c - the index of save-game backups
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Rows of the save_backups table (schema migration 3).  LaunchSaves
 * writes the archives and records them here; listing, the latest backup
 * and pruning read it back.  Each change emits records-changed "saves".
 */

#include "store/launch-library-private.h"

#define BACKUP_COLUMNS "id, item_id, path, created_at, size, files, format, reason, fingerprint"

static LaunchSaveBackup *
backup_from_row(
	OrmRow *row
){
	LaunchSaveBackup *backup = g_new0(LaunchSaveBackup, 1);

	backup->id = orm_row_get_integer(row, 0);
	backup->item_id = g_strdup(orm_row_get_string(row, 1));
	backup->path = g_strdup(orm_row_get_string(row, 2));
	backup->created = orm_row_get_integer(row, 3);
	backup->size = orm_row_get_integer(row, 4);
	backup->files = (gint)orm_row_get_integer(row, 5);
	backup->format = g_strdup(orm_row_get_string(row, 6));
	backup->reason = g_strdup(orm_row_get_string(row, 7));
	backup->fingerprint = g_strdup(orm_row_get_string(row, 8));
	return backup;
}

/**
 * launch_library_add_save_backup:
 * @self: a #LaunchLibrary
 * @backup: the backup to record (its @id is ignored and set)
 * @error: return location for a #GError
 *
 * Returns: %TRUE when recorded
 */
gboolean
launch_library_add_save_backup(
	LaunchLibrary     *self,
	LaunchSaveBackup  *backup,
	GError           **error
){
	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);
	g_return_val_if_fail(backup != NULL, FALSE);
	if (!launch_library_require_item(self, backup->item_id, error))
		return FALSE;
	if (!launch_store_exec(self->store, error,
	                       "INSERT INTO save_backups (item_id, path, created_at, size, files, format, reason, fingerprint)"
	                       " VALUES (?, ?, ?, ?, ?, ?, ?, ?)",
	                       LS_STR(backup->item_id), LS_STR(backup->path), LS_INT(backup->created), LS_INT(backup->size),
	                       LS_INT(backup->files), LS_STR(backup->format), LS_STR(backup->reason),
	                       LS_STR(backup->fingerprint != NULL ? backup->fingerprint : ""), NULL))
		return FALSE;
	backup->id = launch_store_last_insert_rowid(self->store);
	launch_library_emit_records(self, backup->item_id, "saves");
	return TRUE;
}

/**
 * launch_library_list_save_backups:
 * @self: a #LaunchLibrary
 * @item_id: (nullable): one item's, or every item's
 *
 * Returns: (transfer container) (element-type LaunchSaveBackup): the
 *   backups, newest first
 */
GPtrArray *
launch_library_list_save_backups(
	LaunchLibrary *self,
	const gchar   *item_id
){
	g_autoptr(OrmResult) result = NULL;
	GPtrArray *out;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);
	out = g_ptr_array_new_with_free_func((GDestroyNotify)launch_save_backup_free);
	if (item_id != NULL)
		result = launch_store_query(self->store, NULL,
		                            "SELECT " BACKUP_COLUMNS " FROM save_backups WHERE item_id = ?"
		                            " ORDER BY created_at DESC, id DESC", LS_STR(item_id), NULL);
	else
		result = launch_store_query(self->store, NULL,
		                            "SELECT " BACKUP_COLUMNS " FROM save_backups ORDER BY created_at DESC, id DESC",
		                            NULL);
	while (result != NULL && orm_result_next(result))
		g_ptr_array_add(out, backup_from_row(orm_result_get_row(result)));
	return out;
}

/**
 * launch_library_get_save_backup:
 * @self: a #LaunchLibrary
 * @id: a backup id
 *
 * Returns: (transfer full) (nullable): the backup
 */
LaunchSaveBackup *
launch_library_get_save_backup(
	LaunchLibrary *self,
	gint64         id
){
	g_autoptr(OrmResult) result = NULL;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);
	result = launch_store_query(self->store, NULL, "SELECT " BACKUP_COLUMNS " FROM save_backups WHERE id = ?",
	                            LS_INT(id), NULL);
	if (result == NULL || !orm_result_next(result))
		return NULL;
	return backup_from_row(orm_result_get_row(result));
}

/**
 * launch_library_remove_save_backup:
 * @self: a #LaunchLibrary
 * @id: a backup id
 * @error: return location for a #GError
 *
 * Forgets a backup (the caller deletes its file).
 *
 * Returns: %TRUE when no such row remains
 */
gboolean
launch_library_remove_save_backup(
	LaunchLibrary  *self,
	gint64          id,
	GError        **error
){
	g_autoptr(LaunchSaveBackup) backup = NULL;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);
	backup = launch_library_get_save_backup(self, id);
	if (backup == NULL)
		return TRUE;
	if (!launch_store_exec(self->store, error, "DELETE FROM save_backups WHERE id = ?", LS_INT(id), NULL))
		return FALSE;
	launch_library_emit_records(self, backup->item_id, "saves");
	return TRUE;
}

/**
 * launch_library_get_metadata_column:
 * @self: a #LaunchLibrary
 * @key: a metadata key ("protondb_tier", "deck_compat", ...)
 *
 * One metadata field for every item that has it, in one query (for
 * listings and LQL columns).
 *
 * Returns: (transfer full) (element-type utf8 utf8): item id -> value
 */
GHashTable *
launch_library_get_metadata_column(
	LaunchLibrary *self,
	const gchar   *key
){
	g_autoptr(OrmResult) result = NULL;
	GHashTable *out;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);
	out = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	result = launch_store_query(self->store, NULL, "SELECT item_id, value FROM metadata WHERE key = ?", LS_STR(key),
	                            NULL);
	while (result != NULL && orm_result_next(result))
	{
		OrmRow *row = orm_result_get_row(result);

		g_hash_table_replace(out, g_strdup(orm_row_get_string(row, 0)), g_strdup(orm_row_get_string(row, 1)));
	}
	return out;
}
