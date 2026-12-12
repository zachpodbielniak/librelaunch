/* launch-save-paths.c - from manifest patterns to files on disk
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Ludusavi patterns use placeholders for where things live and globs for
 * what varies:
 *
 *   <home> <xdgData> <xdgConfig> <osUserName> <storeUserId>
 *   <root> <game> <base>                       the install location
 *   <winAppData> <winLocalAppData> <winLocalAppDataLow> <winDocuments>
 *   <winPublic> <winProgramData> <winDir>      inside a Wine prefix
 *   *  ?  **                                   any name, any character,
 *                                              any depth of folders
 *
 * A Windows path (a rule for Windows, or one with a win* placeholder)
 * resolves inside the item's Wine/Proton prefix: <home> is then
 * drive_c/users/USER, and names match without regard to case, as on
 * Windows.  <storeUserId> matches any account folder.
 */

#include <string.h>
#include <glib/gstdio.h>

#include "saves/launch-saves-private.h"

/* the most paths one pattern may produce (a runaway `**`) */
#define MAX_MATCHES (20000)

void
launch_save_context_clear(
	SaveContext *context
){
	g_clear_pointer(&context->home, g_free);
	g_clear_pointer(&context->xdg_data, g_free);
	g_clear_pointer(&context->xdg_config, g_free);
	g_clear_pointer(&context->user_name, g_free);
	g_clear_pointer(&context->root, g_free);
	g_clear_pointer(&context->game, g_free);
	g_clear_pointer(&context->base, g_free);
	g_clear_pointer(&context->prefix, g_free);
	g_clear_pointer(&context->prefix_user, g_free);
}

/* a placeholder's value, or NULL when @context cannot say */
static gchar *
placeholder(
	const gchar       *name,
	const SaveContext *context,
	gboolean           windows
){
	g_autofree gchar *user_dir = NULL;

	if (context->prefix != NULL)
		user_dir = g_build_filename(context->prefix, "drive_c", "users",
		                            context->prefix_user != NULL ? context->prefix_user : "steamuser", NULL);
	if (g_strcmp0(name, "home") == 0)
		return windows ? g_strdup(user_dir) : g_strdup(context->home);
	if (g_strcmp0(name, "xdgData") == 0)
		return g_strdup(context->xdg_data);
	if (g_strcmp0(name, "xdgConfig") == 0)
		return g_strdup(context->xdg_config);
	if (g_strcmp0(name, "osUserName") == 0)
		return g_strdup(windows && context->prefix_user != NULL ? context->prefix_user : context->user_name);
	if (g_strcmp0(name, "storeUserId") == 0)
		return g_strdup("*");
	if (g_strcmp0(name, "root") == 0)
		return g_strdup(context->root);
	if (g_strcmp0(name, "game") == 0)
		return g_strdup(context->game);
	if (g_strcmp0(name, "base") == 0)
		return g_strdup(context->base);
	if (user_dir == NULL)
		return NULL;
	if (g_strcmp0(name, "winAppData") == 0)
		return g_build_filename(user_dir, "AppData", "Roaming", NULL);
	if (g_strcmp0(name, "winLocalAppData") == 0)
		return g_build_filename(user_dir, "AppData", "Local", NULL);
	if (g_strcmp0(name, "winLocalAppDataLow") == 0)
		return g_build_filename(user_dir, "AppData", "LocalLow", NULL);
	if (g_strcmp0(name, "winDocuments") == 0)
		return g_build_filename(user_dir, "Documents", NULL);
	if (g_strcmp0(name, "winPublic") == 0)
		return g_build_filename(context->prefix, "drive_c", "users", "Public", NULL);
	if (g_strcmp0(name, "winProgramData") == 0)
		return g_build_filename(context->prefix, "drive_c", "ProgramData", NULL);
	if (g_strcmp0(name, "winDir") == 0)
		return g_build_filename(context->prefix, "drive_c", "windows", NULL);
	return NULL;
}

