/* launch-saves.h - save-game backup and restore
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_SAVES_H
#define LAUNCH_SAVES_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <gio/gio.h>
#include "core/launch-types.h"
#include "model/launch-records.h"

G_BEGIN_DECLS

/**
 * LaunchSavesFlags:
 * @LAUNCH_SAVES_NONE: back up whatever is there
 * @LAUNCH_SAVES_ONLY_CHANGED: skip items whose save files are the same as
 *   in their last backup
 *
 * How launch_saves_backup() decides.  Append-only.
 */
typedef enum /*< flags >*/
{
	LAUNCH_SAVES_NONE         = 0,
	LAUNCH_SAVES_ONLY_CHANGED = 1 << 0
} LaunchSavesFlags;

/**
 * LaunchSaveStatus:
 * @LAUNCH_SAVE_CREATED: a backup was made
 * @LAUNCH_SAVE_UNCHANGED: the saves had not changed since the last one
 * @LAUNCH_SAVE_NO_SAVES: no save location is known, or none exists yet
 * @LAUNCH_SAVE_FAILED: something went wrong (see the message)
 *
 * What happened to one item of a backup run.  Append-only.
 */
typedef enum
{
	LAUNCH_SAVE_CREATED,
	LAUNCH_SAVE_UNCHANGED,
	LAUNCH_SAVE_NO_SAVES,
	LAUNCH_SAVE_FAILED
} LaunchSaveStatus;

/**
 * LaunchSaveResult:
 * @item_id: the item
 * @title: its title
 * @status: what happened
 * @backup: (nullable): the new backup, for %LAUNCH_SAVE_CREATED
 * @message: (nullable): why it failed or was skipped
 *
 * One item's outcome of launch_saves_backup().
 */
typedef struct
{
	gchar            *item_id;
	gchar            *title;
	LaunchSaveStatus  status;
	LaunchSaveBackup *backup;
	gchar            *message;
} LaunchSaveResult;

#define LAUNCH_TYPE_SAVE_RESULT (launch_save_result_get_type ())
GType
launch_save_result_get_type(
	void
) G_GNUC_CONST;

LaunchSaveResult *
launch_save_result_copy(
	const LaunchSaveResult *result
);

void
launch_save_result_free(
	LaunchSaveResult *result
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchSaveResult, launch_save_result_free)

#define LAUNCH_TYPE_SAVES (launch_saves_get_type ())
G_DECLARE_FINAL_TYPE(LaunchSaves, launch_saves, LAUNCH, SAVES, GObject)

LaunchSaves *
launch_saves_new(
	LaunchConfig  *config,
	LaunchLibrary *library,
	LaunchService *service
);

gchar *
launch_saves_get_dir(
	LaunchSaves *self
);

gchar *
launch_saves_get_manifest(
	LaunchSaves   *self,
	gboolean       download,
	GCancellable  *cancellable,
	GError       **error
);

gboolean
launch_saves_update_manifest(
	LaunchSaves   *self,
	gboolean       force,
	GCancellable  *cancellable,
	GError       **error
);

GPtrArray *
launch_saves_locate(
	LaunchSaves   *self,
	LaunchItem    *item,
	GError       **error
);

GPtrArray *
launch_saves_locate_items(
	LaunchSaves   *self,
	GPtrArray     *items,
	GError       **error
);

void
launch_saves_locate_items_async(
	LaunchSaves         *self,
	GPtrArray           *items,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

GPtrArray *
launch_saves_locate_items_finish(
	LaunchSaves   *self,
	GAsyncResult  *result,
	GError       **error
);

gchar **
launch_saves_get_user_paths(
	LaunchSaves *self,
	LaunchItem  *item
);

gboolean
launch_saves_add_user_path(
	LaunchSaves  *self,
	LaunchItem   *item,
	const gchar  *path,
	GError      **error
);

gboolean
launch_saves_remove_user_path(
	LaunchSaves  *self,
	LaunchItem   *item,
	const gchar  *path,
	GError      **error
);

GPtrArray *
launch_saves_backup(
	LaunchSaves       *self,
	GPtrArray         *items,
	const gchar       *reason,
	LaunchSavesFlags   flags,
	GCancellable      *cancellable,
	GError           **error
);

void
launch_saves_backup_async(
	LaunchSaves         *self,
	GPtrArray           *items,
	const gchar         *reason,
	LaunchSavesFlags     flags,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

GPtrArray *
launch_saves_backup_finish(
	LaunchSaves   *self,
	GAsyncResult  *result,
	GError       **error
);

gboolean
launch_saves_restore(
	LaunchSaves   *self,
	LaunchItem    *item,
	gint64         backup_id,
	gboolean       safety,
	GPtrArray    **restored,
	GError       **error
);

guint
launch_saves_prune(
	LaunchSaves  *self,
	const gchar  *item_id,
	GError      **error
);

gboolean
launch_saves_delete_backup(
	LaunchSaves  *self,
	gint64        backup_id,
	GError      **error
);

void
launch_saves_set_scheduled(
	LaunchSaves *self,
	gboolean     scheduled
);

gboolean
launch_saves_get_scheduled(
	LaunchSaves *self
);

void
launch_saves_run_routine(
	LaunchSaves *self
);

const gchar *
launch_save_status_to_string(
	LaunchSaveStatus status
);

G_END_DECLS

#endif /* LAUNCH_SAVES_H */
