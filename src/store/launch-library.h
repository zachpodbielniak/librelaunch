/* launch-library.h - the library: every item and its records
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_LIBRARY_H
#define LAUNCH_LIBRARY_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <gio/gio.h>
#include "core/launch-types.h"
#include "model/launch-item.h"
#include "model/launch-profile.h"
#include "model/launch-records.h"
#include "interfaces/launch-importer.h"
#include "media/launch-media-types.h"

G_BEGIN_DECLS

/**
 * LaunchStatsEntry:
 * @key: an item id (in #LaunchStats.items) or the first day of a week,
 *   "YYYY-MM-DD" (in #LaunchStats.weeks)
 * @seconds: time played
 * @sessions: sessions counted
 *
 * Playtime of one item or one week.
 */
typedef struct
{
	gchar  *key;
	gint64  seconds;
	guint   sessions;
} LaunchStatsEntry;

#define LAUNCH_TYPE_STATS_ENTRY (launch_stats_entry_get_type ())
GType
launch_stats_entry_get_type(
	void
) G_GNUC_CONST;

LaunchStatsEntry *
launch_stats_entry_new(
	const gchar *key,
	gint64       seconds,
	guint        sessions
);

LaunchStatsEntry *
launch_stats_entry_copy(
	const LaunchStatsEntry *entry
);

void
launch_stats_entry_free(
	LaunchStatsEntry *entry
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchStatsEntry, launch_stats_entry_free)

/**
 * LaunchStats:
 * @since: the start of the period (a Monday, 00:00 local), Unix seconds
 * @until: when the statistics were taken, Unix seconds
 * @seconds: time played in the period
 * @sessions: sessions in the period
 * @days: days with at least one session
 * @items: (element-type LaunchStatsEntry): time per item, most first
 * @weeks: (element-type LaunchStatsEntry): time per week, oldest first,
 *   every week of the period
 *
 * Playtime over a number of weeks (launch_library_get_stats()).
 */
typedef struct
{
	gint64     since;
	gint64     until;
	gint64     seconds;
	guint      sessions;
	guint      days;
	GPtrArray *items;
	GPtrArray *weeks;
} LaunchStats;

#define LAUNCH_TYPE_STATS (launch_stats_get_type ())
GType
launch_stats_get_type(
	void
) G_GNUC_CONST;

LaunchStats *
launch_stats_copy(
	const LaunchStats *stats
);

void
launch_stats_free(
	LaunchStats *stats
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchStats, launch_stats_free)

#define LAUNCH_TYPE_LIBRARY (launch_library_get_type ())
G_DECLARE_FINAL_TYPE(LaunchLibrary, launch_library, LAUNCH, LIBRARY, GObject)

LaunchLibrary *
launch_library_open(
	const gchar  *path,
	GError      **error
);

gchar *
launch_library_get_default_path(
	void
);

const gchar *
launch_library_get_path(
	LaunchLibrary *self
);

gboolean
launch_library_reload(
	LaunchLibrary  *self,
	GError        **error
);

gboolean
launch_library_reload_if_changed(
	LaunchLibrary  *self,
	GError        **error
);

gboolean
launch_library_is_stale(
	LaunchLibrary *self,
	gint64        *version
);

/* -- items -- */

LaunchItem *
launch_library_get_item_by_id(
	LaunchLibrary *self,
	const gchar   *id
);

LaunchItem *
launch_library_find_item(
	LaunchLibrary *self,
	const gchar   *provider,
	const gchar   *provider_ref
);

LaunchStats *
launch_library_get_stats(
	LaunchLibrary *self,
	guint          weeks
);

gchar *
launch_stats_to_org(
	const LaunchStats *stats,
	LaunchLibrary     *library,
	guint              top
);

GPtrArray *
launch_library_list_recent(
	LaunchLibrary *self,
	guint          limit
);

LaunchItem *
launch_library_pick_random(
	LaunchLibrary *self,
	GListModel    *from,
	gboolean       prefer_unplayed
);

LaunchItem *
launch_library_lookup(
	LaunchLibrary  *self,
	const gchar    *id_or_title,
	GError        **error
);

