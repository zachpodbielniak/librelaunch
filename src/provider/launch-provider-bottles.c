/* launch-provider-bottles.c - programs added to Bottles
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Bottles keeps one directory per bottle (a Wine prefix with its runner,
 * DXVK and dependencies) under ~/.local/share/bottles/bottles, or the
 * flatpak's.  Each has a bottle.yml whose External_Programs mapping lists
 * the programs you added:
 *
 *   Name: Gaming
 *   External_Programs:
 *     8b0c...:
 *       name: Game
 *       executable: Game.exe
 *       path: /home/me/Games/Game/Game.exe
 *
 * The item reference is "BOTTLE-DIRECTORY:PROGRAM-ID".  Launching asks
 * Bottles (`bottles-cli run -b BOTTLE -p PROGRAM`), so the bottle's runner
 * and settings apply; the session follows the program's .exe.
 */

#include <string.h>
#include <yaml-glib.h>

#include "librelaunch.h"

#define BOTTLES_FLATPAK_ID "com.usebottles.bottles"

/**
 * launch_bottles_get_root:
 * @config: the configuration
 *
 * The directory of bottles: `providers.bottles.root`, else the native or
 * the flatpak's.
 *
 * Returns: (transfer full) (nullable): the directory, or %NULL without Bottles
 */
gchar *
launch_bottles_get_root(
	LaunchConfig *config
){
	g_autofree gchar *native = NULL;
	g_autofree gchar *flatpak = NULL;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(config), NULL);
	if (config->providers.bottles_root != NULL && *config->providers.bottles_root != '\0')
		return launch_config_expand_path(config->providers.bottles_root);
	native = g_build_filename(g_get_user_data_dir(), "bottles", "bottles", NULL);
	if (g_file_test(native, G_FILE_TEST_IS_DIR))
		return g_steal_pointer(&native);
	flatpak = g_build_filename(g_get_home_dir(), ".var", "app", BOTTLES_FLATPAK_ID, "data", "bottles", "bottles", NULL);
	if (g_file_test(flatpak, G_FILE_TEST_IS_DIR))
		return g_steal_pointer(&flatpak);
	return NULL;
}

typedef struct
{
	gchar *bottle_dir;   /* the directory name: part of the reference */
	gchar *bottle_name;  /* Name: what bottles-cli takes */
	gchar *id;
	gchar *name;
	gchar *executable;
	gchar *path;
} BottlesProgram;

static void
bottles_program_free(
	gpointer data
){
	BottlesProgram *program = data;

	g_free(program->bottle_dir);
	g_free(program->bottle_name);
	g_free(program->id);
	g_free(program->name);
	g_free(program->executable);
	g_free(program->path);
	g_free(program);
}

static const gchar *
scalar(
	YamlMapping *mapping,
	const gchar *key
){
	YamlNode *node = mapping != NULL ? yaml_mapping_get_member(mapping, key) : NULL;

	return node != NULL && yaml_node_get_node_type(node) == YAML_NODE_SCALAR ? yaml_node_get_scalar(node) : NULL;
}

/* the programs of one bottle */
static void
read_bottle(
	GPtrArray   *programs,
	const gchar *root,
	const gchar *dir_name
){
	g_autofree gchar *path = g_build_filename(root, dir_name, "bottle.yml", NULL);
	g_autoptr(YamlParser) parser = NULL;
	g_autoptr(GError) error = NULL;
	YamlNode *document;
	YamlNode *node;
	YamlMapping *bottle;
	YamlMapping *external;
	const gchar *bottle_name;
	guint i;

	if (!g_file_test(path, G_FILE_TEST_IS_REGULAR))
		return;
	parser = yaml_parser_new();
	if (!yaml_parser_load_from_file(parser, path, &error))
	{
		g_warning("bottles: %s: %s", path, error->message);
		return;
	}
	document = yaml_parser_get_root(parser);
	if (document == NULL || yaml_node_get_node_type(document) != YAML_NODE_MAPPING)
		return;
	bottle = yaml_node_get_mapping(document);
	bottle_name = scalar(bottle, "Name") != NULL ? scalar(bottle, "Name") : dir_name;
	node = yaml_mapping_get_member(bottle, "External_Programs");
	if (node == NULL || yaml_node_get_node_type(node) != YAML_NODE_MAPPING)
		return;
	external = yaml_node_get_mapping(node);
	for (i = 0; i < yaml_mapping_get_size(external); i++)
	{
		YamlNode *value = yaml_mapping_get_value(external, i);
		YamlMapping *entry;
		BottlesProgram *program;
		const gchar *removed;

		if (value == NULL || yaml_node_get_node_type(value) != YAML_NODE_MAPPING)
			continue;
		entry = yaml_node_get_mapping(value);
		removed = scalar(entry, "removed");
		if (scalar(entry, "name") == NULL || (removed != NULL && g_ascii_strcasecmp(removed, "true") == 0))
			continue;
		program = g_new0(BottlesProgram, 1);
		program->bottle_dir = g_strdup(dir_name);
		program->bottle_name = g_strdup(bottle_name);
		program->id = g_strdup(scalar(entry, "id") != NULL ? scalar(entry, "id") : yaml_mapping_get_key(external, i));
		program->name = g_strdup(scalar(entry, "name"));
		program->executable = g_strdup(scalar(entry, "executable"));
		program->path = g_strdup(scalar(entry, "path"));
		g_ptr_array_add(programs, program);
	}
}

