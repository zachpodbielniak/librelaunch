/* launch-library-picks.c - what you played last, and something to play
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Two small questions every frontend asks of the library:
 *
 *  - launch_library_list_recent(): the items you launched last, newest
 *    first, for "Jump back in".  Media items are left out (their servers
 *    have Continue watching) and so are hidden ones.
 *  - launch_library_pick_random(): one item to play, for "Surprise me".
 *    With @prefer_unplayed it picks among the backlog first (status
 *    backlog, never launched), then among anything never launched, and
 *    only then among everything, so the pick tends to be something you
 *    have not tried yet.
 */

#include "store/launch-library-private.h"

/* movies, shows and albums: their servers keep their own history */
static gboolean
is_media(
	LaunchItem *item
){
	LaunchItemKind kind = launch_item_get_kind(item);

	return kind == LAUNCH_ITEM_KIND_MOVIE || kind == LAUNCH_ITEM_KIND_SHOW || kind == LAUNCH_ITEM_KIND_ALBUM;
}

static gint
newest_first(
	gconstpointer a,
	gconstpointer b
){
	gint64 x = launch_item_get_last_played(*(LaunchItem * const *)a);
	gint64 y = launch_item_get_last_played(*(LaunchItem * const *)b);

	return x < y ? 1 : x > y ? -1 : 0;
}

/**
 * launch_library_list_recent:
 * @self: a #LaunchLibrary
 * @limit: the most items to return; 0 for all
 *
 * The items launched at least once, the most recently played first,
 * leaving out hidden items and media-server items.
 *
 * Returns: (transfer container) (element-type LaunchItem): the items
 */
GPtrArray *
launch_library_list_recent(
	LaunchLibrary *self,
	guint          limit
){
	GPtrArray *recent;
	guint n;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);
	recent = g_ptr_array_new_with_free_func(g_object_unref);
	n = g_list_model_get_n_items(G_LIST_MODEL(self));
	for (i = 0; i < n; i++)
	{
		LaunchItem *item = g_list_model_get_item(G_LIST_MODEL(self), i);

		if (launch_item_get_last_played(item) > 0 && !launch_item_get_hidden(item) && !is_media(item))
			g_ptr_array_add(recent, item);
		else
			g_object_unref(item);
	}
	g_ptr_array_sort(recent, newest_first);
	if (limit > 0 && recent->len > limit)
		g_ptr_array_set_size(recent, limit);
	return recent;
}

/**
 * launch_library_pick_random:
 * @self: a #LaunchLibrary
 * @from: (nullable): the items to pick from (a view's model, say);
 *   %NULL for the whole library
 * @prefer_unplayed: pick from the backlog, then from what was never
 *   launched, before anything else
 *
 * One item at random, never a hidden one; media-server items only when
 * @from holds nothing else.
 *
 * Returns: (transfer full) (nullable): the item, or %NULL when there is
 *   nothing to pick from
 */
LaunchItem *
launch_library_pick_random(
	LaunchLibrary *self,
	GListModel    *from,
	gboolean       prefer_unplayed
){
	GPtrArray *tiers[4];
	LaunchItem *picked = NULL;
	GListModel *model;
	guint n;
	guint i;
	guint t;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);
	g_return_val_if_fail(from == NULL || G_IS_LIST_MODEL(from), NULL);

	/* 0: backlog, never launched; 1: never launched; 2: the rest; 3: media */
	for (t = 0; t < G_N_ELEMENTS(tiers); t++)
		tiers[t] = g_ptr_array_new_with_free_func(g_object_unref);
	model = from != NULL ? from : G_LIST_MODEL(self);
	n = g_list_model_get_n_items(model);
	for (i = 0; i < n; i++)
	{
		g_autoptr(GObject) object = g_list_model_get_item(model, i);
		LaunchItem *item;

		if (!LAUNCH_IS_ITEM(object))
			continue;
		item = LAUNCH_ITEM(object);
		if (launch_item_get_hidden(item))
			continue;
		if (is_media(item))
			t = 3;
		else if (!prefer_unplayed || launch_item_get_launch_count(item) > 0)
			t = 2;
		else
			t = launch_item_get_status(item) == LAUNCH_ITEM_STATUS_BACKLOG ? 0 : 1;
		g_ptr_array_add(tiers[t], g_object_ref(item));
	}

	/* the first tier with anything in it */
	for (t = 0; t < G_N_ELEMENTS(tiers); t++)
	{
		if (picked == NULL && tiers[t]->len > 0)
			picked = g_object_ref(g_ptr_array_index(tiers[t], (guint)g_random_int_range(0, (gint32)tiers[t]->len)));
		g_ptr_array_unref(tiers[t]);
	}
	return picked;
}
