/* launch-save-archive.c - save-game backups as archives (libarchive)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A backup is one archive in the chosen format (tar.zst, tar.gz, tar.xz,
 * tar.bz2, tar or zip) laid out as:
 *
 *   librelaunch-backup.yaml   first: the item, and where each root came from
 *   saves/0/...               the first save location (a folder's contents)
 *   saves/1                   a location that is a single file
 *
 * The YAML records each root's absolute path and, under the home folder,
 * its "~/..." form, so a backup restores into another user's home.  Restore
 * reads the YAML, then writes every entry under the root it belongs to,
 * refusing absolute names, "..", and links: an archive cannot write outside
 * the save folders it names.  Symbolic links are not backed up.
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <archive.h>
#include <archive_entry.h>
#include <glib/gstdio.h>
#include <yaml-glib.h>

#include "saves/launch-saves-private.h"

#define BACKUP_MANIFEST "librelaunch-backup.yaml"
#define BACKUP_VERSION  (1)
#define COPY_CHUNK      (64 * 1024)
/* the manifest is small; anything larger is not ours */
#define MAX_MANIFEST    (1024 * 1024)

/**
 * launch_save_format_extension:
 * @format: a `saves.format` value
 *
 * Returns: the file extension, without a dot ("tar.zst")
 */
const gchar *
launch_save_format_extension(
	const gchar *format
){
	static const gchar * const known[] = { "tar.zst", "tar.gz", "tar.xz", "tar.bz2", "tar", "zip", NULL };

	return format != NULL && g_strv_contains(known, format) ? format : "tar.zst";
}

/* a YAML double-quoted scalar */
static void
append_quoted(
	GString     *out,
	const gchar *text
){
	const gchar *p;

	g_string_append_c(out, '"');
	for (p = text; *p != '\0'; p++)
	{
		guchar c = (guchar)*p;

		if (c == '"' || c == '\\')
			g_string_append_printf(out, "\\%c", c);
		else if (c == '\n')
			g_string_append(out, "\\n");
		else if (c == '\t')
			g_string_append(out, "\\t");
		else if (c < 0x20)
			g_string_append_printf(out, "\\x%02x", c);
		else
			g_string_append_c(out, (gchar)c);
	}
	g_string_append_c(out, '"');
}

/* sets up @a for @format at @level (0: the format's default) */
static gboolean
set_format(
	struct archive  *a,
	const gchar     *format,
	gint             level,
	GError         **error
){
	gint rc;
	const gchar *filter = NULL;

	if (g_strcmp0(format, "zip") == 0)
	{
		rc = archive_write_set_format_zip(a);
		filter = "zip";
	}
	else
	{
		rc = archive_write_set_format_pax_restricted(a);
		if (rc == ARCHIVE_OK && g_strcmp0(format, "tar.gz") == 0)
		{
			rc = archive_write_add_filter_gzip(a);
			filter = "gzip";
		}
		else if (rc == ARCHIVE_OK && g_strcmp0(format, "tar.xz") == 0)
		{
			rc = archive_write_add_filter_xz(a);
			filter = "xz";
		}
		else if (rc == ARCHIVE_OK && g_strcmp0(format, "tar.bz2") == 0)
		{
			rc = archive_write_add_filter_bzip2(a);
			filter = "bzip2";
		}
		else if (rc == ARCHIVE_OK && g_strcmp0(format, "tar.zst") == 0)
		{
			rc = archive_write_add_filter_zstd(a);
			filter = "zstd";
		}
	}
	if (rc != ARCHIVE_OK)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_SUPPORTED, "cannot write %s archives: %s", format,
		            archive_error_string(a));
		return FALSE;
	}
	if (level > 0 && filter != NULL)
	{
		g_autofree gchar *option = NULL;
		gint max = g_strcmp0(filter, "zstd") == 0 ? 22 : 9;

		option = g_strdup_printf("%s:compression-level=%d", filter, MIN(level, max));
		if (archive_write_set_options(a, option) != ARCHIVE_OK)
			g_debug("saves: %s: %s", option, archive_error_string(a));
	}
	return TRUE;
}