/* every program of every bottle */
static GPtrArray *
list_programs(
	const gchar *root
){
	GPtrArray *programs = g_ptr_array_new_with_free_func(bottles_program_free);
	g_autoptr(GDir) dir = g_dir_open(root, 0, NULL);
	g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func(g_free);
	const gchar *name;
	guint i;

	while (dir != NULL && (name = g_dir_read_name(dir)) != NULL)
		g_ptr_array_add(names, g_strdup(name));
	/* a stable order: directory listings are not */
	g_ptr_array_sort_values(names, (GCompareFunc)g_strcmp0);
	for (i = 0; i < names->len; i++)
		read_bottle(programs, root, g_ptr_array_index(names, i));
	return programs;
}

static BottlesProgram *
find_program(
	GPtrArray   *programs,
	const gchar *ref
){
	guint i;

	for (i = 0; i < programs->len; i++)
	{
		BottlesProgram *program = g_ptr_array_index(programs, i);
		g_autofree gchar *candidate = g_strdup_printf("%s:%s", program->bottle_dir, program->id);

		if (g_strcmp0(candidate, ref) == 0)
			return program;
	}
	return NULL;
}

/* -- the provider -------------------------------------------------------- */

#define LAUNCH_TYPE_BOTTLES_PROVIDER (launch_bottles_provider_get_type ())
G_DECLARE_FINAL_TYPE(LaunchBottlesProvider, launch_bottles_provider, LAUNCH, BOTTLES_PROVIDER, LaunchProvider)

struct _LaunchBottlesProvider
{
	LaunchProvider parent_instance;
};

static void launch_bottles_provider_importer_init(LaunchImporterInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(LaunchBottlesProvider, launch_bottles_provider, LAUNCH_TYPE_PROVIDER,
                              G_IMPLEMENT_INTERFACE(LAUNCH_TYPE_IMPORTER, launch_bottles_provider_importer_init))

static const gchar *
bottles_get_id(
	LaunchProvider *self
){
	(void)self;
	return LAUNCH_PROVIDER_BOTTLES;
}

static const gchar *
bottles_get_name(
	LaunchProvider *self
){
	(void)self;
	return "Bottles";
}

static LaunchProviderCapabilities
bottles_get_capabilities(
	LaunchProvider *self
){
	(void)self;
	return LAUNCH_PROVIDER_CAN_LAUNCH | LAUNCH_PROVIDER_CAN_IMPORT | LAUNCH_PROVIDER_TRACKS_EXTERNAL;
}

static gboolean
bottles_is_available(
	LaunchProvider  *self,
	GError         **error
){
	g_autofree gchar *root = launch_bottles_get_root(launch_provider_get_config(self));

	if (root == NULL)
	{
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "no Bottles installation found");
		return FALSE;
	}
	return TRUE;
}

static LaunchCommand *
bottles_build_command(
	LaunchProvider  *self,
	LaunchItem      *item,
	LaunchProfile   *profile,
	GError         **error
){
	g_autofree gchar *root = launch_bottles_get_root(launch_provider_get_config(self));
	g_autoptr(GPtrArray) programs = NULL;
	BottlesProgram *program;
	const gchar *argv[10];
	guint n = 0;

	(void)profile;
	if (root == NULL)
	{
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "no Bottles installation found");
		return NULL;
	}
	programs = list_programs(root);
	program = find_program(programs, launch_item_get_provider_ref(item));
	if (program == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "\"%s\" is no longer in a bottle",
		            launch_item_get_title(item));
		return NULL;
	}
	if (strstr(root, "/.var/app/" BOTTLES_FLATPAK_ID "/") != NULL)
	{
		argv[n++] = "flatpak";
		argv[n++] = "run";
		argv[n++] = "--command=bottles-cli";
		argv[n++] = BOTTLES_FLATPAK_ID;
	}
	else
		argv[n++] = "bottles-cli";
	argv[n++] = "run";
	argv[n++] = "-b";
	argv[n++] = program->bottle_name;
	argv[n++] = "-p";
	argv[n++] = program->name;
	argv[n] = NULL;
	return launch_command_new(argv);
}

