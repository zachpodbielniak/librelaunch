/* launch-provider-emulator.c - ROMs launched through emulators
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Each directory of `emulation.rom_dirs` holds one folder per system, as
 * EmulationStation-style frontends lay them out (ROMs/snes, ROMs/gba,
 * ...).  A ROM becomes an item whose reference is "SYSTEM:PATH"; it is
 * launched with its system's command template:
 *
 *   {retroarch}     the `emulation.retroarch` command
 *   {core:NAME}     NAME_libretro.so found in `emulation.cores_dirs`
 *   {rom}           the ROM's path
 *   {system}        the system's name
 *
 * Built-in presets cover the common systems; `emulation.systems` adds
 * systems or replaces presets ("snes = bsnes {rom}", optionally with the
 * extensions: "msx [rom,dsk] = openmsx {rom}").
 */

#include <string.h>

#include "librelaunch.h"

typedef struct
{
	const gchar *system;
	const gchar *extensions;    /* comma separated, lower case */
	const gchar *command;
} Preset;

static const Preset presets[] = {
	{ "nes", "nes,fds,unf,unif,zip,7z", "{retroarch} -L {core:fceumm} {rom}" },
	{ "snes", "sfc,smc,fig,swc,bs,zip,7z", "{retroarch} -L {core:snes9x} {rom}" },
	{ "n64", "n64,z64,v64,zip,7z", "{retroarch} -L {core:mupen64plus_next} {rom}" },
	{ "gb", "gb,zip,7z", "{retroarch} -L {core:gambatte} {rom}" },
	{ "gbc", "gbc,zip,7z", "{retroarch} -L {core:gambatte} {rom}" },
	{ "gba", "gba,zip,7z", "{retroarch} -L {core:mgba} {rom}" },
	{ "nds", "nds,zip,7z", "{retroarch} -L {core:melonds} {rom}" },
	{ "genesis", "md,gen,smd,bin,zip,7z", "{retroarch} -L {core:genesis_plus_gx} {rom}" },
	{ "megadrive", "md,gen,smd,bin,zip,7z", "{retroarch} -L {core:genesis_plus_gx} {rom}" },
	{ "mastersystem", "sms,zip,7z", "{retroarch} -L {core:genesis_plus_gx} {rom}" },
	{ "gamegear", "gg,zip,7z", "{retroarch} -L {core:genesis_plus_gx} {rom}" },
	{ "segacd", "cue,chd,m3u", "{retroarch} -L {core:genesis_plus_gx} {rom}" },
	{ "saturn", "cue,chd,m3u", "{retroarch} -L {core:mednafen_saturn} {rom}" },
	{ "dreamcast", "cdi,gdi,chd,m3u", "{retroarch} -L {core:flycast} {rom}" },
	{ "psx", "cue,chd,pbp,m3u", "{retroarch} -L {core:pcsx_rearmed} {rom}" },
	{ "psp", "iso,cso,pbp,chd", "{retroarch} -L {core:ppsspp} {rom}" },
	{ "pcengine", "pce,cue,chd,zip", "{retroarch} -L {core:mednafen_pce} {rom}" },
	{ "atari2600", "a26,bin,zip", "{retroarch} -L {core:stella} {rom}" },
	{ "arcade", "zip,7z", "{retroarch} -L {core:mame} {rom}" },
	{ "mame", "zip,7z", "{retroarch} -L {core:mame} {rom}" },
	{ "gc", "iso,rvz,gcm,gcz,ciso", "dolphin-emu -b -e {rom}" },
	{ "gamecube", "iso,rvz,gcm,gcz,ciso", "dolphin-emu -b -e {rom}" },
	{ "wii", "iso,rvz,wbfs,wad", "dolphin-emu -b -e {rom}" },
	{ "ps2", "iso,chd,cso,gz", "pcsx2-qt {rom}" },
};

/* one system: a preset, or a preset replaced/added by emulation.systems */
typedef struct
{
	gchar  *system;
	gchar **extensions;
	gchar  *command;
} System;

static void
system_free(
	gpointer data
){
	System *system = data;

	g_free(system->system);
	g_strfreev(system->extensions);
	g_free(system->command);
	g_free(system);
}