static gboolean
write_failed(
	struct archive  *a,
	const gchar     *what,
	GError         **error
){
	g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot write the backup (%s): %s", what,
	            archive_error_string(a) != NULL ? archive_error_string(a) : g_strerror(errno));
	return FALSE;
}

/* one file or folder entry, named @name, from @path */
static gboolean
add_entry(
	struct archive  *a,
	const gchar     *path,
	const gchar     *name,
	guint           *n_files,
	GError         **error
){
	struct archive_entry *entry;
	GStatBuf st;
	gboolean ok = TRUE;

	if (g_lstat(path, &st) != 0 || (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode)))
		return TRUE;     /* gone meanwhile, a link or a device: skipped */
	entry = archive_entry_new();
	archive_entry_set_pathname(entry, name);
	archive_entry_copy_stat(entry, &st);
	if (archive_write_header(a, entry) != ARCHIVE_OK)
		ok = write_failed(a, name, error);
	else if (S_ISREG(st.st_mode))
	{
		FILE *file = g_fopen(path, "rb");
		gchar buffer[COPY_CHUNK];
		gsize n;

		if (file == NULL)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot read %s: %s", path, g_strerror(errno));
			ok = FALSE;
		}
		while (ok && (n = fread(buffer, 1, sizeof(buffer), file)) > 0)
		{
			if (archive_write_data(a, buffer, n) < 0)
				ok = write_failed(a, name, error);
		}
		if (file != NULL)
			fclose(file);
		if (ok && n_files != NULL)
			(*n_files)++;
	}
	archive_entry_free(entry);
	return ok;
}

/* a folder's contents under @prefix, recursively */
static gboolean
add_tree(
	struct archive  *a,
	const gchar     *dir,
	const gchar     *prefix,
	guint           *n_files,
	guint            depth,
	GError         **error
){
	g_autoptr(GDir) handle = g_dir_open(dir, 0, NULL);
	const gchar *name;

	if (depth > 64)
		return TRUE;
	while (handle != NULL && (name = g_dir_read_name(handle)) != NULL)
	{
		g_autofree gchar *child = g_build_filename(dir, name, NULL);
		g_autofree gchar *entry_name = g_strdup_printf("%s/%s", prefix, name);
		GStatBuf st;

		if (g_lstat(child, &st) != 0)
			continue;
		if (!add_entry(a, child, entry_name, n_files, error))
			return FALSE;
		if (S_ISDIR(st.st_mode) && !add_tree(a, child, entry_name, n_files, depth + 1, error))
			return FALSE;
	}
	return TRUE;
}

