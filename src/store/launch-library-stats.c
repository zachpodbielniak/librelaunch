/* launch-library-stats.c - playtime over weeks, and as org-mode
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * launch_library_get_stats() sums the recorded sessions of the last N
 * weeks (weeks start on Monday, in local time, the current one
 * included): the total, the number of sessions and of days with any,
 * time per item (most first) and time per week (oldest first, every
 * week present, empty ones at zero).  Only sessions that ended count:
 * a running one has no length yet.  A session belongs to the week and
 * day it started in.
 *
 * launch_stats_to_org() writes the same as an org-mode section for your
 * notes: a summary line, a table of the top items and one of the weeks.
 */

#include "store/launch-library-private.h"

G_DEFINE_BOXED_TYPE(LaunchStatsEntry, launch_stats_entry, launch_stats_entry_copy, launch_stats_entry_free)
G_DEFINE_BOXED_TYPE(LaunchStats, launch_stats, launch_stats_copy, launch_stats_free)

/**
 * launch_stats_entry_new:
 * @key: an item id, or a week's first day ("2026-12-07")
 * @seconds: time played
 * @sessions: sessions counted
 *
 * Returns: (transfer full): a new entry
 */
LaunchStatsEntry *
launch_stats_entry_new(
	const gchar *key,
	gint64       seconds,
	guint        sessions
){
	LaunchStatsEntry *entry = g_new0(LaunchStatsEntry, 1);

	entry->key = g_strdup(key);
	entry->seconds = seconds;
	entry->sessions = sessions;
	return entry;
}

/**
 * launch_stats_entry_copy:
 * @entry: an entry
 *
 * Returns: (transfer full): a copy
 */
LaunchStatsEntry *
launch_stats_entry_copy(
	const LaunchStatsEntry *entry
){
	g_return_val_if_fail(entry != NULL, NULL);
	return launch_stats_entry_new(entry->key, entry->seconds, entry->sessions);
}

/**
 * launch_stats_entry_free:
 * @entry: (nullable): an entry
 */
void
launch_stats_entry_free(
	LaunchStatsEntry *entry
){
	if (entry == NULL)
		return;
	g_free(entry->key);
	g_free(entry);
}

static GPtrArray *
copy_entries(
	GPtrArray *entries
){
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)launch_stats_entry_free);
	guint i;

	for (i = 0; entries != NULL && i < entries->len; i++)
		g_ptr_array_add(out, launch_stats_entry_copy(g_ptr_array_index(entries, i)));
	return out;
}

/**
 * launch_stats_copy:
 * @stats: statistics
 *
 * Returns: (transfer full): a deep copy
 */
LaunchStats *
launch_stats_copy(
	const LaunchStats *stats
){
	LaunchStats *copy;

	g_return_val_if_fail(stats != NULL, NULL);
	copy = g_new0(LaunchStats, 1);
	*copy = *stats;
	copy->items = copy_entries(stats->items);
	copy->weeks = copy_entries(stats->weeks);
	return copy;
}

/**
 * launch_stats_free:
 * @stats: (nullable): statistics
 */
void
launch_stats_free(
	LaunchStats *stats
){
	if (stats == NULL)
		return;
	g_clear_pointer(&stats->items, g_ptr_array_unref);
	g_clear_pointer(&stats->weeks, g_ptr_array_unref);
	g_free(stats);
}

/* the local Monday 00:00 of the week @when is in */
static GDateTime *
week_start(
	GDateTime *when
){
	g_autoptr(GDateTime) midnight = g_date_time_new_local(g_date_time_get_year(when), g_date_time_get_month(when),
	                                                      g_date_time_get_day_of_month(when), 0, 0, 0);

	return g_date_time_add_days(midnight, 1 - g_date_time_get_day_of_week(midnight));
}

static gint
most_first(
	gconstpointer a,
	gconstpointer b
){
	const LaunchStatsEntry *x = *(LaunchStatsEntry * const *)a;
	const LaunchStatsEntry *y = *(LaunchStatsEntry * const *)b;

	if (x->seconds != y->seconds)
		return x->seconds < y->seconds ? 1 : -1;
	return g_strcmp0(x->key, y->key);
}

/**
 * launch_library_get_stats:
 * @self: a #LaunchLibrary
 * @weeks: how many weeks back, the current one included (at least 1)
 *
 * Sums the ended sessions that started in the last @weeks weeks.
 *
 * Returns: (transfer full): the statistics
 */
