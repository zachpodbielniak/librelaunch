/* launch-provider-appimage.c - AppImages found in directories
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * An AppImage (type 2) is an ELF runtime with a squashfs image appended.
 * Scanning never runs it: the squashfs starts where the ELF ends (its
 * section header table is the last thing in it), and `unsquashfs -o
 * OFFSET` reads the embedded desktop entry and .DirIcon from there.
 */

#include <string.h>
#include <elf.h>
#include <glib/gstdio.h>
#include "librelaunch.h"

/* -- the ELF end -------------------------------------------------------------- */

/* an unsigned field of @n bytes in the given byte order */
static guint64
read_uint(
	const guchar *p,
	guint         n,
	gboolean      big
){
	guint64 value;
	guint i;

	value = 0;
	for (i = 0; i < n; i++)
		value |= (guint64)p[big ? n - 1 - i : i] << (8 * i);
	return value;
}

/**
 * launch_appimage_get_payload_offset:
 * @path: an AppImage
 * @offset: (out): where the appended squashfs starts
 * @error: return location for a #GError
 *
 * Reads only the ELF header: the payload starts at the end of the section
 * header table (`e_shoff + e_shentsize * e_shnum`), for 32- and 64-bit
 * runtimes of either byte order.
 *
 * Returns: %TRUE if @path is an ELF file and the offset is inside it
 */
gboolean
launch_appimage_get_payload_offset(
	const gchar  *path,
	goffset      *offset,
	GError      **error
){
	g_autoptr(GFile) file = NULL;
	g_autoptr(GFileInputStream) in = NULL;
	g_autoptr(GFileInfo) info = NULL;
	guchar header[64];
	gsize got;
	gboolean big;
	guint64 shoff;
	guint64 shentsize;
	guint64 shnum;
	guint64 end;

	g_return_val_if_fail(path != NULL && offset != NULL, FALSE);

	file = g_file_new_for_path(path);
	in = g_file_read(file, NULL, error);
	if (in == NULL ||
	    !g_input_stream_read_all(G_INPUT_STREAM(in), header, sizeof(header), &got, NULL, error))
		return FALSE;
	if (got < 52 || memcmp(header, ELFMAG, SELFMAG) != 0)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "%s is not an ELF file", path);
		return FALSE;
	}

	/* fields read byte by byte in the file's own order */
	big = header[EI_DATA] == ELFDATA2MSB;
#define RD(off, n) read_uint(header + (off), (n), big)
	if (header[EI_CLASS] == ELFCLASS64)
	{
		if (got < 64)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "%s: truncated ELF header", path);
			return FALSE;
		}
		shoff = RD(0x28, 8);
		shentsize = RD(0x3A, 2);
		shnum = RD(0x3C, 2);
	}
	else
	{
		shoff = RD(0x20, 4);
		shentsize = RD(0x2E, 2);
		shnum = RD(0x30, 2);
	}
#undef RD
	end = shoff + shentsize * shnum;

	info = g_file_query_info(file, G_FILE_ATTRIBUTE_STANDARD_SIZE, G_FILE_QUERY_INFO_NONE, NULL, error);
	if (info == NULL)
		return FALSE;
	if (shoff == 0 || end > (guint64)g_file_info_get_size(info))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "%s: no payload after the ELF runtime", path);
		return FALSE;
	}
	*offset = (goffset)end;
	return TRUE;
}

/* -- titles -------------------------------------------------------------------- */

/* whether @word looks like a version ("1.2.3", "v2", "0.9-beta") */
static gboolean
is_version(
	const gchar *word
){
	if (*word == 'v' || *word == 'V')
		word++;
	return g_ascii_isdigit(*word);
}

/**
 * launch_appimage_title_from_filename:
 * @filename: an AppImage's file name ("Krita-5.2.2-x86_64.AppImage")
 *
 * A readable title when the AppImage has no desktop entry: the extension,
 * the architecture and version-looking parts are dropped and separators
 * become spaces ("Krita").
 *
 * Returns: (transfer full): the title
 */
