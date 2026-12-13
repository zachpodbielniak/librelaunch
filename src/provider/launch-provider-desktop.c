/* launch-provider-desktop.c - desktop entries: the system and flatpak
 *                             providers, and the path provider
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include <string.h>
#include <gio/gdesktopappinfo.h>
#include "librelaunch.h"

/* -- Exec= handling ---------------------------------------------------------- */

/**
 * launch_desktop_exec_to_argv:
 * @exec: the `Exec=` value of a desktop entry
 * @name: (nullable): the entry's name (for `%c`)
 * @icon: (nullable): the entry's icon (for `%i`)
 * @desktop_file: (nullable): the entry's path (for `%k`)
 * @error: return location for a #GError
 *
 * Splits an `Exec=` line per the Desktop Entry specification and expands
 * its field codes for a launch without files: `%f %F %u %U` (and the
 * deprecated `%d %D %n %N %v %m`) are dropped, `%i` becomes `--icon
 * ICON`, `%c` the name, `%k` the file, `%%` a percent sign.
 *
 * Returns: (transfer full) (array zero-terminated=1) (nullable): the
 *   argument vector
 */
gchar **
launch_desktop_exec_to_argv(
	const gchar  *exec,
	const gchar  *name,
	const gchar  *icon,
	const gchar  *desktop_file,
	GError      **error
){
	g_auto(GStrv) words = NULL;
	g_autoptr(GError) local = NULL;
	GPtrArray *argv;
	guint i;

	if (exec == NULL || !g_shell_parse_argv(exec, NULL, &words, &local))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "Exec line \"%s\" does not parse: %s",
		            exec != NULL ? exec : "", local != NULL ? local->message : "missing");
		return NULL;
	}

	argv = g_ptr_array_new();
	for (i = 0; words[i] != NULL; i++)
	{
		const gchar *word = words[i];
		GString *expanded;
		const gchar *p;

		/* standalone field codes */
		if (strlen(word) == 2 && word[0] == '%')
		{
			switch (word[1])
			{
			case 'i':
				if (icon != NULL && *icon != '\0')
				{
					g_ptr_array_add(argv, g_strdup("--icon"));
					g_ptr_array_add(argv, g_strdup(icon));
				}
				continue;
			case 'c':
				if (name != NULL)
					g_ptr_array_add(argv, g_strdup(name));
				continue;
			case 'k':
				if (desktop_file != NULL)
					g_ptr_array_add(argv, g_strdup(desktop_file));
				continue;
			case '%':
				g_ptr_array_add(argv, g_strdup("%"));
				continue;
			default:
				/* %f %F %u %U and the deprecated codes: no file to pass */
				continue;
			}
		}

		/* codes inside a word: only %% survives; others are removed */
		expanded = g_string_new(NULL);
		for (p = word; *p != '\0'; p++)
		{
			if (*p == '%' && p[1] != '\0')
			{
				if (p[1] == '%')
					g_string_append_c(expanded, '%');
				p++;
				continue;
			}
			g_string_append_c(expanded, *p);
		}
		g_ptr_array_add(argv, g_string_free(expanded, FALSE));
	}
	if (argv->len == 0)
	{
		g_ptr_array_free(argv, TRUE);
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "Exec line \"%s\" has no program", exec);
		return NULL;
	}
	g_ptr_array_add(argv, NULL);
	return (gchar **)g_ptr_array_free(argv, FALSE);
}

/* an entry's icon as a string (theme name or path), or NULL */
static gchar *
info_icon(
	GAppInfo *info
){
	GIcon *icon;

	icon = g_app_info_get_icon(info);
	return icon != NULL ? g_icon_to_string(icon) : NULL;
}

/* "Game" among an entry's categories makes it a game */
static LaunchItemKind
info_kind(
	GDesktopAppInfo *info
){
	g_auto(GStrv) categories = NULL;
	const gchar *text;

	text = g_desktop_app_info_get_categories(info);
	if (text == NULL)
		return LAUNCH_ITEM_KIND_APP;
	categories = g_strsplit(text, ";", -1);
	return g_strv_contains((const gchar * const *)categories, "Game") ? LAUNCH_ITEM_KIND_GAME : LAUNCH_ITEM_KIND_APP;
}