gboolean
launch_library_add_item(
	LaunchLibrary  *self,
	LaunchItem     *item,
	LaunchProfile  *profile,
	GError        **error
);

gboolean
launch_library_save_item(
	LaunchLibrary  *self,
	LaunchItem     *item,
	GError        **error
);

gboolean
launch_library_remove_item(
	LaunchLibrary  *self,
	const gchar    *id,
	GError        **error
);

GListModel *
launch_library_search(
	LaunchLibrary  *self,
	const gchar    *text,
	GError        **error
);

gboolean
launch_library_merge_scan(
	LaunchLibrary  *self,
	const gchar    *provider,
	GPtrArray      *results,
	guint          *added,
	guint          *updated,
	GError        **error
);

/* -- sessions -- */

gint64
launch_library_begin_session(
	LaunchLibrary  *self,
	const gchar    *item_id,
	const gchar    *profile_id,
	const gchar    *scope,
	gint            pid,
	const gchar    *log_path,
	GError        **error
);

gboolean
launch_library_end_session(
	LaunchLibrary  *self,
	gint64          session_id,
	gint            exit_status,
	GError        **error
);

GPtrArray *
launch_library_list_sessions(
	LaunchLibrary *self,
	const gchar   *item_id,
	guint          limit
);

gchar *
launch_library_export(
	LaunchLibrary  *self,
	GError        **error
);

gboolean
launch_library_import(
	LaunchLibrary  *self,
	const gchar    *text,
	guint          *added,
	guint          *updated,
	GError        **error
);

/* -- tags -- */

gboolean
launch_library_set_tags(
	LaunchLibrary        *self,
	const gchar          *item_id,
	const gchar * const  *tags,
	GError              **error
);

gboolean
launch_library_add_tag(
	LaunchLibrary  *self,
	const gchar    *item_id,
	const gchar    *tag,
	GError        **error
);

gboolean
launch_library_remove_tag(
	LaunchLibrary  *self,
	const gchar    *item_id,
	const gchar    *tag,
	GError        **error
);

gchar **
launch_library_list_tags(
	LaunchLibrary *self
);

/* -- profiles -- */

GListModel *
launch_library_list_profiles(
	LaunchLibrary *self,
	const gchar   *item_id
);

LaunchProfile *
launch_library_get_profile(
	LaunchLibrary *self,
	const gchar   *profile_id
);

LaunchProfile *
launch_library_get_default_profile(
	LaunchLibrary *self,
	const gchar   *item_id
);

LaunchProfile *
launch_library_find_profile(
	LaunchLibrary  *self,
	const gchar    *item_id,
	const gchar    *id_or_name,
	GError        **error
);

gboolean
launch_library_save_profile(
	LaunchLibrary  *self,
	const gchar    *item_id,
	LaunchProfile  *profile,
	GError        **error
);

gboolean
launch_library_remove_profile(
	LaunchLibrary  *self,
	const gchar    *profile_id,
	GError        **error
);

gboolean
launch_library_set_default_profile(
	LaunchLibrary  *self,
	const gchar    *profile_id,
	GError        **error
);

/* -- notes and links -- */

LaunchNote *
launch_library_add_note(
	LaunchLibrary  *self,
	const gchar    *item_id,
	const gchar    *text,
	GError        **error
);

gboolean
launch_library_update_note(
	LaunchLibrary  *self,
	gint64          note_id,
	const gchar    *text,
	GError        **error
);

gboolean
launch_library_remove_note(
	LaunchLibrary  *self,
	gint64          note_id,
	GError        **error
);

GPtrArray *
launch_library_list_notes(
	LaunchLibrary *self,
	const gchar   *item_id
);

LaunchLink *
launch_library_add_link(
	LaunchLibrary  *self,
	const gchar    *item_id,
	const gchar    *url,
	const gchar    *label,
	const gchar    *kind,
	GError        **error
);

gboolean
launch_library_remove_link(
	LaunchLibrary  *self,
	gint64          link_id,
	GError        **error
);

GPtrArray *
launch_library_list_links(
	LaunchLibrary *self,
	const gchar   *item_id
);

/* -- metadata and artwork -- */