gchar *
launch_appimage_title_from_filename(
	const gchar *filename
){
	static const gchar *arches[] = { "x86_64", "x86", "amd64", "aarch64", "arm64", "i386", "i686", "armhf", "x64" };
	g_autofree gchar *base = NULL;
	g_autofree gchar *lower = NULL;
	g_auto(GStrv) words = NULL;
	GString *title;
	guint i;
	guint j;

	base = g_path_get_basename(filename);
	lower = g_ascii_strdown(base, -1);
	if (g_str_has_suffix(lower, ".appimage"))
		base[strlen(base) - strlen(".appimage")] = '\0';
	words = g_strsplit_set(base, "-_ ", -1);
	title = g_string_new(NULL);
	for (i = 0; words[i] != NULL; i++)
	{
		gboolean skip;

		if (*words[i] == '\0' || (i > 0 && is_version(words[i])))
			continue;
		skip = FALSE;
		for (j = 0; j < G_N_ELEMENTS(arches) && !skip; j++)
			skip = g_ascii_strcasecmp(words[i], arches[j]) == 0;
		if (skip)
			continue;
		if (title->len > 0)
			g_string_append_c(title, ' ');
		g_string_append(title, words[i]);
	}
	if (title->len == 0)
		g_string_append(title, base);
	return g_string_free(title, FALSE);
}

/* -- the provider ------------------------------------------------------------------ */

#define LAUNCH_TYPE_APPIMAGE_PROVIDER (launch_appimage_provider_get_type ())
G_DECLARE_FINAL_TYPE(LaunchAppimageProvider, launch_appimage_provider, LAUNCH, APPIMAGE_PROVIDER, LaunchProvider)

struct _LaunchAppimageProvider
{
	LaunchProvider parent_instance;
};

static void launch_appimage_provider_importer_init(LaunchImporterInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(LaunchAppimageProvider, launch_appimage_provider, LAUNCH_TYPE_PROVIDER,
                              G_IMPLEMENT_INTERFACE(LAUNCH_TYPE_IMPORTER, launch_appimage_provider_importer_init))

static const gchar *
appimage_get_id(
	LaunchProvider *self
){
	(void)self;
	return LAUNCH_PROVIDER_APPIMAGE;
}

static const gchar *
appimage_get_name(
	LaunchProvider *self
){
	(void)self;
	return "AppImage";
}

/* the AppImage itself is the program; it must be executable */
static LaunchCommand *
appimage_build_command(
	LaunchProvider  *self,
	LaunchItem      *item,
	LaunchProfile   *profile,
	GError         **error
){
	const gchar *argv[2];
	const gchar *path;

	(void)self;
	(void)profile;
	path = launch_item_get_provider_ref(item);
	if (!g_file_test(path, G_FILE_TEST_IS_REGULAR))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "%s no longer exists", path);
		return NULL;
	}
	if (!g_file_test(path, G_FILE_TEST_IS_EXECUTABLE))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "%s is not executable (chmod +x it)", path);
		return NULL;
	}
	argv[0] = path;
	argv[1] = NULL;
	return launch_command_new(argv);
}