/* a scan result for one desktop entry, with @ref as the reference */
static LaunchScanResult *
result_from_info(
	GDesktopAppInfo *info,
	const gchar     *ref
){
	LaunchScanResult *result;
	const gchar *description;

	result = launch_scan_result_new(ref, g_app_info_get_name(G_APP_INFO(info)), info_kind(info));
	result->icon = info_icon(G_APP_INFO(info));
	description = g_app_info_get_description(G_APP_INFO(info));
	result->description = g_strdup(description);
	return result;
}

/* the command of a desktop entry: Exec= split, Path= as directory */
static LaunchCommand *
command_from_info(
	GDesktopAppInfo  *info,
	GError          **error
){
	g_autofree gchar *exec = NULL;
	g_autofree gchar *icon = NULL;
	g_autofree gchar *path = NULL;
	g_auto(GStrv) argv = NULL;
	LaunchCommand *command;

	exec = g_desktop_app_info_get_string(info, "Exec");
	icon = info_icon(G_APP_INFO(info));
	argv = launch_desktop_exec_to_argv(exec, g_app_info_get_name(G_APP_INFO(info)), icon,
	                                   g_desktop_app_info_get_filename(info), error);
	if (argv == NULL)
		return NULL;
	command = launch_command_new((const gchar * const *)argv);
	path = g_desktop_app_info_get_string(info, "Path");
	launch_command_set_cwd(command, path);
	return command;
}

/* -- the path provider -------------------------------------------------------- */

#define LAUNCH_TYPE_PATH_PROVIDER (launch_path_provider_get_type ())
G_DECLARE_FINAL_TYPE(LaunchPathProvider, launch_path_provider, LAUNCH, PATH_PROVIDER, LaunchProvider)

struct _LaunchPathProvider
{
	LaunchProvider parent_instance;
};

G_DEFINE_FINAL_TYPE(LaunchPathProvider, launch_path_provider, LAUNCH_TYPE_PROVIDER)

static const gchar *
path_get_id(
	LaunchProvider *self
){
	(void)self;
	return LAUNCH_PROVIDER_PATH;
}

static const gchar *
path_get_name(
	LaunchProvider *self
){
	(void)self;
	return "Local program";
}

/*
 * path_build_command:
 *
 * The item's reference is the program: an absolute path, `~/...`, or a
 * name looked up in $PATH.  A missing or non-executable file is reported
 * here, before anything is spawned.
 */
static LaunchCommand *
path_build_command(
	LaunchProvider  *self,
	LaunchItem      *item,
	LaunchProfile   *profile,
	GError         **error
){
	g_autofree gchar *program = NULL;
	g_autofree gchar *found = NULL;
	const gchar *argv[2];

	(void)self;
	(void)profile;
	program = launch_config_expand_path(launch_item_get_provider_ref(item));
	if (program == NULL || *program == '\0')
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "\"%s\" has no program set",
		            launch_item_get_title(item));
		return NULL;
	}
	found = strchr(program, '/') != NULL ? g_strdup(program) : g_find_program_in_path(program);
	if (found == NULL || !g_file_test(found, G_FILE_TEST_IS_EXECUTABLE) || g_file_test(found, G_FILE_TEST_IS_DIR))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "%s is not an executable program", program);
		return NULL;
	}
	argv[0] = found;
	argv[1] = NULL;
	return launch_command_new(argv);
}

static void
launch_path_provider_class_init(
	LaunchPathProviderClass *klass
){
	LaunchProviderClass *provider_class;

	provider_class = LAUNCH_PROVIDER_CLASS(klass);
	provider_class->get_id = path_get_id;
	provider_class->get_name = path_get_name;
	provider_class->build_command = path_build_command;
}

static void
launch_path_provider_init(
	LaunchPathProvider *self
){
	(void)self;
}

