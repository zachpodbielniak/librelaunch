/* launch-plugin.c - one plugin: its manifest, grants, storage and hooks
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A plugin is a directory with a plugin.yaml manifest:
 *
 *   id: hello-lua                 (a-z, 0-9, -; unique)
 *   name: Hello Lua
 *   version: 1.0.0
 *   description: ...
 *   runtime: lua | tallow | crispy
 *   entry: main.lua               (inside the directory)
 *   hooks: [item-added, before-launch, ...]
 *   capabilities: [write, launch] (what it asks for; granted in plugins.grants)
 *   settings: {key: default, ...}
 *
 * The manager decides whether it loads; this object holds what the
 * runtime and host API need: grants, settings, a private key-value store
 * ($XDG_DATA_HOME/librelaunch/plugin-data/ID.ini), registered commands
 * and, for native plugins, connected hook handlers.
 */

#include <stdlib.h>
#include <string.h>
#include <yaml-glib.h>

#include "plugin/launch-plugin-private.h"

typedef struct
{
	gchar                *hook;
	LaunchPluginHookFunc  func;
	gpointer              user_data;
	GDestroyNotify        destroy;
} NativeHook;

struct _LaunchPlugin
{
	GObject      parent_instance;

	gchar       *id;
	gchar       *name;
	gchar       *version;
	gchar       *description;
	gchar       *runtime;
	gchar       *dir;
	gchar       *entry_path;
	gchar      **hooks;
	gchar      **capabilities;
	gchar      **grants;
	GHashTable  *settings;      /* key -> default */
	GHashTable  *commands;      /* name -> description */
	GPtrArray   *native_hooks;  /* NativeHook */
	LaunchApp   *app;           /* weak */
	gboolean     loaded;
	gboolean     registering;
	gchar       *load_error;
};

G_DEFINE_FINAL_TYPE(LaunchPlugin, launch_plugin, G_TYPE_OBJECT)

static void
native_hook_free(
	gpointer data
){
	NativeHook *hook = data;

	if (hook->destroy != NULL)
		hook->destroy(hook->user_data);
	g_free(hook->hook);
	g_free(hook);
}

static void
launch_plugin_finalize(
	GObject *object
){
	LaunchPlugin *self = LAUNCH_PLUGIN(object);

	if (self->app != NULL)
		g_object_remove_weak_pointer(G_OBJECT(self->app), (gpointer *)&self->app);
	g_free(self->id);
	g_free(self->name);
	g_free(self->version);
	g_free(self->description);
	g_free(self->runtime);
	g_free(self->dir);
	g_free(self->entry_path);
	g_strfreev(self->hooks);
	g_strfreev(self->capabilities);
	g_strfreev(self->grants);
	g_hash_table_unref(self->settings);
	g_hash_table_unref(self->commands);
	g_ptr_array_unref(self->native_hooks);
	g_free(self->load_error);
	G_OBJECT_CLASS(launch_plugin_parent_class)->finalize(object);
}

static void
launch_plugin_class_init(
	LaunchPluginClass *klass
){
	G_OBJECT_CLASS(klass)->finalize = launch_plugin_finalize;
}

static void
launch_plugin_init(
	LaunchPlugin *self
){
	self->settings = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	self->commands = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	self->native_hooks = g_ptr_array_new_with_free_func(native_hook_free);
	self->hooks = g_new0(gchar *, 1);
	self->capabilities = g_new0(gchar *, 1);
	self->grants = g_new0(gchar *, 1);
}

/* -- the manifest ------------------------------------------------------------ */

static gboolean
valid_id(
	const gchar *id
){
	const gchar *p;

	if (id == NULL || *id == '\0' || strlen(id) > 64)
		return FALSE;
	for (p = id; *p != '\0'; p++)
	{
		if (!g_ascii_islower(*p) && !g_ascii_isdigit(*p) && *p != '-' && *p != '_')
			return FALSE;
	}
	return TRUE;
}