/* runs unsquashfs on @path's payload into @dest for @names */
static gboolean
unsquash(
	const gchar         *unsquashfs,
	const gchar         *path,
	const gchar         *offset,
	const gchar         *dest,
	gboolean             follow,
	const gchar * const *names,
	GCancellable        *cancellable
){
	g_autoptr(GSubprocess) process = NULL;
	g_autoptr(GPtrArray) argv = NULL;
	guint i;

	argv = g_ptr_array_new();
	g_ptr_array_add(argv, (gpointer)unsquashfs);
	g_ptr_array_add(argv, (gpointer)"-q");
	g_ptr_array_add(argv, (gpointer)"-n");
	g_ptr_array_add(argv, (gpointer)"-no");
	g_ptr_array_add(argv, (gpointer)"-f");
	if (follow)
		g_ptr_array_add(argv, (gpointer)"-follow");
	g_ptr_array_add(argv, (gpointer)"-o");
	g_ptr_array_add(argv, (gpointer)offset);
	g_ptr_array_add(argv, (gpointer)"-d");
	g_ptr_array_add(argv, (gpointer)dest);
	g_ptr_array_add(argv, (gpointer)path);
	for (i = 0; names[i] != NULL; i++)
		g_ptr_array_add(argv, (gpointer)names[i]);
	g_ptr_array_add(argv, NULL);
	process = g_subprocess_newv((const gchar * const *)argv->pdata,
	                            G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL);
	return process != NULL && g_subprocess_wait(process, cancellable, NULL);
}

/*
 * extract_payload:
 *
 * Unpacks the embedded desktop entry and .DirIcon of @path into a fresh
 * directory with unsquashfs at the payload offset.  Two passes: wildcards
 * do not combine with -follow, and .DirIcon is usually a symlink, so its
 * target is extracted by name in a second pass (a target leaving the
 * image with ".." is refused).  Returns the directory, or NULL when
 * unsquashfs is missing or fails: the AppImage is still listed, with a
 * title from its file name.
 */
static gchar *
extract_payload(
	const gchar  *path,
	GCancellable *cancellable
){
	const gchar *first[] = { "*.desktop", ".DirIcon", NULL };
	g_autofree gchar *unsquashfs = NULL;
	g_autofree gchar *offset_text = NULL;
	g_autofree gchar *dest = NULL;
	g_autofree gchar *link = NULL;
	g_autofree gchar *tmp = NULL;
	g_autofree gchar *dir_icon = NULL;
	goffset offset;

	unsquashfs = g_find_program_in_path("unsquashfs");
	if (unsquashfs == NULL || !launch_appimage_get_payload_offset(path, &offset, NULL))
		return NULL;
	tmp = g_dir_make_tmp("librelaunch-appimage-XXXXXX", NULL);
	if (tmp == NULL)
		return NULL;
	dest = g_build_filename(tmp, "root", NULL);
	offset_text = g_strdup_printf("%" G_GOFFSET_FORMAT, offset);
	if (!unsquash(unsquashfs, path, offset_text, dest, FALSE, first, cancellable) ||
	    !g_file_test(dest, G_FILE_TEST_IS_DIR))
	{
		g_rmdir(tmp);
		return NULL;
	}

	dir_icon = g_build_filename(dest, ".DirIcon", NULL);
	link = g_file_read_link(dir_icon, NULL);
	if (link != NULL)
	{
		const gchar *target = link;
		const gchar *second[2];

		while (*target == '/')
			target++;
		if (g_str_has_prefix(target, "./"))
			target += 2;
		if (*target != '\0' && strstr(target, "..") == NULL)
		{
			second[0] = target;
			second[1] = NULL;
			unsquash(unsquashfs, path, offset_text, dest, TRUE, second, cancellable);
		}
	}
	return g_steal_pointer(&tmp);
}

/* removes the extraction directory (two levels: tmp/root/files) */
static void
remove_tree(
	const gchar *dir
){
	g_autoptr(GDir) handle = NULL;
	const gchar *name;

	handle = g_dir_open(dir, 0, NULL);
	while (handle != NULL && (name = g_dir_read_name(handle)) != NULL)
	{
		g_autofree gchar *child = g_build_filename(dir, name, NULL);

		if (g_file_test(child, G_FILE_TEST_IS_DIR) && !g_file_test(child, G_FILE_TEST_IS_SYMLINK))
			remove_tree(child);
		else
			g_unlink(child);
	}
	g_rmdir(dir);
}