gboolean
launch_save_archive_write(
	const gchar  *archive,
	const gchar  *format,
	gint          level,
	const gchar  *item_id,
	const gchar  *title,
	GPtrArray    *paths,
	guint        *n_files,
	GError      **error
){
	g_autofree gchar *tmp = g_strdup_printf("%s.part", archive);
	g_autofree gchar *dir = g_path_get_dirname(archive);
	g_autoptr(GString) manifest = g_string_new(NULL);
	const gchar *home = g_get_home_dir();
	gchar *real_home;
	struct archive *a;
	struct archive_entry *entry;
	gboolean ok = TRUE;
	guint files = 0;
	guint i;

	if (g_mkdir_with_parents(dir, 0700) != 0)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot create %s: %s", dir, g_strerror(errno));
		return FALSE;
	}

	/* the record of where each root came from */
	g_string_append_printf(manifest, "librelaunch_save_backup: %d\nitem: ", BACKUP_VERSION);
	append_quoted(manifest, item_id);
	g_string_append(manifest, "\ntitle: ");
	append_quoted(manifest, title != NULL ? title : "");
	g_string_append_printf(manifest, "\ncreated: %" G_GINT64_FORMAT "\nroots:\n", g_get_real_time() / G_USEC_PER_SEC);
	/* the home folder as written and as resolved (/home/me may be /var/home/me) */
	real_home = home != NULL ? realpath(home, NULL) : NULL;
	for (i = 0; i < paths->len; i++)
	{
		const gchar *path = g_ptr_array_index(paths, i);
		const gchar *under = NULL;
		gsize home_len = home != NULL ? strlen(home) : 0;
		gsize real_len = real_home != NULL ? strlen(real_home) : 0;

		if (home_len > 1 && g_str_has_prefix(path, home) && path[home_len] == '/')
			under = path + home_len;
		else if (real_len > 1 && g_str_has_prefix(path, real_home) && path[real_len] == '/')
			under = path + real_len;
		g_string_append_printf(manifest, "  - index: %u\n    kind: %s\n    path: ", i,
		                       g_file_test(path, G_FILE_TEST_IS_DIR) ? "dir" : "file");
		append_quoted(manifest, path);
		g_string_append_c(manifest, '\n');
		if (under != NULL)
		{
			g_autofree gchar *relative = g_strconcat("~", under, NULL);

			g_string_append(manifest, "    home_path: ");
			append_quoted(manifest, relative);
			g_string_append_c(manifest, '\n');
		}
	}

	free(real_home);

	a = archive_write_new();
	if (!set_format(a, format, level, error))
	{
		archive_write_free(a);
		return FALSE;
	}
	if (archive_write_open_filename(a, tmp) != ARCHIVE_OK)
	{
		ok = write_failed(a, tmp, error);
		archive_write_free(a);
		return ok;
	}

	/* the manifest first, so a restore knows the roots before any file */
	entry = archive_entry_new();
	archive_entry_set_pathname(entry, BACKUP_MANIFEST);
	archive_entry_set_filetype(entry, AE_IFREG);
	archive_entry_set_perm(entry, 0600);
	archive_entry_set_size(entry, (la_int64_t)manifest->len);
	archive_entry_set_mtime(entry, g_get_real_time() / G_USEC_PER_SEC, 0);
	if (archive_write_header(a, entry) != ARCHIVE_OK ||
	    archive_write_data(a, manifest->str, manifest->len) < 0)
		ok = write_failed(a, BACKUP_MANIFEST, error);
	archive_entry_free(entry);

	for (i = 0; ok && i < paths->len; i++)
	{
		const gchar *path = g_ptr_array_index(paths, i);
		g_autofree gchar *name = g_strdup_printf("saves/%u", i);

		ok = add_entry(a, path, name, &files, error) &&
		     (!g_file_test(path, G_FILE_TEST_IS_DIR) || add_tree(a, path, name, &files, 0, error));
	}
	if (archive_write_close(a) != ARCHIVE_OK && ok)
		ok = write_failed(a, tmp, error);
	archive_write_free(a);
	if (ok && g_rename(tmp, archive) != 0)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot write %s: %s", archive, g_strerror(errno));
		ok = FALSE;
	}
	if (!ok)
		g_unlink(tmp);
	else if (n_files != NULL)
		*n_files = files;
	return ok;
}

/* -- restoring ------------------------------------------------------------- */

typedef struct
{
	gchar   *dest;   /* where it goes now */
	gboolean dir;
} Root;

static void
root_free(
	gpointer data
){
	Root *root = data;

	g_free(root->dest);
	g_free(root);
}