static const gchar *
scalar(
	YamlMapping *mapping,
	const gchar *key
){
	YamlNode *node = yaml_mapping_get_member(mapping, key);

	return node != NULL && yaml_node_get_node_type(node) == YAML_NODE_SCALAR ? yaml_node_get_scalar(node) : NULL;
}

/* a sequence of scalars (or one scalar) as a string vector */
static gchar **
string_list(
	YamlMapping *mapping,
	const gchar *key
){
	YamlNode *node = yaml_mapping_get_member(mapping, key);
	GPtrArray *out = g_ptr_array_new();
	guint i;

	if (node != NULL && yaml_node_get_node_type(node) == YAML_NODE_SEQUENCE)
	{
		YamlSequence *sequence = yaml_node_get_sequence(node);

		for (i = 0; i < yaml_sequence_get_length(sequence); i++)
		{
			YamlNode *element = yaml_sequence_get_element(sequence, i);

			if (yaml_node_get_node_type(element) == YAML_NODE_SCALAR)
				g_ptr_array_add(out, g_strdup(yaml_node_get_scalar(element)));
		}
	}
	else if (node != NULL && yaml_node_get_node_type(node) == YAML_NODE_SCALAR)
		g_ptr_array_add(out, g_strdup(yaml_node_get_scalar(node)));
	g_ptr_array_add(out, NULL);
	return (gchar **)g_ptr_array_free(out, FALSE);
}

/**
 * launch_plugin_new_from_dir:
 * @dir: a plugin directory
 * @error: return location for a #GError
 *
 * Reads @dir/plugin.yaml.  Nothing is loaded or run.
 *
 * Returns: (transfer full) (nullable): the plugin, or %NULL
 *   (%LAUNCH_ERROR_PLUGIN naming the problem)
 */
LaunchPlugin *
launch_plugin_new_from_dir(
	const gchar  *dir,
	GError      **error
){
	g_autoptr(LaunchPlugin) self = NULL;
	g_autoptr(YamlParser) parser = NULL;
	g_autoptr(GError) local = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *text = NULL;
	g_autofree gchar *real_dir = NULL;
	g_autofree gchar *real_entry = NULL;
	YamlNode *root;
	YamlNode *settings;
	YamlMapping *manifest;
	const gchar *entry;
	gsize length;
	guint i;

	g_return_val_if_fail(dir != NULL, NULL);
	path = g_build_filename(dir, "plugin.yaml", NULL);
	if (!g_file_get_contents(path, &text, &length, &local))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "%s: %s", dir, local->message);
		return NULL;
	}
	if (length > LAUNCH_PLUGIN_MAX_SOURCE)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "%s: the manifest is too large", path);
		return NULL;
	}
	parser = yaml_parser_new();
	if (!yaml_parser_load_from_data(parser, text, (gssize)length, &local))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "%s: %s", path, local->message);
		return NULL;
	}
	root = yaml_parser_get_root(parser);
	if (root == NULL || yaml_node_get_node_type(root) != YAML_NODE_MAPPING)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "%s: not a mapping", path);
		return NULL;
	}
	manifest = yaml_node_get_mapping(root);

	self = g_object_new(LAUNCH_TYPE_PLUGIN, NULL);
	self->id = g_strdup(scalar(manifest, "id"));
	if (!valid_id(self->id))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "%s: \"id\" must be a-z, 0-9, - or _", path);
		return NULL;
	}
	self->name = g_strdup(scalar(manifest, "name") != NULL ? scalar(manifest, "name") : self->id);
	self->version = g_strdup(scalar(manifest, "version") != NULL ? scalar(manifest, "version") : "0");
	self->description = g_strdup(scalar(manifest, "description") != NULL ? scalar(manifest, "description") : "");
	self->runtime = g_strdup(scalar(manifest, "runtime"));
	if (self->runtime == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "%s: no \"runtime\" (lua, tallow or crispy)", path);
		return NULL;
	}

	/* the entry must stay inside the plugin's directory */
	entry = scalar(manifest, "entry");
	if (entry == NULL || g_path_is_absolute(entry) || strstr(entry, "..") != NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "%s: \"entry\" must be a file inside the plugin", path);
		return NULL;
	}
	self->dir = g_canonicalize_filename(dir, NULL);
	self->entry_path = g_build_filename(self->dir, entry, NULL);
	real_dir = realpath(self->dir, NULL);
	real_entry = realpath(self->entry_path, NULL);
	if (real_dir == NULL || real_entry == NULL || !g_str_has_prefix(real_entry, real_dir))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "%s: the entry %s is missing or outside the plugin", path,
		            entry);
		return NULL;
	}

	g_strfreev(self->hooks);
	self->hooks = string_list(manifest, "hooks");
	g_strfreev(self->capabilities);
	self->capabilities = string_list(manifest, "capabilities");
	settings = yaml_mapping_get_member(manifest, "settings");
	if (settings != NULL && yaml_node_get_node_type(settings) == YAML_NODE_MAPPING)
	{
		YamlMapping *map = yaml_node_get_mapping(settings);

		for (i = 0; i < yaml_mapping_get_size(map); i++)
		{
			YamlNode *value = yaml_mapping_get_value(map, i);

			if (yaml_node_get_node_type(value) == YAML_NODE_SCALAR)
				g_hash_table_replace(self->settings, g_strdup(yaml_mapping_get_key(map, i)),
				                     g_strdup(yaml_node_get_scalar(value)));
		}
	}
	return g_steal_pointer(&self);
}