/*
 * icon_cache_path:
 *
 * Where an AppImage's icon is kept: keyed by path, size and mtime, so a
 * new version of the file gets a fresh icon.
 */
static gchar *
icon_cache_path(
	const gchar *path
){
	g_autofree gchar *key = NULL;
	g_autofree gchar *hash = NULL;
	g_autofree gchar *name = NULL;
	GStatBuf st;

	if (g_stat(path, &st) != 0)
		return NULL;
	key = g_strdup_printf("%s\n%" G_GINT64_FORMAT "\n%" G_GINT64_FORMAT, path, (gint64)st.st_size,
	                      (gint64)st.st_mtime);
	hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, key, -1);
	name = g_strdup_printf("appimage-%s.png", hash);
	return g_build_filename(g_get_user_cache_dir(), "librelaunch", "icons", name, NULL);
}

/*
 * describe_appimage:
 *
 * Builds the scan result: title, description and kind from the embedded
 * desktop entry when there is one, the icon copied out of the image into
 * the icon cache.
 */
static LaunchScanResult *
describe_appimage(
	const gchar  *path,
	GCancellable *cancellable
){
	g_autofree gchar *extracted = NULL;
	g_autofree gchar *fallback_title = NULL;
	g_autofree gchar *cached_icon = NULL;
	LaunchScanResult *result;

	fallback_title = launch_appimage_title_from_filename(path);
	result = launch_scan_result_new(path, fallback_title, LAUNCH_ITEM_KIND_APP);

	/* an icon extracted before for this exact file */
	cached_icon = icon_cache_path(path);
	extracted = extract_payload(path, cancellable);
	if (extracted == NULL)
	{
		if (cached_icon != NULL && g_file_test(cached_icon, G_FILE_TEST_IS_REGULAR))
			result->icon = g_strdup(cached_icon);
		return result;
	}

	{
		g_autofree gchar *root = g_build_filename(extracted, "root", NULL);
		g_autofree gchar *dir_icon = g_build_filename(root, ".DirIcon", NULL);
		g_autoptr(GDir) handle = g_dir_open(root, 0, NULL);
		const gchar *name;

		/* the first desktop entry names the app; read with GKeyFile because
		 * GIO refuses entries whose Exec program is not installed, and an
		 * AppImage's program is inside the image */
		while (handle != NULL && (name = g_dir_read_name(handle)) != NULL)
		{
			g_autofree gchar *entry = NULL;
			g_autofree gchar *entry_name = NULL;
			g_autofree gchar *comment = NULL;
			g_autofree gchar *categories = NULL;
			g_autoptr(GKeyFile) keys = NULL;

			if (!g_str_has_suffix(name, ".desktop"))
				continue;
			entry = g_build_filename(root, name, NULL);
			keys = g_key_file_new();
			if (!g_key_file_load_from_file(keys, entry, G_KEY_FILE_NONE, NULL))
				continue;
			entry_name = g_key_file_get_locale_string(keys, G_KEY_FILE_DESKTOP_GROUP, G_KEY_FILE_DESKTOP_KEY_NAME,
			                                          NULL, NULL);
			if (entry_name == NULL || *entry_name == '\0')
				continue;
			g_free(result->title);
			result->title = g_steal_pointer(&entry_name);
			comment = g_key_file_get_locale_string(keys, G_KEY_FILE_DESKTOP_GROUP, G_KEY_FILE_DESKTOP_KEY_COMMENT,
			                                       NULL, NULL);
			result->description = g_steal_pointer(&comment);
			categories = g_key_file_get_string(keys, G_KEY_FILE_DESKTOP_GROUP, G_KEY_FILE_DESKTOP_KEY_CATEGORIES,
			                                   NULL);
			if (categories != NULL && strstr(categories, "Game") != NULL)
				result->kind = LAUNCH_ITEM_KIND_GAME;
			break;
		}

		/* keep the icon: the extraction directory is temporary */
		if (cached_icon != NULL && g_file_test(dir_icon, G_FILE_TEST_IS_REGULAR))
		{
			g_autofree gchar *icon_dir = g_path_get_dirname(cached_icon);
			g_autoptr(GFile) from = g_file_new_for_path(dir_icon);
			g_autoptr(GFile) to = g_file_new_for_path(cached_icon);

			g_mkdir_with_parents(icon_dir, 0700);
			if (g_file_copy(from, to, G_FILE_COPY_OVERWRITE, cancellable, NULL, NULL, NULL))
				result->icon = g_strdup(cached_icon);
		}
	}
	remove_tree(extracted);
	return result;
}