/**
 * launch_path_provider_new:
 * @config: (nullable): the configuration
 *
 * The "path" provider: an item's reference is a program to run (a file
 * or a name in $PATH).  It does not scan; you add its items.
 *
 * Returns: (transfer full): the provider
 */
LaunchProvider *
launch_path_provider_new(
	LaunchConfig *config
){
	return g_object_new(LAUNCH_TYPE_PATH_PROVIDER, "config", config, NULL);
}

/* -- the link provider ---------------------------------------------------------- */

#define LAUNCH_TYPE_URI_PROVIDER (launch_uri_provider_get_type ())
G_DECLARE_FINAL_TYPE(LaunchUriProvider, launch_uri_provider, LAUNCH, URI_PROVIDER, LaunchProvider)

struct _LaunchUriProvider
{
	LaunchProvider parent_instance;
};

G_DEFINE_FINAL_TYPE(LaunchUriProvider, launch_uri_provider, LAUNCH_TYPE_PROVIDER)

static const gchar *
link_get_id(
	LaunchProvider *self
){
	(void)self;
	return LAUNCH_PROVIDER_LINK;
}

static const gchar *
link_get_name(
	LaunchProvider *self
){
	(void)self;
	return "Link";
}

/*
 * link_build_command:
 *
 * The item's reference is a URI (https://..., steam://..., mailto:...) or
 * a local file, `~/...` included; it is opened with `xdg-open`, so with
 * whatever handles it on this desktop.  A file that does not exist is
 * reported here; a URI is passed on as it is.
 */
static LaunchCommand *
link_build_command(
	LaunchProvider  *self,
	LaunchItem      *item,
	LaunchProfile   *profile,
	GError         **error
){
	g_autofree gchar *target = NULL;
	const gchar *scheme;
	const gchar *ref;
	const gchar *argv[3];

	(void)self;
	(void)profile;
	ref = launch_item_get_provider_ref(item);
	if (ref == NULL || *ref == '\0')
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "\"%s\" has no link set",
		            launch_item_get_title(item));
		return NULL;
	}
	/* a URI goes as it is; anything else is a file */
	scheme = g_uri_peek_scheme(ref);
	if (scheme != NULL)
		target = g_strdup(ref);
	else
	{
		target = launch_config_expand_path(ref);
		if (target == NULL || !g_file_test(target, G_FILE_TEST_EXISTS))
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "%s does not exist", ref);
			return NULL;
		}
	}
	argv[0] = "xdg-open";
	argv[1] = target;
	argv[2] = NULL;
	return launch_command_new(argv);
}

static void
launch_uri_provider_class_init(
	LaunchUriProviderClass *klass
){
	LaunchProviderClass *provider_class;

	provider_class = LAUNCH_PROVIDER_CLASS(klass);
	provider_class->get_id = link_get_id;
	provider_class->get_name = link_get_name;
	provider_class->build_command = link_build_command;
}

static void
launch_uri_provider_init(
	LaunchUriProvider *self
){
	(void)self;
}

/**
 * launch_uri_provider_new:
 * @config: (nullable): the configuration
 *
 * The "link" provider: an item's reference is a URI or a file, opened
 * with `xdg-open`.  It does not scan; you add its items.
 *
 * Returns: (transfer full): the provider
 */
LaunchProvider *
launch_uri_provider_new(
	LaunchConfig *config
){
	return g_object_new(LAUNCH_TYPE_URI_PROVIDER, "config", config, NULL);
}

/* -- the system provider ------------------------------------------------------- */

#define LAUNCH_TYPE_SYSTEM_PROVIDER (launch_system_provider_get_type ())
G_DECLARE_FINAL_TYPE(LaunchSystemProvider, launch_system_provider, LAUNCH, SYSTEM_PROVIDER, LaunchProvider)

struct _LaunchSystemProvider
{
	LaunchProvider parent_instance;
};