/* -- getters ------------------------------------------------------------------ */

/**
 * launch_plugin_get_id:
 * @self: a #LaunchPlugin
 *
 * Returns: the plugin's id
 */
const gchar *
launch_plugin_get_id(
	LaunchPlugin *self
){
	g_return_val_if_fail(LAUNCH_IS_PLUGIN(self), NULL);
	return self->id;
}

/**
 * launch_plugin_get_name:
 * @self: a #LaunchPlugin
 *
 * Returns: its display name
 */
const gchar *
launch_plugin_get_name(
	LaunchPlugin *self
){
	g_return_val_if_fail(LAUNCH_IS_PLUGIN(self), NULL);
	return self->name;
}

/**
 * launch_plugin_get_version:
 * @self: a #LaunchPlugin
 *
 * Returns: its version
 */
const gchar *
launch_plugin_get_version(
	LaunchPlugin *self
){
	g_return_val_if_fail(LAUNCH_IS_PLUGIN(self), NULL);
	return self->version;
}

/**
 * launch_plugin_get_description:
 * @self: a #LaunchPlugin
 *
 * Returns: its description
 */
const gchar *
launch_plugin_get_description(
	LaunchPlugin *self
){
	g_return_val_if_fail(LAUNCH_IS_PLUGIN(self), NULL);
	return self->description;
}

/**
 * launch_plugin_get_runtime:
 * @self: a #LaunchPlugin
 *
 * Returns: "lua", "tallow" or "crispy"
 */
const gchar *
launch_plugin_get_runtime(
	LaunchPlugin *self
){
	g_return_val_if_fail(LAUNCH_IS_PLUGIN(self), NULL);
	return self->runtime;
}

/**
 * launch_plugin_get_dir:
 * @self: a #LaunchPlugin
 *
 * Returns: its directory
 */
const gchar *
launch_plugin_get_dir(
	LaunchPlugin *self
){
	g_return_val_if_fail(LAUNCH_IS_PLUGIN(self), NULL);
	return self->dir;
}

/**
 * launch_plugin_get_entry_path:
 * @self: a #LaunchPlugin
 *
 * Returns: the entry file
 */
const gchar *
launch_plugin_get_entry_path(
	LaunchPlugin *self
){
	g_return_val_if_fail(LAUNCH_IS_PLUGIN(self), NULL);
	return self->entry_path;
}

/**
 * launch_plugin_get_hooks:
 * @self: a #LaunchPlugin
 *
 * Returns: (array zero-terminated=1): the hooks its manifest declares
 */
