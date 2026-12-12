/* launch-desktop-entry.c - an item as a .desktop file for other launchers
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * $XDG_DATA_HOME/applications/librelaunch-ID.desktop runs
 * `librelaunch launch ID --detach`, so GNOME, rofi, gowl's menus or any
 * other launcher start the item through librelaunch: profiles, wrappers
 * and session tracking still apply (the running instance tracks it).
 */

#include <string.h>
#include <glib/gstdio.h>

#include "librelaunch.h"

/**
 * launch_desktop_entry_get_path:
 * @item_id: an item id
 *
 * Returns: (transfer full): where the item's desktop entry goes
 */
gchar *
launch_desktop_entry_get_path(
	const gchar *item_id
){
	g_autofree gchar *file = g_strdup_printf("librelaunch-%s.desktop", item_id);

	return g_build_filename(g_get_user_data_dir(), "applications", file, NULL);
}

/**
 * launch_desktop_entry_export:
 * @library: the library
 * @item: the item
 * @error: return location for a #GError
 *
 * Writes (or rewrites) the item's desktop entry: its title, the first
 * line of its description, its icon (or cover art), a category from its
 * kind, and an Exec line launching it through librelaunch.
 *
 * Returns: (transfer full) (nullable): the file written
 */
gchar *
launch_desktop_entry_export(
	LaunchLibrary  *library,
	LaunchItem     *item,
	GError        **error
){
	g_autoptr(GKeyFile) entry = g_key_file_new();
	g_autoptr(LaunchArtwork) cover = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *dir = NULL;
	g_autofree gchar *self_exe = NULL;
	g_autofree gchar *exec = NULL;
	g_autofree gchar *comment = NULL;
	g_autofree gchar *data = NULL;
	const gchar *icon;
	const gchar *id;
	gsize length;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(library), NULL);
	g_return_val_if_fail(LAUNCH_IS_ITEM(item), NULL);
	id = launch_item_get_id(item);
	path = launch_desktop_entry_get_path(id);
	dir = g_path_get_dirname(path);
	if (g_mkdir_with_parents(dir, 0755) != 0)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot create %s", dir);
		return NULL;
	}

	/* the binary that wrote it, so the entry works without $PATH set up */
	self_exe = g_find_program_in_path("librelaunch");
	if (self_exe == NULL)
		self_exe = g_strdup("librelaunch");
	{
		g_autofree gchar *quoted = g_shell_quote(self_exe);

		/* the item id has no characters the Exec field would need escaped */
		exec = g_strdup_printf("%s launch %s --detach", quoted, id);
	}
	comment = g_strdup(launch_item_get_description(item));
	if (strchr(comment, '\n') != NULL)
		*strchr(comment, '\n') = '\0';
	icon = launch_item_get_icon(item);
	if (*icon == '\0')
	{
		cover = launch_library_get_artwork(library, id, LAUNCH_ARTWORK_COVER);
		icon = cover != NULL ? cover->path : "";
	}

	g_key_file_set_string(entry, G_KEY_FILE_DESKTOP_GROUP, G_KEY_FILE_DESKTOP_KEY_TYPE, "Application");
	g_key_file_set_string(entry, G_KEY_FILE_DESKTOP_GROUP, G_KEY_FILE_DESKTOP_KEY_NAME, launch_item_get_title(item));
	if (*comment != '\0')
		g_key_file_set_string(entry, G_KEY_FILE_DESKTOP_GROUP, G_KEY_FILE_DESKTOP_KEY_COMMENT, comment);
	g_key_file_set_string(entry, G_KEY_FILE_DESKTOP_GROUP, G_KEY_FILE_DESKTOP_KEY_EXEC, exec);
	if (*icon != '\0')
		g_key_file_set_string(entry, G_KEY_FILE_DESKTOP_GROUP, G_KEY_FILE_DESKTOP_KEY_ICON, icon);
	g_key_file_set_string(entry, G_KEY_FILE_DESKTOP_GROUP, G_KEY_FILE_DESKTOP_KEY_CATEGORIES,
	                      launch_item_get_kind(item) == LAUNCH_ITEM_KIND_GAME ||
	                      launch_item_get_kind(item) == LAUNCH_ITEM_KIND_ROM ? "Game;" : "Utility;");
	g_key_file_set_boolean(entry, G_KEY_FILE_DESKTOP_GROUP, G_KEY_FILE_DESKTOP_KEY_TERMINAL, FALSE);
	g_key_file_set_string(entry, G_KEY_FILE_DESKTOP_GROUP, "X-Librelaunch-Item", id);
	data = g_key_file_to_data(entry, &length, NULL);
	if (!g_file_set_contents_full(path, data, (gssize)length, G_FILE_SET_CONTENTS_CONSISTENT, 0644, error))
		return NULL;
	return g_steal_pointer(&path);
}

/**
 * launch_desktop_entry_remove:
 * @item_id: an item id
 * @error: return location for a #GError
 *
 * Returns: %TRUE when there is no entry any more
 */
gboolean
launch_desktop_entry_remove(
	const gchar  *item_id,
	GError      **error
){
	g_autofree gchar *path = launch_desktop_entry_get_path(item_id);

	if (g_unlink(path) != 0 && g_file_test(path, G_FILE_TEST_EXISTS))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot remove %s", path);
		return FALSE;
	}
	return TRUE;
}