static void launch_system_provider_importer_init(LaunchImporterInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(LaunchSystemProvider, launch_system_provider, LAUNCH_TYPE_PROVIDER,
                              G_IMPLEMENT_INTERFACE(LAUNCH_TYPE_IMPORTER, launch_system_provider_importer_init))

static const gchar *
system_get_id(
	LaunchProvider *self
){
	(void)self;
	return LAUNCH_PROVIDER_SYSTEM;
}

static const gchar *
system_get_name(
	LaunchProvider *self
){
	(void)self;
	return "Installed applications";
}

/* the item's reference is a desktop id ("org.gnome.Nautilus.desktop") */
static LaunchCommand *
system_build_command(
	LaunchProvider  *self,
	LaunchItem      *item,
	LaunchProfile   *profile,
	GError         **error
){
	g_autoptr(GDesktopAppInfo) info = NULL;
	const gchar *ref = launch_item_get_provider_ref(item);

	(void)self;
	(void)profile;
	/* "bin:NAME": a $PATH program without a desktop entry */
	if (g_str_has_prefix(ref, "bin:"))
	{
		g_autofree gchar *path = g_find_program_in_path(ref + 4);
		const gchar *argv[2];

		if (path == NULL)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "%s is no longer in $PATH", ref + 4);
			return NULL;
		}
		argv[0] = path;
		argv[1] = NULL;
		return launch_command_new(argv);
	}
	info = g_desktop_app_info_new(ref);
	if (info == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "no desktop entry \"%s\" is installed",
		            launch_item_get_provider_ref(item));
		return NULL;
	}
	return command_from_info(info, error);
}

static gchar *
system_resolve_icon(
	LaunchProvider *self,
	LaunchItem     *item
){
	g_autoptr(GDesktopAppInfo) info = NULL;

	(void)self;
	info = g_desktop_app_info_new(launch_item_get_provider_ref(item));
	return info != NULL ? info_icon(G_APP_INFO(info)) : NULL;
}

/* the program names the desktop entries already run */
static GHashTable *
desktop_programs(
	GList *infos
){
	GHashTable *names = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	GList *l;

	for (l = infos; l != NULL; l = l->next)
	{
		const gchar *exe = G_IS_APP_INFO(l->data) ? g_app_info_get_executable(l->data) : NULL;

		if (exe != NULL)
			g_hash_table_add(names, g_path_get_basename(exe));
	}
	return names;
}

/* every executable in $PATH that no desktop entry covers, as "bin:NAME" */
static void
add_path_binaries(
	GPtrArray    *results,
	GList        *infos,
	GCancellable *cancellable
){
	g_autoptr(GHashTable) covered = desktop_programs(infos);
	g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	g_auto(GStrv) dirs = g_strsplit(g_getenv("PATH") != NULL ? g_getenv("PATH") : "/usr/bin:/bin", ":", -1);
	guint i;

	for (i = 0; dirs[i] != NULL && !g_cancellable_is_cancelled(cancellable); i++)
	{
		g_autoptr(GDir) dir = *dirs[i] != '\0' ? g_dir_open(dirs[i], 0, NULL) : NULL;
		const gchar *name;

		while (dir != NULL && (name = g_dir_read_name(dir)) != NULL)
		{
			g_autofree gchar *path = NULL;
			g_autofree gchar *ref = NULL;
			LaunchScanResult *result;

			/* the first directory in $PATH wins, as the shell decides */
			if (g_hash_table_contains(covered, name) || g_hash_table_contains(seen, name) || name[0] == '.')
				continue;
			path = g_build_filename(dirs[i], name, NULL);
			if (!g_file_test(path, G_FILE_TEST_IS_REGULAR) || !g_file_test(path, G_FILE_TEST_IS_EXECUTABLE))
				continue;
			g_hash_table_add(seen, g_strdup(name));
			ref = g_strdup_printf("bin:%s", name);
			result = launch_scan_result_new(ref, name, LAUNCH_ITEM_KIND_TOOL);
			result->description = g_strdup(path);
			g_ptr_array_add(results, result);
		}
	}
}

/*
 * system_scan:
 *
 * Every visible desktop entry (the ones a menu would show), except
 * flatpak exports: the flatpak provider owns those, so an app is never
 * listed twice.
 */