const gchar * const *
launch_plugin_get_hooks(
	LaunchPlugin *self
){
	g_return_val_if_fail(LAUNCH_IS_PLUGIN(self), NULL);
	return (const gchar * const *)self->hooks;
}

/**
 * launch_plugin_has_hook:
 * @self: a #LaunchPlugin
 * @hook: a hook name
 *
 * Returns: whether the manifest declares @hook
 */
gboolean
launch_plugin_has_hook(
	LaunchPlugin *self,
	const gchar  *hook
){
	g_return_val_if_fail(LAUNCH_IS_PLUGIN(self), FALSE);
	return g_strv_contains((const gchar * const *)self->hooks, hook);
}

/**
 * launch_plugin_get_capabilities:
 * @self: a #LaunchPlugin
 *
 * Returns: (array zero-terminated=1): the capabilities it asks for
 */
const gchar * const *
launch_plugin_get_capabilities(
	LaunchPlugin *self
){
	g_return_val_if_fail(LAUNCH_IS_PLUGIN(self), NULL);
	return (const gchar * const *)self->capabilities;
}

/**
 * launch_plugin_is_granted:
 * @self: a #LaunchPlugin
 * @capability: write, launch, network or files
 *
 * Native (crispy) plugins are trusted with everything; sandboxed ones
 * only with what `plugins.grants` lists as "ID:capability".
 *
 * Returns: whether the plugin may use @capability
 */
gboolean
launch_plugin_is_granted(
	LaunchPlugin *self,
	const gchar  *capability
){
	g_return_val_if_fail(LAUNCH_IS_PLUGIN(self), FALSE);
	if (g_strcmp0(self->runtime, "crispy") == 0)
		return TRUE;
	return g_strv_contains((const gchar * const *)self->grants, capability);
}

/**
 * launch_plugin_check_capability:
 * @self: a #LaunchPlugin
 * @capability: a capability
 * @error: return location for a #GError
 *
 * Returns: %TRUE when granted, else %FALSE with %LAUNCH_ERROR_DENIED
 *   naming the plugins.grants entry that would allow it
 */
gboolean
launch_plugin_check_capability(
	LaunchPlugin  *self,
	const gchar   *capability,
	GError       **error
){
	if (launch_plugin_is_granted(self, capability))
		return TRUE;
	g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_DENIED,
	            "plugin %s may not %s (grant it with plugins.grants: \"%s:%s\")", self->id, capability, self->id,
	            capability);
	return FALSE;
}

/**
 * launch_plugin_get_setting:
 * @self: a #LaunchPlugin
 * @key: a setting
 *
 * Returns: (nullable): the setting's value from the manifest
 */
const gchar *
launch_plugin_get_setting(
	LaunchPlugin *self,
	const gchar  *key
){
	g_return_val_if_fail(LAUNCH_IS_PLUGIN(self), NULL);
	return g_hash_table_lookup(self->settings, key);
}

/* the plugin's private store */
static gchar *
storage_path(
	LaunchPlugin *self
){
	g_autofree gchar *file = g_strdup_printf("%s.ini", self->id);

	return g_build_filename(g_get_user_data_dir(), "librelaunch", "plugin-data", file, NULL);
}

/**
 * launch_plugin_storage_get:
 * @self: a #LaunchPlugin
 * @key: a key
 *
 * Returns: (transfer full) (nullable): the value the plugin stored
 */
gchar *
launch_plugin_storage_get(
	LaunchPlugin *self,
	const gchar  *key
){
	g_autoptr(GKeyFile) file = g_key_file_new();
	g_autofree gchar *path = NULL;

	g_return_val_if_fail(LAUNCH_IS_PLUGIN(self), NULL);
	path = storage_path(self);
	if (!g_key_file_load_from_file(file, path, G_KEY_FILE_NONE, NULL))
		return NULL;
	return g_key_file_get_string(file, "storage", key, NULL);
}

/**
 * launch_plugin_storage_set:
 * @self: a #LaunchPlugin
 * @key: a key
 * @value: (nullable): its value; %NULL removes it
 * @error: return location for a #GError
 *
 * Returns: %TRUE when stored
 */
