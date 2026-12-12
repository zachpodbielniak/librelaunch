/* launch-records.h - notes, links, artwork and collections
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_RECORDS_H
#define LAUNCH_RECORDS_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <glib-object.h>
#include "core/launch-types.h"

G_BEGIN_DECLS

/**
 * LaunchArtworkKind:
 * @LAUNCH_ARTWORK_ICON: a square icon
 * @LAUNCH_ARTWORK_COVER: portrait cover art (2:3), the grid's card
 * @LAUNCH_ARTWORK_HERO: a wide banner for the detail page
 * @LAUNCH_ARTWORK_LOGO: a transparent logo drawn over the hero
 * @LAUNCH_ARTWORK_BACKGROUND: a full-window background
 * @LAUNCH_ARTWORK_SCREENSHOT: a screenshot
 *
 * Kinds of artwork an item can have, one of each (screenshots excepted,
 * which are kept as links).  Append-only; nicks are stored.
 */
typedef enum
{
	LAUNCH_ARTWORK_ICON,
	LAUNCH_ARTWORK_COVER,
	LAUNCH_ARTWORK_HERO,
	LAUNCH_ARTWORK_LOGO,
	LAUNCH_ARTWORK_BACKGROUND,
	LAUNCH_ARTWORK_SCREENSHOT
} LaunchArtworkKind;

/**
 * LaunchNote:
 * @id: the note's id
 * @item_id: the item it belongs to
 * @text: the note (org-mode text)
 * @created: creation time, Unix seconds
 * @updated: last edit, Unix seconds
 *
 * A note on an item.  Items can carry any number of notes.
 */
typedef struct
{
	gint64  id;
	gchar  *item_id;
	gchar  *text;
	gint64  created;
	gint64  updated;
} LaunchNote;

/**
 * LaunchLink:
 * @id: the link's id
 * @item_id: the item it belongs to
 * @url: the address
 * @label: a label (possibly empty)
 * @kind: a free-form kind ("store", "wiki", "guide", "video", "other")
 * @position: the order among the item's links
 *
 * A related link on an item.
 */
typedef struct
{
	gint64  id;
	gchar  *item_id;
	gchar  *url;
	gchar  *label;
	gchar  *kind;
	gint    position;
} LaunchLink;

/**
 * LaunchArtwork:
 * @item_id: the item it belongs to
 * @kind: which artwork
 * @path: a local file (possibly empty until downloaded)
 * @url: where it came from (possibly empty)
 * @source: who set it ("user", "steam", "steamgriddb", ...)
 * @updated: last change, Unix seconds
 *
 * One piece of artwork for an item.
 */
typedef struct
{
	gchar             *item_id;
	LaunchArtworkKind  kind;
	gchar             *path;
	gchar             *url;
	gchar             *source;
	gint64             updated;
} LaunchArtwork;

/**
 * LaunchMetadataEntry:
 * @key: the field ("developer", "genres", "release_date", ...)
 * @value: the value as text
 * @source: who set it ("user", "igdb", "steam", ...)
 * @updated: last change, Unix seconds
 *
 * One metadata field of an item.
 */
typedef struct
{
	gchar  *key;
	gchar  *value;
	gchar  *source;
	gint64  updated;
} LaunchMetadataEntry;

/**
 * LaunchSessionRecord:
 * @id: the session's id
 * @item_id: the item launched
 * @profile_id: the profile used (possibly empty)
 * @started: start time, Unix seconds
 * @ended: end time, Unix seconds (0 while running or when unknown)
 * @exit_status: the exit status, or -1 while running or when unknown
 * @scope: the systemd scope unit (possibly empty)
 * @log_path: the captured output (possibly empty)
 *
 * One launch in the history.
 */
typedef struct
{
	gint64  id;
	gchar  *item_id;
	gchar  *profile_id;
	gint64  started;
	gint64  ended;
	gint    exit_status;
	gchar  *scope;
	gchar  *log_path;
} LaunchSessionRecord;

#define LAUNCH_TYPE_SESSION_RECORD (launch_session_record_get_type ())
GType
launch_session_record_get_type(
	void
) G_GNUC_CONST;

LaunchSessionRecord *
launch_session_record_copy(
	const LaunchSessionRecord *record
);