gboolean
launch_library_set_metadata(
	LaunchLibrary  *self,
	const gchar    *item_id,
	const gchar    *key,
	const gchar    *value,
	const gchar    *source,
	GError        **error
);

gchar *
launch_library_get_metadata(
	LaunchLibrary *self,
	const gchar   *item_id,
	const gchar   *key
);

GPtrArray *
launch_library_list_metadata(
	LaunchLibrary *self,
	const gchar   *item_id
);

gboolean
launch_library_set_artwork(
	LaunchLibrary      *self,
	const gchar        *item_id,
	LaunchArtworkKind   kind,
	const gchar        *path,
	const gchar        *url,
	const gchar        *source,
	GError            **error
);

LaunchArtwork *
launch_library_get_artwork(
	LaunchLibrary     *self,
	const gchar       *item_id,
	LaunchArtworkKind  kind
);

GHashTable *
launch_library_list_artwork_paths(
	LaunchLibrary     *self,
	LaunchArtworkKind  kind
);

GPtrArray *
launch_library_list_artwork(
	LaunchLibrary *self,
	const gchar   *item_id
);

/* -- collections -- */

GListModel *
launch_library_get_collections(
	LaunchLibrary *self
);

LaunchCollection *
launch_library_get_collection(
	LaunchLibrary *self,
	const gchar   *id_or_name
);

gboolean
launch_library_save_collection(
	LaunchLibrary     *self,
	LaunchCollection  *collection,
	GError           **error
);

gboolean
launch_library_remove_collection(
	LaunchLibrary  *self,
	const gchar    *collection_id,
	GError        **error
);

gboolean
launch_library_add_to_collection(
	LaunchLibrary  *self,
	const gchar    *collection_id,
	const gchar    *item_id,
	GError        **error
);

gboolean
launch_library_remove_from_collection(
	LaunchLibrary  *self,
	const gchar    *collection_id,
	const gchar    *item_id,
	GError        **error
);

GListModel *
launch_library_list_collection_items(
	LaunchLibrary  *self,
	const gchar    *collection_id,
	GError        **error
);

void
launch_library_set_default_wrappers(
	LaunchLibrary        *self,
	const gchar * const  *wrappers
);

void
launch_library_set_merge_duplicates(
	LaunchLibrary *self,
	gboolean       merge
);

gchar *
launch_library_normalize_title(
	const gchar *title
);

/* -- save-game backups -- */

gboolean
launch_library_add_save_backup(
	LaunchLibrary     *self,
	LaunchSaveBackup  *backup,
	GError           **error
);

GPtrArray *
launch_library_list_save_backups(
	LaunchLibrary *self,
	const gchar   *item_id
);

LaunchSaveBackup *
launch_library_get_save_backup(
	LaunchLibrary *self,
	gint64         id
);

GHashTable *
launch_library_get_metadata_column(
	LaunchLibrary *self,
	const gchar   *key
);

gboolean
launch_library_remove_save_backup(
	LaunchLibrary  *self,
	gint64          id,
	GError        **error
);

/* -- media servers -- */

gboolean
launch_library_add_media_server(
	LaunchLibrary      *self,
	LaunchMediaServer  *server,
	GError            **error
);

gboolean
launch_library_update_media_server(
	LaunchLibrary            *self,
	const LaunchMediaServer  *server,
	GError                  **error
);

GPtrArray *
launch_library_list_media_servers(
	LaunchLibrary *self,
	const gchar   *backend
);

LaunchMediaServer *
launch_library_get_media_server(
	LaunchLibrary *self,
	const gchar   *id
);

gboolean
launch_library_remove_media_server(
	LaunchLibrary  *self,
	const gchar    *id,
	GError        **error
);

GPtrArray *
launch_library_list_media_libraries(
	LaunchLibrary *self,
	const gchar   *server_id
);

gboolean
launch_library_store_media_libraries(
	LaunchLibrary  *self,
	const gchar    *server_id,
	GPtrArray      *libraries,
	GError        **error
);

gboolean
launch_library_set_media_library_in_all_items(
	LaunchLibrary  *self,
	const gchar    *server_id,
	const gchar    *library_id,
	gboolean        in_all_items,
	GError        **error
);

G_END_DECLS

#endif /* LAUNCH_LIBRARY_H */
