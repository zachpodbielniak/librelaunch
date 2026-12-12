/* launch-library-private.h - shared state of the LaunchLibrary sources
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * launch-library.c holds the items, the model and search;
 * launch-library-records.c holds profiles, notes, links, metadata,
 * artwork and collections.  Both see the instance through this header,
 * which is never installed.
 */

#ifndef LAUNCH_LIBRARY_PRIVATE_H
#define LAUNCH_LIBRARY_PRIVATE_H

#include "librelaunch.h"
#include "store/launch-store-private.h"
#include "model/launch-model-private.h"

G_BEGIN_DECLS

struct _LaunchLibrary
{
	GObject      parent_instance;

	LaunchStore *store;
	GPtrArray   *items;        /* owned LaunchItem, sorted (see compare_items) */
	GHashTable  *by_id;        /* id (owned copy) -> LaunchItem, borrowed from @items */
	GListStore  *collections;  /* owned LaunchCollection, by position */
	gint64       data_version; /* PRAGMA data_version at the last (re)load */
	gboolean     store_loaded; /* the first load happened: later ones are reloads */
	gchar      **default_wrappers; /* for the default profile of new items */
	gboolean     merge_duplicates; /* fold one title from several providers */
	GHashTable  *aliases;          /* "provider\x1fref" -> item id */
	GHashTable  *by_ref;           /* "provider\x1fref" (owned) -> LaunchItem, borrowed from @items */
	gint64       records_stamp;    /* newest artwork/metadata updated_at seen at the last (re)load */
};

enum
{
	LAUNCH_LIBRARY_SIGNAL_ITEM_ADDED,
	LAUNCH_LIBRARY_SIGNAL_ITEM_CHANGED,
	LAUNCH_LIBRARY_SIGNAL_ITEM_REMOVED,
	LAUNCH_LIBRARY_SIGNAL_RECORDS_CHANGED,
	LAUNCH_LIBRARY_SIGNAL_COLLECTIONS_CHANGED,
	LAUNCH_LIBRARY_N_SIGNALS
};

extern guint launch_library_signals[LAUNCH_LIBRARY_N_SIGNALS];

/* the current time in Unix seconds */
gint64
launch_library_now(
	void
);

/* re-indexes one item for full-text search (title, description, tags, notes) */
gboolean
launch_library_refresh_fts(
	LaunchLibrary  *self,
	const gchar    *item_id,
	GError        **error
);

/* emits ::records-changed with detail @what ("profiles", "notes", ...) */
void
launch_library_emit_records(
	LaunchLibrary *self,
	const gchar   *item_id,
	const gchar   *what
);

/* NOT_FOUND unless @item_id names an item */
gboolean
launch_library_require_item(
	LaunchLibrary  *self,
	const gchar    *item_id,
	GError        **error
);

/* loads the collections from the database into @collections */
gboolean
launch_library_load_collections(
	LaunchLibrary  *self,
	GError        **error
);

/* inserts a new profile row for @item_id; the profile gets its id */
gboolean
launch_library_insert_profile_row(
	LaunchLibrary  *self,
	const gchar    *item_id,
	LaunchProfile  *profile,
	gboolean        is_default,
	gint            position,
	GError        **error
);

/* a JSON array of strings <-> a NULL-terminated vector */
gchar *
launch_library_strv_to_json(
	const gchar * const *strv
);

gchar **
launch_library_json_to_strv(
	const gchar *json
);

G_END_DECLS

#endif /* LAUNCH_LIBRARY_PRIVATE_H */