static GPtrArray *
system_scan(
	LaunchImporter  *importer,
	GCancellable    *cancellable,
	GError         **error
){
	GList *infos;
	GList *l;
	GPtrArray *results;

	results = g_ptr_array_new_with_free_func((GDestroyNotify)launch_scan_result_free);
	infos = g_app_info_get_all();
	for (l = infos; l != NULL; l = l->next)
	{
		GDesktopAppInfo *info;
		const gchar *filename;
		g_autofree gchar *flatpak = NULL;

		if (g_cancellable_set_error_if_cancelled(cancellable, error))
		{
			g_list_free_full(infos, g_object_unref);
			g_ptr_array_unref(results);
			return NULL;
		}
		if (!G_IS_DESKTOP_APP_INFO(l->data) || !g_app_info_should_show(l->data))
			continue;
		info = G_DESKTOP_APP_INFO(l->data);
		filename = g_desktop_app_info_get_filename(info);
		flatpak = g_desktop_app_info_get_string(info, "X-Flatpak");
		if (flatpak != NULL || (filename != NULL && strstr(filename, "/flatpak/exports/") != NULL))
			continue;
		g_ptr_array_add(results, result_from_info(info, g_app_info_get_id(l->data)));
	}

	/* providers.system.path_binaries: $PATH programs no desktop entry runs */
	if (launch_provider_get_config(LAUNCH_PROVIDER(importer))->providers.system_path_binaries)
		add_path_binaries(results, infos, cancellable);
	g_list_free_full(infos, g_object_unref);
	return results;
}

static void
launch_system_provider_importer_init(
	LaunchImporterInterface *iface
){
	iface->scan = system_scan;
}

static void
launch_system_provider_class_init(
	LaunchSystemProviderClass *klass
){
	LaunchProviderClass *provider_class;

	provider_class = LAUNCH_PROVIDER_CLASS(klass);
	provider_class->get_id = system_get_id;
	provider_class->get_name = system_get_name;
	provider_class->build_command = system_build_command;
	provider_class->resolve_icon = system_resolve_icon;
}

static void
launch_system_provider_init(
	LaunchSystemProvider *self
){
	(void)self;
}

/**
 * launch_system_provider_new:
 * @config: (nullable): the configuration
 *
 * The "system" provider: installed applications from their desktop
 * entries (`$XDG_DATA_DIRS/applications`).  Scans.
 *
 * Returns: (transfer full): the provider
 */
LaunchProvider *
launch_system_provider_new(
	LaunchConfig *config
){
	return g_object_new(LAUNCH_TYPE_SYSTEM_PROVIDER, "config", config, NULL);
}

/* -- the flatpak provider -------------------------------------------------------- */

#define LAUNCH_TYPE_FLATPAK_PROVIDER (launch_flatpak_provider_get_type ())
G_DECLARE_FINAL_TYPE(LaunchFlatpakProvider, launch_flatpak_provider, LAUNCH, FLATPAK_PROVIDER, LaunchProvider)

struct _LaunchFlatpakProvider
{
	LaunchProvider  parent_instance;

	gchar          *user_dir;    /* exported desktop entries of each installation */
	gchar          *system_dir;
};

static void launch_flatpak_provider_importer_init(LaunchImporterInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(LaunchFlatpakProvider, launch_flatpak_provider, LAUNCH_TYPE_PROVIDER,
                              G_IMPLEMENT_INTERFACE(LAUNCH_TYPE_IMPORTER, launch_flatpak_provider_importer_init))

enum
{
	FP_PROP_0,
	FP_PROP_USER_DIR,
	FP_PROP_SYSTEM_DIR,
	FP_N_PROPS
};

static GParamSpec *fp_props[FP_N_PROPS];

static const gchar *
flatpak_get_id(
	LaunchProvider *self
){
	(void)self;
	return LAUNCH_PROVIDER_FLATPAK;
}

static const gchar *
flatpak_get_name(
	LaunchProvider *self
){
	(void)self;
	return "Flatpak";
}

static gboolean
flatpak_is_available(
	LaunchProvider  *self,
	GError         **error
){
	g_autofree gchar *flatpak = NULL;

	(void)self;
	flatpak = g_find_program_in_path("flatpak");
	if (flatpak != NULL)
		return TRUE;
	g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_SUPPORTED, "flatpak is not installed");
	return FALSE;
}