gboolean
launch_plugin_storage_set(
	LaunchPlugin  *self,
	const gchar   *key,
	const gchar   *value,
	GError       **error
){
	g_autoptr(GKeyFile) file = g_key_file_new();
	g_autofree gchar *path = NULL;
	g_autofree gchar *dir = NULL;

	g_return_val_if_fail(LAUNCH_IS_PLUGIN(self), FALSE);
	g_return_val_if_fail(key != NULL && *key != '\0', FALSE);
	path = storage_path(self);
	dir = g_path_get_dirname(path);
	if (g_mkdir_with_parents(dir, 0700) != 0)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot create %s", dir);
		return FALSE;
	}
	g_key_file_load_from_file(file, path, G_KEY_FILE_KEEP_COMMENTS, NULL);
	if (value != NULL)
		g_key_file_set_string(file, "storage", key, value);
	else
		g_key_file_remove_key(file, "storage", key, NULL);
	return g_key_file_save_to_file(file, path, error);
}

/**
 * launch_plugin_register_command:
 * @self: a #LaunchPlugin
 * @name: a command name
 * @description: one line
 * @error: return location for a #GError
 *
 * Adds a command (run through the "command" hook).  Only possible while
 * the plugin registers, at load time.
 *
 * Returns: %TRUE when added
 */
gboolean
launch_plugin_register_command(
	LaunchPlugin  *self,
	const gchar   *name,
	const gchar   *description,
	GError       **error
){
	g_return_val_if_fail(LAUNCH_IS_PLUGIN(self), FALSE);
	if (!self->registering)
	{
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_DENIED, "commands are registered only at load time");
		return FALSE;
	}
	if (!valid_id(name))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "\"%s\" is not a command name", name != NULL ? name : "");
		return FALSE;
	}
	g_hash_table_replace(self->commands, g_strdup(name), g_strdup(description != NULL ? description : ""));
	return TRUE;
}

/**
 * launch_plugin_list_commands:
 * @self: a #LaunchPlugin
 *
 * Returns: (transfer full) (array zero-terminated=1): its commands, sorted
 */
gchar **
launch_plugin_list_commands(
	LaunchPlugin *self
){
	g_autoptr(GPtrArray) names = g_ptr_array_new();
	GHashTableIter iter;
	gpointer key;

	g_return_val_if_fail(LAUNCH_IS_PLUGIN(self), NULL);
	g_hash_table_iter_init(&iter, self->commands);
	while (g_hash_table_iter_next(&iter, &key, NULL))
		g_ptr_array_add(names, g_strdup(key));
	g_ptr_array_sort_values(names, (GCompareFunc)g_strcmp0);
	g_ptr_array_add(names, NULL);
	return (gchar **)g_ptr_array_free(g_steal_pointer(&names), FALSE);
}

/**
 * launch_plugin_get_command_description:
 * @self: a #LaunchPlugin
 * @name: a command
 *
 * Returns: (nullable): its description, %NULL for an unknown command
 */
const gchar *
launch_plugin_get_command_description(
	LaunchPlugin *self,
	const gchar  *name
){
	g_return_val_if_fail(LAUNCH_IS_PLUGIN(self), NULL);
	return g_hash_table_lookup(self->commands, name);
}

/**
 * launch_plugin_connect_hook:
 * @self: a #LaunchPlugin
 * @hook: a hook name
 * @func: (scope notified) (closure user_data) (destroy destroy): the handler
 * @user_data: data for @func
 * @destroy: (nullable): frees @user_data
 *
 * For native plugins: handles @hook in C.
 */
void
launch_plugin_connect_hook(
	LaunchPlugin         *self,
	const gchar          *hook,
	LaunchPluginHookFunc  func,
	gpointer              user_data,
	GDestroyNotify        destroy
){
	NativeHook *native;

	g_return_if_fail(LAUNCH_IS_PLUGIN(self));
	g_return_if_fail(hook != NULL && func != NULL);
	native = g_new0(NativeHook, 1);
	native->hook = g_strdup(hook);
	native->func = func;
	native->user_data = user_data;
	native->destroy = destroy;
	g_ptr_array_add(self->native_hooks, native);
}