void
launch_session_record_free(
	LaunchSessionRecord *record
);

/**
 * LaunchSaveBackup:
 * @id: the backup's id
 * @item_id: the item whose saves it holds
 * @path: the archive file
 * @created: when it was made, Unix seconds
 * @size: the archive's size in bytes
 * @files: how many files it holds
 * @format: its format ("tar.zst", "zip", ...)
 * @reason: why it was made ("manual", "after-exit", "before-launch",
 *   "scheduled", "before-restore")
 * @fingerprint: a digest of the save files' paths, sizes and times, to
 *   skip backing up what has not changed
 *
 * One save-game backup of an item.
 */
typedef struct
{
	gint64  id;
	gchar  *item_id;
	gchar  *path;
	gint64  created;
	gint64  size;
	gint    files;
	gchar  *format;
	gchar  *reason;
	gchar  *fingerprint;
} LaunchSaveBackup;

#define LAUNCH_TYPE_SAVE_BACKUP (launch_save_backup_get_type ())
GType
launch_save_backup_get_type(
	void
) G_GNUC_CONST;

LaunchSaveBackup *
launch_save_backup_copy(
	const LaunchSaveBackup *backup
);

void
launch_save_backup_free(
	LaunchSaveBackup *backup
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchSaveBackup, launch_save_backup_free)

#define LAUNCH_TYPE_NOTE (launch_note_get_type ())
GType
launch_note_get_type(
	void
) G_GNUC_CONST;

LaunchNote *
launch_note_copy(
	const LaunchNote *note
);

void
launch_note_free(
	LaunchNote *note
);

#define LAUNCH_TYPE_LINK (launch_link_get_type ())
GType
launch_link_get_type(
	void
) G_GNUC_CONST;

LaunchLink *
launch_link_copy(
	const LaunchLink *link
);

void
launch_link_free(
	LaunchLink *link
);

#define LAUNCH_TYPE_ARTWORK (launch_artwork_get_type ())
GType
launch_artwork_get_type(
	void
) G_GNUC_CONST;

LaunchArtwork *
launch_artwork_copy(
	const LaunchArtwork *artwork
);

void
launch_artwork_free(
	LaunchArtwork *artwork
);

#define LAUNCH_TYPE_METADATA_ENTRY (launch_metadata_entry_get_type ())
GType
launch_metadata_entry_get_type(
	void
) G_GNUC_CONST;

LaunchMetadataEntry *
launch_metadata_entry_copy(
	const LaunchMetadataEntry *entry
);

void
launch_metadata_entry_free(
	LaunchMetadataEntry *entry
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchNote, launch_note_free)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchLink, launch_link_free)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchArtwork, launch_artwork_free)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchMetadataEntry, launch_metadata_entry_free)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchSessionRecord, launch_session_record_free)

/* -- collections ------------------------------------------------------------ */

#define LAUNCH_TYPE_COLLECTION (launch_collection_get_type ())
G_DECLARE_FINAL_TYPE(LaunchCollection, launch_collection, LAUNCH, COLLECTION, GObject)

LaunchCollection *
launch_collection_new(
	const gchar *name,
	const gchar *query
);

const gchar *
launch_collection_get_id(
	LaunchCollection *self
);

const gchar *
launch_collection_get_name(
	LaunchCollection *self
);

void
launch_collection_set_name(
	LaunchCollection *self,
	const gchar      *name
);

const gchar *
launch_collection_get_description(
	LaunchCollection *self
);

void
launch_collection_set_description(
	LaunchCollection *self,
	const gchar      *description
);

const gchar *
launch_collection_get_icon(
	LaunchCollection *self
);

void
launch_collection_set_icon(
	LaunchCollection *self,
	const gchar      *icon
);

const gchar *
launch_collection_get_query(
	LaunchCollection *self
);

void
launch_collection_set_query(
	LaunchCollection *self,
	const gchar      *query
);

gboolean
launch_collection_is_smart(
	LaunchCollection *self
);

gint
launch_collection_get_position(
	LaunchCollection *self
);

void
launch_collection_set_position(
	LaunchCollection *self,
	gint              position
);

G_END_DECLS

#endif /* LAUNCH_RECORDS_H */