/* splits "user:org.example.App" into installation and app id */
static gboolean
split_ref(
	const gchar  *ref,
	gchar       **installation,
	gchar       **app_id
){
	const gchar *colon;

	colon = ref != NULL ? strchr(ref, ':') : NULL;
	if (colon == NULL || colon[1] == '\0')
		return FALSE;
	*installation = g_strndup(ref, (gsize)(colon - ref));
	*app_id = g_strdup(colon + 1);
	return g_strcmp0(*installation, "user") == 0 || g_strcmp0(*installation, "system") == 0;
}

/* `flatpak run --user|--system APP`: the installation it was found in */
static LaunchCommand *
flatpak_build_command(
	LaunchProvider  *self,
	LaunchItem      *item,
	LaunchProfile   *profile,
	GError         **error
){
	g_autofree gchar *installation = NULL;
	g_autofree gchar *app_id = NULL;
	g_autofree gchar *where = NULL;
	const gchar *argv[5];

	(void)self;
	(void)profile;
	if (!split_ref(launch_item_get_provider_ref(item), &installation, &app_id))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER,
		            "flatpak reference \"%s\" is not user:APP or system:APP", launch_item_get_provider_ref(item));
		return NULL;
	}
	where = g_strdup_printf("--%s", installation);
	argv[0] = "flatpak";
	argv[1] = "run";
	argv[2] = where;
	argv[3] = app_id;
	argv[4] = NULL;
	return launch_command_new(argv);
}

/* the exported entries of one installation */
static void
scan_exports(
	const gchar  *dir,
	const gchar  *installation,
	GPtrArray    *results,
	GCancellable *cancellable
){
	g_autoptr(GDir) handle = NULL;
	const gchar *name;

	handle = g_dir_open(dir, 0, NULL);
	if (handle == NULL)
		return;
	while ((name = g_dir_read_name(handle)) != NULL)
	{
		g_autoptr(GDesktopAppInfo) info = NULL;
		g_autofree gchar *path = NULL;
		g_autofree gchar *app_id = NULL;
		g_autofree gchar *ref = NULL;

		if (g_cancellable_is_cancelled(cancellable))
			return;
		if (!g_str_has_suffix(name, ".desktop"))
			continue;
		path = g_build_filename(dir, name, NULL);
		info = g_desktop_app_info_new_from_filename(path);
		if (info == NULL || !g_app_info_should_show(G_APP_INFO(info)))
			continue;
		app_id = g_desktop_app_info_get_string(info, "X-Flatpak");
		if (app_id == NULL)
			app_id = g_strndup(name, strlen(name) - strlen(".desktop"));
		ref = g_strdup_printf("%s:%s", installation, app_id);
		g_ptr_array_add(results, result_from_info(info, ref));
	}
}

static GPtrArray *
flatpak_scan(
	LaunchImporter  *importer,
	GCancellable    *cancellable,
	GError         **error
){
	LaunchFlatpakProvider *self;
	LaunchConfig *config;
	GPtrArray *results;

	self = LAUNCH_FLATPAK_PROVIDER(importer);
	config = launch_provider_get_config(LAUNCH_PROVIDER(self));
	results = g_ptr_array_new_with_free_func((GDestroyNotify)launch_scan_result_free);
	if (config->providers.flatpak_user)
		scan_exports(self->user_dir, "user", results, cancellable);
	if (config->providers.flatpak_system)
		scan_exports(self->system_dir, "system", results, cancellable);
	if (g_cancellable_set_error_if_cancelled(cancellable, error))
	{
		g_ptr_array_unref(results);
		return NULL;
	}
	return results;
}

static void
launch_flatpak_provider_importer_init(
	LaunchImporterInterface *iface
){
	iface->scan = flatpak_scan;
}