/* the roots of a backup's manifest */
static GPtrArray *
read_roots(
	const gchar  *text,
	gsize         length,
	GError      **error
){
	g_autoptr(YamlParser) parser = yaml_parser_new();
	g_autoptr(GError) local = NULL;
	GPtrArray *roots;
	YamlNode *root;
	YamlNode *list;
	YamlMapping *top;
	guint i;

	if (!yaml_parser_load_from_data(parser, text, (gssize)length, &local) ||
	    (root = yaml_parser_get_root(parser)) == NULL || yaml_node_get_node_type(root) != YAML_NODE_MAPPING)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "not a librelaunch backup (%s)",
		            local != NULL ? local->message : "no manifest");
		return NULL;
	}
	top = yaml_node_get_mapping(root);
	list = yaml_mapping_get_member(top, "roots");
	if (yaml_mapping_get_member(top, "librelaunch_save_backup") == NULL || list == NULL ||
	    yaml_node_get_node_type(list) != YAML_NODE_SEQUENCE)
	{
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "not a librelaunch backup");
		return NULL;
	}
	roots = g_ptr_array_new_with_free_func(root_free);
	for (i = 0; i < yaml_sequence_get_length(yaml_node_get_sequence(list)); i++)
	{
		YamlNode *node = yaml_sequence_get_element(yaml_node_get_sequence(list), i);
		YamlMapping *map;
		YamlNode *path;
		YamlNode *home_path;
		YamlNode *kind;
		Root *r;

		if (yaml_node_get_node_type(node) != YAML_NODE_MAPPING)
			continue;
		map = yaml_node_get_mapping(node);
		path = yaml_mapping_get_member(map, "path");
		home_path = yaml_mapping_get_member(map, "home_path");
		kind = yaml_mapping_get_member(map, "kind");
		r = g_new0(Root, 1);
		/* under the home folder: this user's home now */
		if (home_path != NULL && yaml_node_get_node_type(home_path) == YAML_NODE_SCALAR &&
		    g_str_has_prefix(yaml_node_get_scalar(home_path), "~/"))
			r->dest = g_build_filename(g_get_home_dir(), yaml_node_get_scalar(home_path) + 2, NULL);
		else if (path != NULL && yaml_node_get_node_type(path) == YAML_NODE_SCALAR)
			r->dest = g_strdup(yaml_node_get_scalar(path));
		r->dir = kind != NULL && yaml_node_get_node_type(kind) == YAML_NODE_SCALAR &&
		         g_strcmp0(yaml_node_get_scalar(kind), "dir") == 0;
		if (r->dest == NULL || !g_path_is_absolute(r->dest))
		{
			root_free(r);
			g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "a backup root has no usable path");
			g_ptr_array_unref(roots);
			return NULL;
		}
		g_ptr_array_add(roots, r);
	}
	return roots;
}

/* "saves/N/rest" into the destination; NULL for anything unsafe */
static gchar *
destination(
	GPtrArray   *roots,
	const gchar *name,
	gboolean    *is_root
){
	g_auto(GStrv) parts = NULL;
	gchar *end = NULL;
	guint64 index;
	Root *root;
	guint i;

	*is_root = FALSE;
	if (!g_str_has_prefix(name, "saves/"))
		return NULL;
	index = g_ascii_strtoull(name + 6, &end, 10);
	if (end == name + 6 || index >= roots->len || (*end != '\0' && *end != '/'))
		return NULL;
	root = g_ptr_array_index(roots, (guint)index);
	if (*end == '\0' || g_strcmp0(end, "/") == 0)
	{
		*is_root = TRUE;
		return g_strdup(root->dest);
	}
	if (!root->dir)
		return NULL;
	/* no absolute names, no "..", no empty segments */
	parts = g_strsplit(end + 1, "/", -1);
	for (i = 0; parts[i] != NULL; i++)
	{
		if (g_strcmp0(parts[i], "..") == 0 || g_strcmp0(parts[i], ".") == 0 ||
		    (*parts[i] == '\0' && parts[i + 1] != NULL))
			return NULL;
	}
	return g_build_filename(root->dest, end + 1, NULL);
}