LaunchStats *
launch_library_get_stats(
	LaunchLibrary *self,
	guint          weeks
){
	g_autoptr(GDateTime) now = NULL;
	g_autoptr(GDateTime) this_week = NULL;
	g_autoptr(GDateTime) first = NULL;
	g_autoptr(OrmResult) result = NULL;
	g_autoptr(GHashTable) per_item = NULL;
	g_autoptr(GHashTable) days = NULL;
	LaunchStats *stats;
	guint w;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);
	weeks = MAX(weeks, 1);
	now = g_date_time_new_now_local();
	this_week = week_start(now);
	first = g_date_time_add_weeks(this_week, -(gint)(weeks - 1));

	stats = g_new0(LaunchStats, 1);
	stats->since = g_date_time_to_unix(first);
	stats->until = g_date_time_to_unix(now);
	stats->items = g_ptr_array_new_with_free_func((GDestroyNotify)launch_stats_entry_free);
	stats->weeks = g_ptr_array_new_with_free_func((GDestroyNotify)launch_stats_entry_free);

	/* one entry per week, oldest first, so empty weeks show as zero */
	for (w = 0; w < weeks; w++)
	{
		g_autoptr(GDateTime) start = g_date_time_add_weeks(first, (gint)w);
		g_autofree gchar *key = g_date_time_format(start, "%Y-%m-%d");

		g_ptr_array_add(stats->weeks, launch_stats_entry_new(key, 0, 0));
	}

	per_item = g_hash_table_new(g_str_hash, g_str_equal);
	days = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	result = launch_store_query(self->store, NULL,
	                            "SELECT item_id, started_at, ended_at FROM sessions"
	                            " WHERE started_at >= ? AND ended_at > started_at ORDER BY started_at",
	                            LS_INT(stats->since), NULL);
	while (result != NULL && orm_result_next(result))
	{
		OrmRow *row = orm_result_get_row(result);
		const gchar *item_id = orm_row_get_string(row, 0);
		gint64 started = orm_row_get_integer(row, 1);
		gint64 length = orm_row_get_integer(row, 2) - started;
		g_autoptr(GDateTime) when = g_date_time_new_from_unix_local(started);
		g_autoptr(GDateTime) start = week_start(when);
		LaunchStatsEntry *entry;
		gint index;

		stats->seconds += length;
		stats->sessions++;
		g_hash_table_add(days, g_date_time_format(when, "%Y-%m-%d"));

		/* its week: whole weeks after the first */
		index = (gint)(g_date_time_difference(start, first) / (G_TIME_SPAN_DAY * 7));
		if (index >= 0 && index < (gint)stats->weeks->len)
		{
			entry = g_ptr_array_index(stats->weeks, index);
			entry->seconds += length;
			entry->sessions++;
		}

		/* its item */
		entry = g_hash_table_lookup(per_item, item_id);
		if (entry == NULL)
		{
			entry = launch_stats_entry_new(item_id, 0, 0);
			g_ptr_array_add(stats->items, entry);
			g_hash_table_insert(per_item, entry->key, entry);
		}
		entry->seconds += length;
		entry->sessions++;
	}
	stats->days = g_hash_table_size(days);
	g_ptr_array_sort(stats->items, most_first);
	return stats;
}

/* "6h 52m", "12m", "0m" */
static gchar *
duration(
	gint64 seconds
){
	if (seconds >= 3600)
		return g_strdup_printf("%" G_GINT64_FORMAT "h %02" G_GINT64_FORMAT "m", seconds / 3600, (seconds % 3600) / 60);
	return g_strdup_printf("%" G_GINT64_FORMAT "m", seconds / 60);
}

/* a title made safe for an org table cell */
static gchar *
cell(
	const gchar *text
){
	g_auto(GStrv) parts = g_strsplit(text != NULL ? text : "", "|", -1);

	return g_strjoinv("/", parts);
}

/**
 * launch_stats_to_org:
 * @stats: statistics from launch_library_get_stats()
 * @library: (nullable): to name the items (their ids otherwise)
 * @top: how many items to list; 0 for all
 *
 * An org-mode section: a heading with the period, a summary line, the
 * top items as a table and the weeks as a table.
 *
 * Returns: (transfer full): the org text
 */
gchar *
launch_stats_to_org(
	const LaunchStats *stats,
	LaunchLibrary     *library,
	guint              top
){
	g_autoptr(GDateTime) since = NULL;
	g_autoptr(GDateTime) until = NULL;
	g_autofree gchar *from = NULL;
	g_autofree gchar *to = NULL;
	g_autofree gchar *total = NULL;
	GString *out;
	guint i;

	g_return_val_if_fail(stats != NULL, NULL);
	since = g_date_time_new_from_unix_local(stats->since);
	until = g_date_time_new_from_unix_local(stats->until);
	from = g_date_time_format(since, "%Y-%m-%d %a");
	to = g_date_time_format(until, "%Y-%m-%d %a");
	total = duration(stats->seconds);

	out = g_string_new(NULL);
	g_string_append_printf(out, "* Playtime [%s]--[%s]\n", from, to);
	g_string_append_printf(out, "%s over %u session%s on %u day%s.\n\n", total, stats->sessions,
	                       stats->sessions == 1 ? "" : "s", stats->days, stats->days == 1 ? "" : "s");

	g_string_append(out, "** Most played\n| Title | Time | Sessions |\n|-------+------+----------|\n");
	for (i = 0; i < stats->items->len && (top == 0 || i < top); i++)
	{
		LaunchStatsEntry *entry = g_ptr_array_index(stats->items, i);
		LaunchItem *item = library != NULL ? launch_library_get_item_by_id(library, entry->key) : NULL;
		g_autofree gchar *title = cell(item != NULL ? launch_item_get_title(item) : entry->key);
		g_autofree gchar *time = duration(entry->seconds);

		g_string_append_printf(out, "| %s | %s | %u |\n", title, time, entry->sessions);
	}

	g_string_append(out, "\n** By week\n| Week of | Time | Sessions |\n|---------+------+----------|\n");
	for (i = 0; i < stats->weeks->len; i++)
	{
		LaunchStatsEntry *entry = g_ptr_array_index(stats->weeks, i);
		g_autofree gchar *time = duration(entry->seconds);

		g_string_append_printf(out, "| %s | %s | %u |\n", entry->key, time, entry->sessions);
	}
	return g_string_free(out, FALSE);
}