/* @pattern with every <placeholder> replaced; NULL when one is unknown */
static gchar *
substitute(
	const gchar       *pattern,
	const SaveContext *context,
	gboolean           windows
){
	GString *out = g_string_new(NULL);
	const gchar *p = pattern;

	while (*p != '\0')
	{
		const gchar *close;
		g_autofree gchar *name = NULL;
		g_autofree gchar *value = NULL;

		if (*p != '<' || (close = strchr(p, '>')) == NULL)
		{
			g_string_append_c(out, *p++);
			continue;
		}
		name = g_strndup(p + 1, (gsize)(close - p - 1));
		value = placeholder(name, context, windows);
		if (value == NULL || *value == '\0')
		{
			g_string_free(out, TRUE);
			return NULL;
		}
		g_string_append(out, value);
		p = close + 1;
	}
	/* Windows separators */
	g_strdelimit(out->str, "\\", '/');
	return g_string_free(out, FALSE);
}

static gboolean
is_glob(
	const gchar *segment
){
	return strpbrk(segment, "*?") != NULL;
}

/* @name matches @segment (a glob or a literal), case-blind on Windows */
static gboolean
segment_matches(
	const gchar *segment,
	const gchar *name,
	gboolean     windows
){
	g_autofree gchar *s = windows ? g_utf8_casefold(segment, -1) : g_strdup(segment);
	g_autofree gchar *n = windows ? g_utf8_casefold(name, -1) : g_strdup(name);

	if (!is_glob(segment))
		return g_strcmp0(s, n) == 0;
	return g_pattern_match_simple(s, n);
}

/* every directory under @dir, @dir included (for `**`) */
static void
all_dirs(
	const gchar *dir,
	GPtrArray   *out,
	guint        depth
){
	g_autoptr(GDir) handle = NULL;
	const gchar *name;

	g_ptr_array_add(out, g_strdup(dir));
	if (depth > 32 || out->len > MAX_MATCHES)
		return;
	handle = g_dir_open(dir, 0, NULL);
	while (handle != NULL && (name = g_dir_read_name(handle)) != NULL)
	{
		g_autofree gchar *child = g_build_filename(dir, name, NULL);

		if (g_file_test(child, G_FILE_TEST_IS_DIR) && !g_file_test(child, G_FILE_TEST_IS_SYMLINK))
			all_dirs(child, out, depth + 1);
	}
}

void
launch_save_expand(
	const gchar       *pattern,
	const SaveContext *context,
	gboolean           windows,
	GPtrArray         *out
){
	g_autofree gchar *path = NULL;
	g_auto(GStrv) segments = NULL;
	g_autoptr(GPtrArray) current = NULL;
	guint i;
	guint j;

	if (pattern == NULL || *pattern == '\0')
		return;
	/* a Windows path needs a prefix */
	if (windows && context->prefix == NULL)
		return;
	path = substitute(pattern, context, windows);
	if (path == NULL || !g_path_is_absolute(path))
		return;

	/* walk segment by segment from "/" */
	segments = g_strsplit(path + 1, "/", -1);
	current = g_ptr_array_new_with_free_func(g_free);
	g_ptr_array_add(current, g_strdup("/"));
	for (i = 0; segments[i] != NULL && current->len > 0; i++)
	{
		g_autoptr(GPtrArray) next = g_ptr_array_new_with_free_func(g_free);
		const gchar *segment = segments[i];

		if (*segment == '\0' || g_strcmp0(segment, ".") == 0)
			continue;
		if (g_strcmp0(segment, "..") == 0)
			return;     /* a manifest path never climbs */
		for (j = 0; j < current->len; j++)
		{
			const gchar *dir = g_ptr_array_index(current, j);

			if (g_strcmp0(segment, "**") == 0)
			{
				all_dirs(dir, next, 0);
				continue;
			}
			if (!is_glob(segment) && !windows)
			{
				gchar *child = g_build_filename(dir, segment, NULL);

				if (g_file_test(child, G_FILE_TEST_EXISTS))
					g_ptr_array_add(next, child);
				else
					g_free(child);
				continue;
			}
			/* a glob, or a Windows name in any case: list the folder */
			{
				g_autoptr(GDir) handle = g_dir_open(dir, 0, NULL);
				const gchar *name;

				while (handle != NULL && (name = g_dir_read_name(handle)) != NULL && next->len < MAX_MATCHES)
				{
					if (segment_matches(segment, name, windows))
						g_ptr_array_add(next, g_build_filename(dir, name, NULL));
				}
			}
		}
		g_ptr_array_unref(g_steal_pointer(&current));
		current = g_steal_pointer(&next);
	}
	for (i = 0; current != NULL && i < current->len; i++)
	{
		const gchar *found = g_ptr_array_index(current, i);

		/* never the whole home, prefix or root by a stray pattern */
		if (g_strcmp0(found, "/") == 0 || g_strcmp0(found, context->home) == 0 ||
		    g_strcmp0(found, context->prefix) == 0)
			continue;
		g_ptr_array_add(out, g_strdup(found));
	}
}