/*
 * "SYSTEM = COMMAND" or "SYSTEM [EXT,EXT] = COMMAND"; a line without
 * extensions keeps those of the system it replaces in @table, if any.
 */
static System *
parse_override(
	const gchar *line,
	GHashTable  *table
){
	g_auto(GStrv) halves = g_strsplit(line, "=", 2);
	g_autofree gchar *left = NULL;
	g_autofree gchar *extensions = NULL;
	gchar *bracket;
	System *system;
	System *existing;

	if (halves[0] == NULL || halves[1] == NULL)
		return NULL;
	left = g_strstrip(g_strdup(halves[0]));
	bracket = strchr(left, '[');
	if (bracket != NULL)
	{
		gchar *close = strchr(bracket, ']');

		if (close == NULL)
			return NULL;
		*close = '\0';
		extensions = g_ascii_strdown(bracket + 1, -1);
		*bracket = '\0';
		g_strstrip(left);
	}
	if (*left == '\0')
		return NULL;
	system = g_new0(System, 1);
	system->system = g_ascii_strdown(left, -1);
	system->command = g_strstrip(g_strdup(halves[1]));
	existing = g_hash_table_lookup(table, system->system);
	if (extensions != NULL)
		system->extensions = g_strsplit(extensions, ",", -1);
	else if (existing != NULL)
		system->extensions = g_strdupv(existing->extensions);
	else
		system->extensions = g_new0(gchar *, 1);
	{
		guint i;

		for (i = 0; system->extensions[i] != NULL; i++)
			g_strstrip(system->extensions[i]);
	}
	return system;
}

/* every known system by name: presets, then emulation.systems */
static GHashTable *
load_systems(
	LaunchConfig *config
){
	GHashTable *table = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, system_free);
	guint i;

	for (i = 0; i < G_N_ELEMENTS(presets); i++)
	{
		System *system = g_new0(System, 1);

		system->system = g_strdup(presets[i].system);
		system->extensions = g_strsplit(presets[i].extensions, ",", -1);
		system->command = g_strdup(presets[i].command);
		g_hash_table_replace(table, system->system, system);
	}
	for (i = 0; config->emulation.systems != NULL && config->emulation.systems[i] != NULL; i++)
	{
		System *system = parse_override(config->emulation.systems[i], table);

		if (system == NULL)
		{
			g_warning("emulation.systems: \"%s\" is not \"SYSTEM = COMMAND\"", config->emulation.systems[i]);
			continue;
		}
		g_hash_table_replace(table, system->system, system);
	}
	return table;
}

/**
 * launch_emulator_list_systems:
 * @config: the configuration
 *
 * Returns: (transfer full) (array zero-terminated=1): the known systems,
 *   sorted
 */
gchar **
launch_emulator_list_systems(
	LaunchConfig *config
){
	g_autoptr(GHashTable) table = NULL;
	g_autoptr(GPtrArray) names = g_ptr_array_new();
	GHashTableIter iter;
	gpointer key;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(config), NULL);
	table = load_systems(config);
	g_hash_table_iter_init(&iter, table);
	while (g_hash_table_iter_next(&iter, &key, NULL))
		g_ptr_array_add(names, g_strdup(key));
	g_ptr_array_sort_values(names, (GCompareFunc)g_strcmp0);
	g_ptr_array_add(names, NULL);
	return (gchar **)g_ptr_array_free(g_steal_pointer(&names), FALSE);
}

/**
 * launch_emulator_title_from_filename:
 * @filename: a ROM's file name
 *
 * "Chrono Trigger (USA) [!].sfc" becomes "Chrono Trigger": the extension
 * and every (...) and [...] tag go, underscores become spaces.
 *
 * Returns: (transfer full): the title
 */
gchar *
launch_emulator_title_from_filename(
	const gchar *filename
){
	g_autofree gchar *base = NULL;
	GString *out;
	const gchar *p;
	gchar *dot;
	gint depth;

	g_return_val_if_fail(filename != NULL, NULL);
	base = g_path_get_basename(filename);
	dot = strrchr(base, '.');
	if (dot != NULL && dot != base)
		*dot = '\0';
	out = g_string_new(NULL);
	depth = 0;
	for (p = base; *p != '\0'; p++)
	{
		if (*p == '(' || *p == '[')
			depth++;
		else if ((*p == ')' || *p == ']') && depth > 0)
			depth--;
		else if (depth == 0)
		{
			gchar c = *p == '_' ? ' ' : *p;

			/* one space between words */
			if (c == ' ' && (out->len == 0 || out->str[out->len - 1] == ' '))
				continue;
			g_string_append_c(out, c);
		}
	}
	while (out->len > 0 && out->str[out->len - 1] == ' ')
		g_string_truncate(out, out->len - 1);
	if (out->len == 0)
		g_string_assign(out, base);
	return g_string_free(out, FALSE);
}