gboolean
launch_save_archive_restore(
	const gchar  *archive,
	gboolean      dry_run,
	GPtrArray    *restored,
	GError      **error
){
	g_autoptr(GPtrArray) roots = NULL;
	struct archive *a;
	struct archive *disk = NULL;
	struct archive_entry *entry;
	gboolean ok = TRUE;
	gint rc = ARCHIVE_OK;

	a = archive_read_new();
	archive_read_support_filter_all(a);
	archive_read_support_format_tar(a);
	archive_read_support_format_zip(a);
	if (archive_read_open_filename(a, archive, COPY_CHUNK) != ARCHIVE_OK)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot open %s: %s", archive, archive_error_string(a));
		archive_read_free(a);
		return FALSE;
	}
	if (!dry_run)
	{
		disk = archive_write_disk_new();
		archive_write_disk_set_options(disk, ARCHIVE_EXTRACT_TIME | ARCHIVE_EXTRACT_PERM |
		                                     ARCHIVE_EXTRACT_SECURE_SYMLINKS | ARCHIVE_EXTRACT_SECURE_NODOTDOT);
	}
	while (ok && (rc = archive_read_next_header(a, &entry)) == ARCHIVE_OK)
	{
		const gchar *name = archive_entry_pathname(entry);
		g_autofree gchar *dest = NULL;
		gboolean is_root;

		/* the manifest comes first */
		if (roots == NULL)
		{
			g_autofree gchar *text = NULL;
			la_int64_t size = archive_entry_size(entry);
			la_ssize_t got;

			if (g_strcmp0(name, BACKUP_MANIFEST) != 0 || size <= 0 || size > MAX_MANIFEST)
			{
				g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "%s is not a librelaunch backup", archive);
				ok = FALSE;
				break;
			}
			text = g_malloc0((gsize)size + 1);
			got = archive_read_data(a, text, (gsize)size);
			roots = got == size ? read_roots(text, (gsize)size, error) : NULL;
			if (roots == NULL)
			{
				if (got != size)
					g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot read %s", archive);
				ok = FALSE;
			}
			continue;
		}
		dest = destination(roots, name, &is_root);
		if (dest == NULL || (archive_entry_filetype(entry) != AE_IFREG && archive_entry_filetype(entry) != AE_IFDIR))
		{
			g_warning("saves: %s: skipping %s", archive, name);
			continue;
		}
		if (restored != NULL && archive_entry_filetype(entry) == AE_IFREG)
			g_ptr_array_add(restored, g_strdup(dest));
		if (dry_run)
			continue;
		{
			g_autofree gchar *parent = g_path_get_dirname(dest);

			if (g_mkdir_with_parents(parent, 0700) != 0)
			{
				g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot create %s: %s", parent, g_strerror(errno));
				ok = FALSE;
				break;
			}
		}
		archive_entry_set_pathname(entry, dest);
		archive_entry_set_hardlink(entry, NULL);
		if (archive_write_header(disk, entry) != ARCHIVE_OK)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot restore %s: %s", dest, archive_error_string(disk));
			ok = FALSE;
			break;
		}
		if (archive_entry_size(entry) > 0)
		{
			const void *block;
			size_t size;
			la_int64_t offset;

			while ((rc = archive_read_data_block(a, &block, &size, &offset)) == ARCHIVE_OK)
			{
				if (archive_write_data_block(disk, block, size, offset) != ARCHIVE_OK)
				{
					g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot restore %s: %s", dest,
					            archive_error_string(disk));
					ok = FALSE;
					break;
				}
			}
			if (ok && rc != ARCHIVE_EOF)
			{
				g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot read %s: %s", archive, archive_error_string(a));
				ok = FALSE;
			}
		}
		if (ok && archive_write_finish_entry(disk) != ARCHIVE_OK)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot restore %s: %s", dest, archive_error_string(disk));
			ok = FALSE;
		}
	}
	/* a damaged or truncated archive ends the loop with an error, not EOF */
	if (ok && rc != ARCHIVE_EOF && rc != ARCHIVE_OK)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot read %s: %s", archive, archive_error_string(a));
		ok = FALSE;
	}
	if (ok && roots == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "%s is empty", archive);
		ok = FALSE;
	}
	if (disk != NULL)
	{
		archive_write_close(disk);
		archive_write_free(disk);
	}
	archive_read_free(a);
	return ok;
}