/**
 * launch_plugin_get_app:
 * @self: a #LaunchPlugin
 *
 * Returns: (transfer none) (nullable): the app the plugin runs in
 */
LaunchApp *
launch_plugin_get_app(
	LaunchPlugin *self
){
	g_return_val_if_fail(LAUNCH_IS_PLUGIN(self), NULL);
	return self->app;
}

/**
 * launch_plugin_is_loaded:
 * @self: a #LaunchPlugin
 *
 * Returns: whether it is loaded and receives hooks
 */
gboolean
launch_plugin_is_loaded(
	LaunchPlugin *self
){
	g_return_val_if_fail(LAUNCH_IS_PLUGIN(self), FALSE);
	return self->loaded;
}

/**
 * launch_plugin_get_load_error:
 * @self: a #LaunchPlugin
 *
 * Returns: (nullable): why it did not load, if it failed
 */
const gchar *
launch_plugin_get_load_error(
	LaunchPlugin *self
){
	g_return_val_if_fail(LAUNCH_IS_PLUGIN(self), NULL);
	return self->load_error;
}

/* -- private -------------------------------------------------------------------- */

void
launch_plugin_set_app(
	LaunchPlugin *self,
	LaunchApp    *app
){
	if (self->app != NULL)
		g_object_remove_weak_pointer(G_OBJECT(self->app), (gpointer *)&self->app);
	self->app = app;
	if (app != NULL)
		g_object_add_weak_pointer(G_OBJECT(app), (gpointer *)&self->app);
}

/* the "ID:capability" entries of plugins.grants that are this plugin's */
void
launch_plugin_set_grants(
	LaunchPlugin         *self,
	const gchar * const  *grants
){
	GPtrArray *mine = g_ptr_array_new();
	gsize id_len = strlen(self->id);
	guint i;

	for (i = 0; grants != NULL && grants[i] != NULL; i++)
	{
		if (strncmp(grants[i], self->id, id_len) == 0 && grants[i][id_len] == ':')
			g_ptr_array_add(mine, g_strdup(grants[i] + id_len + 1));
	}
	g_ptr_array_add(mine, NULL);
	g_strfreev(self->grants);
	self->grants = (gchar **)g_ptr_array_free(mine, FALSE);
}

void
launch_plugin_set_loaded(
	LaunchPlugin *self,
	gboolean      loaded,
	const gchar  *error_message
){
	/* copy first: @error_message may be our own load_error */
	gchar *copy = g_strdup(error_message);

	self->loaded = loaded;
	g_free(self->load_error);
	self->load_error = copy;
}

void
launch_plugin_set_registering(
	LaunchPlugin *self,
	gboolean      registering
){
	self->registering = registering;
}

gboolean
launch_plugin_is_registering(
	LaunchPlugin *self
){
	return self->registering;
}

gboolean
launch_plugin_has_native_hooks(
	LaunchPlugin *self
){
	return self->native_hooks->len > 0;
}

gboolean
launch_plugin_call_native_hooks(
	LaunchPlugin  *self,
	const gchar   *hook,
	GVariant      *payload,
	GVariant     **result,
	GError       **error
){
	guint i;

	if (result != NULL)
		*result = NULL;
	for (i = 0; i < self->native_hooks->len; i++)
	{
		NativeHook *native = g_ptr_array_index(self->native_hooks, i);
		GVariant *answer = NULL;

		if (g_strcmp0(native->hook, hook) != 0)
			continue;
		if (!native->func(self, hook, payload, result != NULL ? &answer : NULL, native->user_data, error))
			return FALSE;
		/* the last handler with an answer wins */
		if (answer != NULL && result != NULL)
		{
			g_clear_pointer(result, g_variant_unref);
			*result = g_variant_ref_sink(answer);
		}
		else if (answer != NULL)
			g_variant_unref(g_variant_ref_sink(answer));
	}
	return TRUE;
}