/* every *.AppImage (any case) directly inside the configured directories */
static GPtrArray *
appimage_scan(
	LaunchImporter  *importer,
	GCancellable    *cancellable,
	GError         **error
){
	LaunchConfig *config;
	GPtrArray *results;
	guint i;

	config = launch_provider_get_config(LAUNCH_PROVIDER(importer));
	results = g_ptr_array_new_with_free_func((GDestroyNotify)launch_scan_result_free);
	for (i = 0; config->providers.appimage_dirs[i] != NULL; i++)
	{
		g_autofree gchar *dir = launch_config_expand_path(config->providers.appimage_dirs[i]);
		g_autoptr(GDir) handle = g_dir_open(dir, 0, NULL);
		const gchar *name;

		while (handle != NULL && (name = g_dir_read_name(handle)) != NULL)
		{
			g_autofree gchar *lower = g_ascii_strdown(name, -1);
			g_autofree gchar *path = NULL;

			if (g_cancellable_set_error_if_cancelled(cancellable, error))
			{
				g_ptr_array_unref(results);
				return NULL;
			}
			if (!g_str_has_suffix(lower, ".appimage"))
				continue;
			path = g_build_filename(dir, name, NULL);
			if (!g_file_test(path, G_FILE_TEST_IS_REGULAR))
				continue;
			g_ptr_array_add(results, describe_appimage(path, cancellable));
		}
	}
	return results;
}

/* the AppImage directories */
static gchar **
appimage_watch_paths(
	LaunchImporter *importer
){
	LaunchConfig *config = launch_provider_get_config(LAUNCH_PROVIDER(importer));
	GPtrArray *paths = g_ptr_array_new();
	guint i;

	for (i = 0; config->providers.appimage_dirs != NULL && config->providers.appimage_dirs[i] != NULL; i++)
		g_ptr_array_add(paths, launch_config_expand_path(config->providers.appimage_dirs[i]));
	g_ptr_array_add(paths, NULL);
	return (gchar **)g_ptr_array_free(paths, FALSE);
}

static void
launch_appimage_provider_importer_init(
	LaunchImporterInterface *iface
){
	iface->scan = appimage_scan;
	iface->get_watch_paths = appimage_watch_paths;
}

static void
launch_appimage_provider_class_init(
	LaunchAppimageProviderClass *klass
){
	LaunchProviderClass *provider_class;

	provider_class = LAUNCH_PROVIDER_CLASS(klass);
	provider_class->get_id = appimage_get_id;
	provider_class->get_name = appimage_get_name;
	provider_class->build_command = appimage_build_command;
}

static void
launch_appimage_provider_init(
	LaunchAppimageProvider *self
){
	(void)self;
}

/**
 * launch_appimage_provider_new:
 * @config: (nullable): the configuration (`providers.appimage.dirs`)
 *
 * The "appimage" provider: AppImages in the configured directories.  The
 * item reference is the file's path.  Scans without executing anything.
 *
 * Returns: (transfer full): the provider
 */
LaunchProvider *
launch_appimage_provider_new(
	LaunchConfig *config
){
	return g_object_new(LAUNCH_TYPE_APPIMAGE_PROVIDER, "config", config, NULL);
}