/* NAME_libretro.so in the configured cores directories */
static gchar *
find_core(
	LaunchConfig *config,
	const gchar  *name
){
	g_autofree gchar *file = g_strdup_printf("%s_libretro.so", name);
	guint i;

	for (i = 0; config->emulation.cores_dirs != NULL && config->emulation.cores_dirs[i] != NULL; i++)
	{
		g_autofree gchar *dir = launch_config_expand_path(config->emulation.cores_dirs[i]);
		g_autofree gchar *path = g_build_filename(dir, file, NULL);

		if (g_file_test(path, G_FILE_TEST_IS_REGULAR))
			return g_steal_pointer(&path);
	}
	return NULL;
}

/* replaces every @token in @text */
static gchar *
replace_all(
	const gchar *text,
	const gchar *token,
	const gchar *value
){
	g_auto(GStrv) parts = g_strsplit(text, token, -1);

	return g_strjoinv(value, parts);
}

/* -- the provider -------------------------------------------------------- */

#define LAUNCH_TYPE_EMULATOR_PROVIDER (launch_emulator_provider_get_type ())
G_DECLARE_FINAL_TYPE(LaunchEmulatorProvider, launch_emulator_provider, LAUNCH, EMULATOR_PROVIDER, LaunchProvider)

struct _LaunchEmulatorProvider
{
	LaunchProvider parent_instance;
};

static void launch_emulator_provider_importer_init(LaunchImporterInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(LaunchEmulatorProvider, launch_emulator_provider, LAUNCH_TYPE_PROVIDER,
                              G_IMPLEMENT_INTERFACE(LAUNCH_TYPE_IMPORTER, launch_emulator_provider_importer_init))

static const gchar *
emulator_get_id(
	LaunchProvider *self
){
	(void)self;
	return LAUNCH_PROVIDER_EMULATOR;
}

static const gchar *
emulator_get_name(
	LaunchProvider *self
){
	(void)self;
	return "Emulators";
}

/* "SYSTEM:PATH" -> its command from the system's template */
static LaunchCommand *
emulator_build_command(
	LaunchProvider  *self,
	LaunchItem      *item,
	LaunchProfile   *profile,
	GError         **error
){
	g_autoptr(GHashTable) systems = NULL;
	g_autoptr(GPtrArray) argv = NULL;
	g_auto(GStrv) template_argv = NULL;
	g_autofree gchar *name = NULL;
	g_autoptr(GError) parse_error = NULL;
	LaunchConfig *config;
	const gchar *ref;
	const gchar *colon;
	const gchar *rom;
	System *system;
	guint i;

	(void)profile;
	config = launch_provider_get_config(self);
	ref = launch_item_get_provider_ref(item);
	colon = ref != NULL ? strchr(ref, ':') : NULL;
	if (colon == NULL || colon == ref)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "\"%s\" is not SYSTEM:PATH", ref != NULL ? ref : "");
		return NULL;
	}
	name = g_strndup(ref, (gsize)(colon - ref));
	rom = colon + 1;
	if (!g_file_test(rom, G_FILE_TEST_EXISTS))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "%s no longer exists", rom);
		return NULL;
	}
	systems = load_systems(config);
	system = g_hash_table_lookup(systems, name);
	if (system == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND,
		            "no emulator for system \"%s\" (add \"%s = COMMAND {rom}\" to emulation.systems)", name, name);
		return NULL;
	}
	if (!g_shell_parse_argv(system->command, NULL, &template_argv, &parse_error))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG, "the %s command does not parse: %s", name,
		            parse_error->message);
		return NULL;
	}

	/* expand the template token by token, so paths with spaces stay one argument */
	argv = g_ptr_array_new_with_free_func(g_free);
	for (i = 0; template_argv[i] != NULL; i++)
	{
		const gchar *token = template_argv[i];
		g_autofree gchar *value = NULL;
		gchar *core;

		if (g_strcmp0(token, "{retroarch}") == 0)
		{
			g_auto(GStrv) retroarch = NULL;
			guint j;

			if (!g_shell_parse_argv(config->emulation.retroarch, NULL, &retroarch, NULL))
			{
				g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG, "emulation.retroarch does not parse");
				return NULL;
			}
			for (j = 0; retroarch[j] != NULL; j++)
				g_ptr_array_add(argv, g_strdup(retroarch[j]));
			continue;
		}
		value = g_strdup(token);
		while ((core = strstr(value, "{core:")) != NULL)
		{
			gchar *end = strchr(core, '}');
			g_autofree gchar *core_name = NULL;
			g_autofree gchar *core_path = NULL;
			g_autofree gchar *placeholder = NULL;
			gchar *next;

			if (end == NULL)
				break;
			core_name = g_strndup(core + 6, (gsize)(end - core - 6));
			core_path = find_core(config, core_name);
			if (core_path == NULL)
			{
				g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND,
				            "the RetroArch core \"%s\" is not installed (looked in emulation.cores_dirs)", core_name);
				return NULL;
			}
			placeholder = g_strndup(core, (gsize)(end - core + 1));
			next = replace_all(value, placeholder, core_path);
			g_free(value);
			value = next;
		}
		{
			gchar *with_rom = replace_all(value, "{rom}", rom);
			gchar *with_system = replace_all(with_rom, "{system}", name);

			g_free(with_rom);
			g_ptr_array_add(argv, with_system);
		}
	}
	g_ptr_array_add(argv, NULL);
	return launch_command_new((const gchar * const *)argv->pdata);
}