/* the program's .exe: Wine runs it under that name */
static gchar *
bottles_get_external_match(
	LaunchProvider *self,
	LaunchItem     *item
){
	g_autofree gchar *root = launch_bottles_get_root(launch_provider_get_config(self));
	g_autoptr(GPtrArray) programs = NULL;
	BottlesProgram *program;

	if (root == NULL)
		return NULL;
	programs = list_programs(root);
	program = find_program(programs, launch_item_get_provider_ref(item));
	if (program == NULL)
		return NULL;
	if (program->executable != NULL && *program->executable != '\0')
		return g_strdup(program->executable);
	return program->path != NULL ? g_path_get_basename(program->path) : NULL;
}

static GPtrArray *
bottles_scan(
	LaunchImporter  *importer,
	GCancellable    *cancellable,
	GError         **error
){
	g_autofree gchar *root = launch_bottles_get_root(launch_provider_get_config(LAUNCH_PROVIDER(importer)));
	g_autoptr(GPtrArray) programs = NULL;
	GPtrArray *results = g_ptr_array_new_with_free_func((GDestroyNotify)launch_scan_result_free);
	guint i;

	if (root == NULL)
		return results;
	programs = list_programs(root);
	for (i = 0; i < programs->len; i++)
	{
		BottlesProgram *program = g_ptr_array_index(programs, i);
		g_autofree gchar *ref = g_strdup_printf("%s:%s", program->bottle_dir, program->id);
		LaunchScanResult *result = launch_scan_result_new(ref, program->name, LAUNCH_ITEM_KIND_GAME);

		result->description = g_strdup_printf("In the \"%s\" bottle", program->bottle_name);
		g_ptr_array_add(results, result);
	}
	if (g_cancellable_set_error_if_cancelled(cancellable, error))
	{
		g_ptr_array_unref(results);
		return NULL;
	}
	return results;
}

/* the bottles directory (a new bottle) and each bottle (a new program) */
static gchar **
bottles_watch_paths(
	LaunchImporter *importer
){
	g_autofree gchar *root = launch_bottles_get_root(launch_provider_get_config(LAUNCH_PROVIDER(importer)));
	g_autoptr(GDir) dir = NULL;
	GPtrArray *paths = g_ptr_array_new();
	const gchar *name;

	if (root != NULL)
	{
		dir = g_dir_open(root, 0, NULL);
		while (dir != NULL && (name = g_dir_read_name(dir)) != NULL)
		{
			gchar *bottle = g_build_filename(root, name, NULL);

			if (g_file_test(bottle, G_FILE_TEST_IS_DIR))
				g_ptr_array_add(paths, bottle);
			else
				g_free(bottle);
		}
		g_ptr_array_add(paths, g_strdup(root));
	}
	g_ptr_array_add(paths, NULL);
	return (gchar **)g_ptr_array_free(paths, FALSE);
}

static void
launch_bottles_provider_importer_init(
	LaunchImporterInterface *iface
){
	iface->scan = bottles_scan;
	iface->get_watch_paths = bottles_watch_paths;
}

static void
launch_bottles_provider_class_init(
	LaunchBottlesProviderClass *klass
){
	LaunchProviderClass *provider_class = LAUNCH_PROVIDER_CLASS(klass);

	provider_class->get_id = bottles_get_id;
	provider_class->get_name = bottles_get_name;
	provider_class->get_capabilities = bottles_get_capabilities;
	provider_class->is_available = bottles_is_available;
	provider_class->build_command = bottles_build_command;
	provider_class->get_external_match = bottles_get_external_match;
}

static void
launch_bottles_provider_init(
	LaunchBottlesProvider *self
){
	(void)self;
}

/**
 * launch_bottles_provider_new:
 * @config: (nullable): the configuration (`providers.bottles.root`)
 *
 * The "bottles" provider: programs added to Bottles.  The item reference
 * is "BOTTLE-DIRECTORY:PROGRAM-ID".
 *
 * Returns: (transfer full): the provider
 */
LaunchProvider *
launch_bottles_provider_new(
	LaunchConfig *config
){
	return g_object_new(LAUNCH_TYPE_BOTTLES_PROVIDER, "config", config, NULL);
}
