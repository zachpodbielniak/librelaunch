/* launch-item.h - one entry of the library
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_ITEM_H
#define LAUNCH_ITEM_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <glib-object.h>
#include "core/launch-types.h"

G_BEGIN_DECLS

/**
 * LaunchItemKind:
 * @LAUNCH_ITEM_KIND_APP: an application
 * @LAUNCH_ITEM_KIND_GAME: a game
 * @LAUNCH_ITEM_KIND_ROM: a ROM or disc image run through an emulator
 * @LAUNCH_ITEM_KIND_TOOL: a utility (an emulator, a runner, a script)
 * @LAUNCH_ITEM_KIND_LINK: a URI opened with its handler
 * @LAUNCH_ITEM_KIND_MOVIE: a film on a media server
 * @LAUNCH_ITEM_KIND_SHOW: a television series on a media server (its
 *   seasons and episodes are read live, not stored as items)
 * @LAUNCH_ITEM_KIND_ALBUM: a music album on a media server
 *
 * What an item is.  Append-only; the nicks are stored in the database.
 */
typedef enum
{
	LAUNCH_ITEM_KIND_APP,
	LAUNCH_ITEM_KIND_GAME,
	LAUNCH_ITEM_KIND_ROM,
	LAUNCH_ITEM_KIND_TOOL,
	LAUNCH_ITEM_KIND_LINK,
	LAUNCH_ITEM_KIND_MOVIE,
	LAUNCH_ITEM_KIND_SHOW,
	LAUNCH_ITEM_KIND_ALBUM
} LaunchItemKind;

/**
 * LaunchItemStatus:
 * @LAUNCH_ITEM_STATUS_NONE: no status set
 * @LAUNCH_ITEM_STATUS_BACKLOG: not started yet
 * @LAUNCH_ITEM_STATUS_PLAYING: in progress
 * @LAUNCH_ITEM_STATUS_COMPLETED: finished
 * @LAUNCH_ITEM_STATUS_ABANDONED: dropped
 * @LAUNCH_ITEM_STATUS_WISHLIST: wanted, perhaps not installed
 *
 * Where you are with an item.  Append-only; nicks are stored.
 */
typedef enum
{
	LAUNCH_ITEM_STATUS_NONE,
	LAUNCH_ITEM_STATUS_BACKLOG,
	LAUNCH_ITEM_STATUS_PLAYING,
	LAUNCH_ITEM_STATUS_COMPLETED,
	LAUNCH_ITEM_STATUS_ABANDONED,
	LAUNCH_ITEM_STATUS_WISHLIST
} LaunchItemStatus;

/**
 * LAUNCH_ITEM_RATING_MAX:
 *
 * The highest rating: ratings run from 0 (unrated) to 10 (five stars in
 * half steps).
 */
#define LAUNCH_ITEM_RATING_MAX (10)

#define LAUNCH_TYPE_ITEM (launch_item_get_type ())
G_DECLARE_FINAL_TYPE(LaunchItem, launch_item, LAUNCH, ITEM, GObject)

LaunchItem *
launch_item_new(
	const gchar    *title,
	LaunchItemKind  kind,
	const gchar    *provider,
	const gchar    *provider_ref
);

LaunchItem *
launch_item_copy(
	LaunchItem *self
);

const gchar *
launch_item_get_id(
	LaunchItem *self
);

const gchar *
launch_item_get_title(
	LaunchItem *self
);

void
launch_item_set_title(
	LaunchItem  *self,
	const gchar *title
);

const gchar *
launch_item_get_sort_title(
	LaunchItem *self
);

void
launch_item_set_sort_title(
	LaunchItem  *self,
	const gchar *sort_title
);

LaunchItemKind
launch_item_get_kind(
	LaunchItem *self
);

void
launch_item_set_kind(
	LaunchItem     *self,
	LaunchItemKind  kind
);

const gchar *
launch_item_get_provider(
	LaunchItem *self
);

const gchar *
launch_item_get_provider_ref(
	LaunchItem *self
);

const gchar *
launch_item_get_icon(
	LaunchItem *self
);

void
launch_item_set_icon(
	LaunchItem  *self,
	const gchar *icon
);

const gchar *
launch_item_get_description(
	LaunchItem *self
);

void
launch_item_set_description(
	LaunchItem  *self,
	const gchar *description
);

gboolean
launch_item_get_favorite(
	LaunchItem *self
);

void
launch_item_set_favorite(
	LaunchItem *self,
	gboolean    favorite
);

gboolean
launch_item_get_hidden(
	LaunchItem *self
);

void
launch_item_set_hidden(
	LaunchItem *self,
	gboolean    hidden
);

guint
launch_item_get_rating(
	LaunchItem *self
);

void
launch_item_set_rating(
	LaunchItem *self,
	guint       rating
);

LaunchItemStatus
launch_item_get_status(
	LaunchItem *self
);

void
launch_item_set_status(
	LaunchItem       *self,
	LaunchItemStatus  status
);

gint64
launch_item_get_added(
	LaunchItem *self
);

gint64
launch_item_get_updated(
	LaunchItem *self
);

gint64
launch_item_get_last_played(
	LaunchItem *self
);

gint64
launch_item_get_playtime(
	LaunchItem *self
);

guint
launch_item_get_launch_count(
	LaunchItem *self
);

gint64
launch_item_get_version(
	LaunchItem *self
);

const gchar * const *
launch_item_get_tags(
	LaunchItem *self
);

gboolean
launch_item_has_tag(
	LaunchItem  *self,
	const gchar *tag
);

const gchar * const *
launch_item_get_user_fields(
	LaunchItem *self
);

gboolean
launch_item_is_user_field(
	LaunchItem  *self,
	const gchar *field
);

gchar *
launch_item_make_sort_title(
	const gchar *title
);

G_END_DECLS

#endif /* LAUNCH_ITEM_H */