/* a cover next to the ROM: NAME.png/.jpg, covers/NAME.*, media/covers/NAME.* */
static gchar *
find_cover(
	const gchar *system_dir,
	const gchar *rom
){
	static const gchar *subdirs[] = { "", "covers", "media/covers", "boxart", NULL };
	static const gchar *extensions[] = { "png", "jpg", "jpeg", NULL };
	g_autofree gchar *base = g_path_get_basename(rom);
	g_autofree gchar *rom_dir = g_path_get_dirname(rom);
	gchar *dot;
	guint i;
	guint j;

	dot = strrchr(base, '.');
	if (dot != NULL)
		*dot = '\0';
	for (i = 0; subdirs[i] != NULL; i++)
	{
		for (j = 0; extensions[j] != NULL; j++)
		{
			g_autofree gchar *file = g_strdup_printf("%s.%s", base, extensions[j]);
			g_autofree gchar *path = g_build_filename(*subdirs[i] == '\0' ? rom_dir : system_dir, subdirs[i], file,
			                                          NULL);

			if (g_file_test(path, G_FILE_TEST_IS_REGULAR))
				return g_steal_pointer(&path);
		}
	}
	return NULL;
}

/* adds the ROMs under @dir (three levels deep at most) */
static void
scan_system_dir(
	GPtrArray    *results,
	System       *system,
	const gchar  *system_dir,
	const gchar  *dir,
	guint         depth,
	GCancellable *cancellable
){
	g_autoptr(GDir) handle = g_dir_open(dir, 0, NULL);
	const gchar *name;

	if (handle == NULL || depth > 3)
		return;
	while ((name = g_dir_read_name(handle)) != NULL && !g_cancellable_is_cancelled(cancellable))
	{
		g_autofree gchar *path = g_build_filename(dir, name, NULL);
		g_autofree gchar *lower = NULL;
		const gchar *dot;

		if (name[0] == '.')
			continue;
		if (g_file_test(path, G_FILE_TEST_IS_DIR))
		{
			/* artwork folders are not ROMs */
			if (g_strcmp0(name, "media") != 0 && g_strcmp0(name, "covers") != 0 && g_strcmp0(name, "boxart") != 0)
				scan_system_dir(results, system, system_dir, path, depth + 1, cancellable);
			continue;
		}
		dot = strrchr(name, '.');
		if (dot == NULL)
			continue;
		lower = g_ascii_strdown(dot + 1, -1);
		if (g_strv_contains((const gchar * const *)system->extensions, lower))
		{
			g_autofree gchar *ref = g_strdup_printf("%s:%s", system->system, path);
			g_autofree gchar *title = launch_emulator_title_from_filename(name);
			LaunchScanResult *result = launch_scan_result_new(ref, title, LAUNCH_ITEM_KIND_ROM);

			result->description = g_strdup_printf("%s ROM", system->system);
			result->cover = find_cover(system_dir, path);
			g_ptr_array_add(results, result);
		}
	}
}