static void
launch_flatpak_provider_finalize(
	GObject *object
){
	LaunchFlatpakProvider *self;

	self = LAUNCH_FLATPAK_PROVIDER(object);
	g_free(self->user_dir);
	g_free(self->system_dir);
	G_OBJECT_CLASS(launch_flatpak_provider_parent_class)->finalize(object);
}

static void
launch_flatpak_provider_get_property(
	GObject    *object,
	guint       prop_id,
	GValue     *value,
	GParamSpec *pspec
){
	LaunchFlatpakProvider *self;

	self = LAUNCH_FLATPAK_PROVIDER(object);
	switch (prop_id)
	{
	case FP_PROP_USER_DIR:   g_value_set_string(value, self->user_dir); break;
	case FP_PROP_SYSTEM_DIR: g_value_set_string(value, self->system_dir); break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
	}
}

static void
launch_flatpak_provider_set_property(
	GObject      *object,
	guint         prop_id,
	const GValue *value,
	GParamSpec   *pspec
){
	LaunchFlatpakProvider *self;
	const gchar *text;

	self = LAUNCH_FLATPAK_PROVIDER(object);
	text = g_value_get_string(value);
	switch (prop_id)
	{
	case FP_PROP_USER_DIR:
		g_free(self->user_dir);
		self->user_dir = g_strdup(text);
		break;
	case FP_PROP_SYSTEM_DIR:
		g_free(self->system_dir);
		self->system_dir = g_strdup(text);
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
	}
}

/* the standard export directories unless the properties named others */
static void
launch_flatpak_provider_constructed(
	GObject *object
){
	LaunchFlatpakProvider *self;

	self = LAUNCH_FLATPAK_PROVIDER(object);
	G_OBJECT_CLASS(launch_flatpak_provider_parent_class)->constructed(object);
	if (self->user_dir == NULL)
		self->user_dir = g_build_filename(g_get_user_data_dir(), "flatpak", "exports", "share", "applications", NULL);
	if (self->system_dir == NULL)
		self->system_dir = g_strdup("/var/lib/flatpak/exports/share/applications");
}

static void
launch_flatpak_provider_class_init(
	LaunchFlatpakProviderClass *klass
){
	GObjectClass *object_class;
	LaunchProviderClass *provider_class;
	const GParamFlags flags = G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS;

	object_class = G_OBJECT_CLASS(klass);
	object_class->constructed = launch_flatpak_provider_constructed;
	object_class->finalize = launch_flatpak_provider_finalize;
	object_class->get_property = launch_flatpak_provider_get_property;
	object_class->set_property = launch_flatpak_provider_set_property;
	provider_class = LAUNCH_PROVIDER_CLASS(klass);
	provider_class->get_id = flatpak_get_id;
	provider_class->get_name = flatpak_get_name;
	provider_class->is_available = flatpak_is_available;
	provider_class->build_command = flatpak_build_command;

	/* where the installations export their desktop entries; %NULL for the
	 * standard locations (tests point them at fixtures) */
	fp_props[FP_PROP_USER_DIR] = g_param_spec_string("user-dir", NULL, NULL, NULL, flags);
	fp_props[FP_PROP_SYSTEM_DIR] = g_param_spec_string("system-dir", NULL, NULL, NULL, flags);
	g_object_class_install_properties(object_class, FP_N_PROPS, fp_props);
}

static void
launch_flatpak_provider_init(
	LaunchFlatpakProvider *self
){
	(void)self;
}

/**
 * launch_flatpak_provider_new:
 * @config: (nullable): the configuration
 *
 * The "flatpak" provider: applications installed with flatpak, user and
 * system installations (`providers.flatpak.*`).  Item references are
 * "user:APP-ID" or "system:APP-ID".  Scans.
 *
 * Returns: (transfer full): the provider
 */
LaunchProvider *
launch_flatpak_provider_new(
	LaunchConfig *config
){
	return g_object_new(LAUNCH_TYPE_FLATPAK_PROVIDER, "config", config, NULL);
}