static gint
compare_strings(
	gconstpointer a,
	gconstpointer b
){
	return g_strcmp0(*(const gchar * const *)a, *(const gchar * const *)b);
}

void
launch_save_paths_normalize(
	GPtrArray *paths
){
	guint i;

	g_ptr_array_sort(paths, compare_strings);
	/* sorted, a path inside another follows it directly or later with the same prefix */
	for (i = 0; i < paths->len;)
	{
		const gchar *path = g_ptr_array_index(paths, i);
		gboolean inside = FALSE;
		guint j;

		for (j = 0; j < i && !inside; j++)
		{
			const gchar *outer = g_ptr_array_index(paths, j);
			gsize len = strlen(outer);

			inside = g_strcmp0(outer, path) == 0 ||
			         (g_str_has_prefix(path, outer) && (path[len] == '/' || g_strcmp0(outer, "/") == 0));
		}
		if (inside)
			g_ptr_array_remove_index(paths, i);
		else
			i++;
	}
}

/* every regular file under @path: "path\tsize\tmtime\tctime" lines */
static void
collect_files(
	const gchar *path,
	GPtrArray   *lines,
	guint        depth
){
	GStatBuf st;

	if (g_lstat(path, &st) != 0 || depth > 64)
		return;
	if (S_ISDIR(st.st_mode))
	{
		g_autoptr(GDir) dir = g_dir_open(path, 0, NULL);
		const gchar *name;

		while (dir != NULL && (name = g_dir_read_name(dir)) != NULL)
		{
			g_autofree gchar *child = g_build_filename(path, name, NULL);

			collect_files(child, lines, depth + 1);
		}
	}
	else if (S_ISREG(st.st_mode))
	{
		/* nanosecond times: a same-size rewrite within one second still differs */
		struct stat full;

		if (stat(path, &full) != 0)
			return;
		g_ptr_array_add(lines, g_strdup_printf("%s\t%" G_GINT64_FORMAT "\t%" G_GINT64_FORMAT ".%09ld\t%"
		                                       G_GINT64_FORMAT ".%09ld", path, (gint64)full.st_size,
		                                       (gint64)full.st_mtim.tv_sec, full.st_mtim.tv_nsec,
		                                       (gint64)full.st_ctim.tv_sec, full.st_ctim.tv_nsec));
	}
}

gchar *
launch_save_fingerprint(
	GPtrArray *paths,
	guint     *n_files
){
	g_autoptr(GPtrArray) lines = g_ptr_array_new_with_free_func(g_free);
	g_autoptr(GChecksum) sum = g_checksum_new(G_CHECKSUM_SHA256);
	guint i;

	for (i = 0; i < paths->len; i++)
		collect_files(g_ptr_array_index(paths, i), lines, 0);
	g_ptr_array_sort(lines, compare_strings);
	for (i = 0; i < lines->len; i++)
	{
		g_checksum_update(sum, (const guchar *)g_ptr_array_index(lines, i), -1);
		g_checksum_update(sum, (const guchar *)"\n", 1);
	}
	if (n_files != NULL)
		*n_files = lines->len;
	return g_strdup(g_checksum_get_string(sum));
}