static GPtrArray *
emulator_scan(
	LaunchImporter  *importer,
	GCancellable    *cancellable,
	GError         **error
){
	g_autoptr(GHashTable) systems = NULL;
	LaunchConfig *config;
	GPtrArray *results;
	guint i;

	config = launch_provider_get_config(LAUNCH_PROVIDER(importer));
	systems = load_systems(config);
	results = g_ptr_array_new_with_free_func((GDestroyNotify)launch_scan_result_free);
	for (i = 0; config->emulation.rom_dirs != NULL && config->emulation.rom_dirs[i] != NULL; i++)
	{
		g_autofree gchar *root = launch_config_expand_path(config->emulation.rom_dirs[i]);
		g_autoptr(GDir) handle = g_dir_open(root, 0, NULL);
		const gchar *name;

		while (handle != NULL && (name = g_dir_read_name(handle)) != NULL)
		{
			g_autofree gchar *lower = g_ascii_strdown(name, -1);
			g_autofree gchar *system_dir = g_build_filename(root, name, NULL);
			System *system = g_hash_table_lookup(systems, lower);

			if (system == NULL || !g_file_test(system_dir, G_FILE_TEST_IS_DIR))
				continue;
			scan_system_dir(results, system, system_dir, system_dir, 0, cancellable);
		}
	}
	if (g_cancellable_set_error_if_cancelled(cancellable, error))
	{
		g_ptr_array_unref(results);
		return NULL;
	}
	return results;
}

/* each ROM directory and its system folders (a new folder or a new ROM) */
static gchar **
emulator_watch_paths(
	LaunchImporter *importer
){
	LaunchConfig *config = launch_provider_get_config(LAUNCH_PROVIDER(importer));
	GPtrArray *paths = g_ptr_array_new();
	guint i;

	for (i = 0; config->emulation.rom_dirs != NULL && config->emulation.rom_dirs[i] != NULL; i++)
	{
		g_autofree gchar *root = launch_config_expand_path(config->emulation.rom_dirs[i]);
		g_autoptr(GDir) dir = g_dir_open(root, 0, NULL);
		const gchar *name;

		while (dir != NULL && (name = g_dir_read_name(dir)) != NULL)
		{
			gchar *sub = g_build_filename(root, name, NULL);

			if (g_file_test(sub, G_FILE_TEST_IS_DIR))
				g_ptr_array_add(paths, sub);
			else
				g_free(sub);
		}
		g_ptr_array_add(paths, g_steal_pointer(&root));
	}
	g_ptr_array_add(paths, NULL);
	return (gchar **)g_ptr_array_free(paths, FALSE);
}

static void
launch_emulator_provider_importer_init(
	LaunchImporterInterface *iface
){
	iface->scan = emulator_scan;
	iface->get_watch_paths = emulator_watch_paths;
}

static void
launch_emulator_provider_class_init(
	LaunchEmulatorProviderClass *klass
){
	LaunchProviderClass *provider_class = LAUNCH_PROVIDER_CLASS(klass);

	provider_class->get_id = emulator_get_id;
	provider_class->get_name = emulator_get_name;
	provider_class->build_command = emulator_build_command;
}

static void
launch_emulator_provider_init(
	LaunchEmulatorProvider *self
){
	(void)self;
}

/**
 * launch_emulator_provider_new:
 * @config: (nullable): the configuration (the `emulation` section)
 *
 * The "emulator" provider: ROMs in per-system folders, launched through
 * the system's emulator.  The item reference is "SYSTEM:PATH".
 *
 * Returns: (transfer full): the provider
 */
LaunchProvider *
launch_emulator_provider_new(
	LaunchConfig *config
){
	return g_object_new(LAUNCH_TYPE_EMULATOR_PROVIDER, "config", config, NULL);
}
