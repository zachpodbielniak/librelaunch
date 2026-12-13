/* launch-health.c - what is wrong in the library
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * launch_service_check_health() looks at every visible item that is not
 * a media-server item (those live on their server) and reports:
 *
 *  - cannot launch: the command its default profile would run cannot be
 *    built now.  This asks the provider exactly as a launch does, so a
 *    program that is gone, a wrapper that is not installed or a runner
 *    that was removed all show, without anything being started;
 *  - no cover: a game or ROM with no cover art, or one whose file has
 *    gone (apps, tools and links draw their icon and are left alone);
 *  - duplicate: another item has the same title once case, spaces and
 *    punctuation are ignored ("Half-Life 2" and "half life 2"); each later
 *    item names the first.  The same game from two stores shows here too,
 *    which is worth knowing even when you keep both.
 *
 * Hidden items are skipped: hiding one is how you say it is fine.
 */

#include "librelaunch.h"

G_DEFINE_BOXED_TYPE(LaunchHealthIssue, launch_health_issue, launch_health_issue_copy, launch_health_issue_free)

/**
 * launch_health_issue_new:
 * @item_id: the item
 * @kind: what is wrong
 * @message: what, in a sentence
 * @other_id: (nullable): the item a duplicate duplicates
 *
 * Returns: (transfer full): a new issue
 */
LaunchHealthIssue *
launch_health_issue_new(
	const gchar      *item_id,
	LaunchHealthKind  kind,
	const gchar      *message,
	const gchar      *other_id
){
	LaunchHealthIssue *issue = g_new0(LaunchHealthIssue, 1);

	issue->item_id = g_strdup(item_id);
	issue->kind = kind;
	issue->message = g_strdup(message);
	issue->other_id = g_strdup(other_id);
	return issue;
}

/**
 * launch_health_issue_copy:
 * @issue: an issue
 *
 * Returns: (transfer full): a deep copy
 */
LaunchHealthIssue *
launch_health_issue_copy(
	const LaunchHealthIssue *issue
){
	g_return_val_if_fail(issue != NULL, NULL);
	return launch_health_issue_new(issue->item_id, issue->kind, issue->message, issue->other_id);
}

/**
 * launch_health_issue_free:
 * @issue: (nullable): an issue
 */
void
launch_health_issue_free(
	LaunchHealthIssue *issue
){
	if (issue == NULL)
		return;
	g_free(issue->item_id);
	g_free(issue->message);
	g_free(issue->other_id);
	g_free(issue);
}

/* "Half-Life 2™" -> "halflife2": what two titles of one game share */
static gchar *
title_key(
	const gchar *title
){
	g_autofree gchar *folded = g_utf8_casefold(title != NULL ? title : "", -1);
	GString *key = g_string_new(NULL);
	const gchar *p;

	for (p = folded; *p != '\0'; p = g_utf8_next_char(p))
	{
		gunichar c = g_utf8_get_char(p);

		if (g_unichar_isalnum(c))
			g_string_append_unichar(key, c);
	}
	return g_string_free(key, FALSE);
}

static gboolean
is_media(
	LaunchItem *item
){
	LaunchItemKind kind = launch_item_get_kind(item);

	return kind == LAUNCH_ITEM_KIND_MOVIE || kind == LAUNCH_ITEM_KIND_SHOW || kind == LAUNCH_ITEM_KIND_ALBUM;
}

/**
 * launch_service_check_health:
 * @self: a #LaunchService
 *
 * Checks every item that is neither hidden nor a media-server item: can
 * it launch, does a game or ROM have a cover, does another item share its
 * title.  Nothing is started or written.
 *
 * Returns: (transfer container) (element-type LaunchHealthIssue): the
 *   issues, in library order (an item may have several)
 */
GPtrArray *
launch_service_check_health(
	LaunchService *self
){
	LaunchLibrary *library;
	GPtrArray *issues;
	g_autoptr(GHashTable) covers = NULL;
	g_autoptr(GHashTable) titles = NULL;
	guint n;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_SERVICE(self), NULL);
	library = launch_service_get_library(self);
	issues = g_ptr_array_new_with_free_func((GDestroyNotify)launch_health_issue_free);
	covers = launch_library_list_artwork_paths(library, LAUNCH_ARTWORK_COVER);
	titles = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	n = g_list_model_get_n_items(G_LIST_MODEL(library));
	for (i = 0; i < n; i++)
	{
		g_autoptr(LaunchItem) item = g_list_model_get_item(G_LIST_MODEL(library), i);
		g_autoptr(LaunchCommand) command = NULL;
		g_autoptr(GError) error = NULL;
		g_autofree gchar *key = NULL;
		const gchar *id = launch_item_get_id(item);
		const gchar *cover;
		const gchar *first;
		LaunchItemKind kind = launch_item_get_kind(item);

		if (launch_item_get_hidden(item) || is_media(item))
			continue;

		/* can it launch: the provider builds the command, nothing runs */
		command = launch_service_build_command(self, item, NULL, &error);
		if (command == NULL)
			g_ptr_array_add(issues, launch_health_issue_new(id, LAUNCH_HEALTH_CANNOT_LAUNCH,
			                                                error != NULL ? error->message : "cannot be launched",
			                                                NULL));

		/* a cover for games and ROMs, whose cards show it */
		if (kind == LAUNCH_ITEM_KIND_GAME || kind == LAUNCH_ITEM_KIND_ROM)
		{
			cover = g_hash_table_lookup(covers, id);
			if (cover == NULL)
				g_ptr_array_add(issues, launch_health_issue_new(id, LAUNCH_HEALTH_NO_COVER, "no cover art", NULL));
			else if (!g_file_test(cover, G_FILE_TEST_IS_REGULAR))
			{
				g_autofree gchar *message = g_strdup_printf("its cover %s is gone", cover);

				g_ptr_array_add(issues, launch_health_issue_new(id, LAUNCH_HEALTH_NO_COVER, message, NULL));
			}
		}

		/* the same title as an earlier item */
		key = title_key(launch_item_get_title(item));
		if (*key == '\0')
			continue;
		first = g_hash_table_lookup(titles, key);
		if (first != NULL)
		{
			LaunchItem *other = launch_library_get_item_by_id(library, first);
			g_autofree gchar *message = g_strdup_printf("the same title as \"%s\" (%s)",
			                                            other != NULL ? launch_item_get_title(other) : first,
			                                            other != NULL ? launch_item_get_provider(other) : "?");

			g_ptr_array_add(issues, launch_health_issue_new(id, LAUNCH_HEALTH_DUPLICATE, message, first));
		}
		else
			g_hash_table_insert(titles, g_steal_pointer(&key), g_strdup(id));
	}
	return issues;
}
