/* launch-plugin-manager.c - finding, loading and calling plugins
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Plugins are opt-in.  Every directory with a plugin.yaml under the
 * search directories is *found*; one is *loaded* only when
 *
 *   plugins.enabled is on, its id is in plugins.enable, and it is not in
 *   plugins.disabled,
 *
 * and its runtime is in this build.  Sandboxed runtimes (lua, tallow) get
 * only the capabilities plugins.grants lists for them; native (crispy)
 * plugins are trusted with everything, which enabling them means.
 *
 * Search directories, first match of an id wins: plugins.dirs, then
 * $XDG_DATA_HOME/librelaunch/plugins, then DATADIR/librelaunch/plugins and
 * each $XDG_DATA_DIRS/librelaunch/plugins.
 *
 * Hooks reach loaded plugins in load order.  Broadcast hooks (item-added,
 * item-changed, session-started, session-ended, scan-finished,
 * metadata-fetched) ignore answers and only log failures.  before-launch
 * reduces: each plugin may add environment ("env"), arguments ("prepend",
 * "append") or refuse ("veto": reason), and a refusal ends the launch.
 */

#include <string.h>

#include "plugin/launch-plugin-private.h"

typedef struct
{
	LaunchPlugin        *plugin;
	LaunchPluginRuntime *runtime;    /* NULL until loaded */
} Entry;

struct _LaunchPluginManager
{
	GObject     parent_instance;

	LaunchApp  *app;         /* weak: the app owns the manager */
	GPtrArray  *entries;     /* Entry, discovery order */
	GPtrArray  *handlers;    /* GObject instance, handler id pairs */
	gboolean    launch_hook; /* the before-launch hook is on the service */
};

/* a dictionary started from an a{sv} (floating or not) */
static void
dict_from(
	GVariantDict *dict,
	GVariant     *from
){
	g_autoptr(GVariant) owned = from != NULL ? g_variant_ref_sink(from) : NULL;

	g_variant_dict_init(dict, owned);
}

G_DEFINE_FINAL_TYPE(LaunchPluginManager, launch_plugin_manager, G_TYPE_OBJECT)

static void
entry_free(
	gpointer data
){
	Entry *entry = data;

	if (entry->runtime != NULL)
		launch_plugin_runtime_unload(entry->runtime);
	g_clear_object(&entry->runtime);
	g_clear_object(&entry->plugin);
	g_free(entry);
}

static void
disconnect_all(
	LaunchPluginManager *self
){
	guint i;

	for (i = 0; i + 1 < self->handlers->len; i += 2)
	{
		GObject *instance = g_ptr_array_index(self->handlers, i);

		g_signal_handler_disconnect(instance, (gulong)GPOINTER_TO_SIZE(g_ptr_array_index(self->handlers, i + 1)));
		g_object_unref(instance);
	}
	g_ptr_array_set_size(self->handlers, 0);
}

static void
launch_plugin_manager_dispose(
	GObject *object
){
	LaunchPluginManager *self = LAUNCH_PLUGIN_MANAGER(object);

	launch_plugin_manager_unload(self);
	G_OBJECT_CLASS(launch_plugin_manager_parent_class)->dispose(object);
}

static void
launch_plugin_manager_finalize(
	GObject *object
){
	LaunchPluginManager *self = LAUNCH_PLUGIN_MANAGER(object);

	g_ptr_array_unref(self->entries);
	g_ptr_array_unref(self->handlers);
	if (self->app != NULL)
		g_object_remove_weak_pointer(G_OBJECT(self->app), (gpointer *)&self->app);
	G_OBJECT_CLASS(launch_plugin_manager_parent_class)->finalize(object);
}

static void
launch_plugin_manager_class_init(
	LaunchPluginManagerClass *klass
){
	G_OBJECT_CLASS(klass)->dispose = launch_plugin_manager_dispose;
	G_OBJECT_CLASS(klass)->finalize = launch_plugin_manager_finalize;
}

static void
launch_plugin_manager_init(
	LaunchPluginManager *self
){
	self->entries = g_ptr_array_new_with_free_func(entry_free);
	self->handlers = g_ptr_array_new();
}

/**
 * launch_plugin_manager_new:
 * @app: the app plugins run in (started)
 *
 * Returns: (transfer full): a manager; nothing is loaded yet
 */
LaunchPluginManager *
launch_plugin_manager_new(
	LaunchApp *app
){
	LaunchPluginManager *self;

	g_return_val_if_fail(LAUNCH_IS_APP(app), NULL);
	self = g_object_new(LAUNCH_TYPE_PLUGIN_MANAGER, NULL);
	self->app = app;
	g_object_add_weak_pointer(G_OBJECT(app), (gpointer *)&self->app);
	return self;
}

static LaunchConfig *
config_of(
	LaunchPluginManager *self
){
	return launch_app_get_config(self->app);
}

/**
 * launch_plugin_manager_get_search_dirs:
 * @self: a #LaunchPluginManager
 *
 * Returns: (transfer full) (array zero-terminated=1): where plugins are
 *   looked for, in order
 */
gchar **
launch_plugin_manager_get_search_dirs(
	LaunchPluginManager *self
){
	LaunchConfig *config;
	GPtrArray *dirs;
	const gchar * const *system;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_PLUGIN_MANAGER(self), NULL);
	config = config_of(self);
	dirs = g_ptr_array_new();
	for (i = 0; config->plugins.dirs != NULL && config->plugins.dirs[i] != NULL; i++)
		g_ptr_array_add(dirs, launch_config_expand_path(config->plugins.dirs[i]));
	g_ptr_array_add(dirs, g_build_filename(g_get_user_data_dir(), "librelaunch", "plugins", NULL));
	g_ptr_array_add(dirs, g_build_filename(LAUNCH_DATADIR, "plugins", NULL));
	system = g_get_system_data_dirs();
	for (i = 0; system[i] != NULL; i++)
		g_ptr_array_add(dirs, g_build_filename(system[i], "librelaunch", "plugins", NULL));
	g_ptr_array_add(dirs, NULL);
	return (gchar **)g_ptr_array_free(dirs, FALSE);
}

/* every plugin directory found, the first of an id winning */
static void
discover(
	LaunchPluginManager *self
){
	g_auto(GStrv) dirs = launch_plugin_manager_get_search_dirs(self);
	guint i;

	g_ptr_array_set_size(self->entries, 0);
	for (i = 0; dirs[i] != NULL; i++)
	{
		g_autoptr(GDir) handle = g_dir_open(dirs[i], 0, NULL);
		g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func(g_free);
		const gchar *name;
		guint j;

		while (handle != NULL && (name = g_dir_read_name(handle)) != NULL)
			g_ptr_array_add(names, g_strdup(name));
		g_ptr_array_sort_values(names, (GCompareFunc)g_strcmp0);
		for (j = 0; j < names->len; j++)
		{
			g_autofree gchar *dir = g_build_filename(dirs[i], g_ptr_array_index(names, j), NULL);
			g_autofree gchar *manifest = g_build_filename(dir, "plugin.yaml", NULL);
			g_autoptr(GError) error = NULL;
			LaunchPlugin *plugin;
			Entry *entry;

			if (!g_file_test(manifest, G_FILE_TEST_IS_REGULAR))
				continue;
			plugin = launch_plugin_new_from_dir(dir, &error);
			if (plugin == NULL)
			{
				g_warning("%s", error->message);
				continue;
			}
			if (launch_plugin_manager_lookup(self, launch_plugin_get_id(plugin)) != NULL)
			{
				g_object_unref(plugin);
				continue;
			}
			launch_plugin_set_app(plugin, self->app);
			launch_plugin_set_grants(plugin, (const gchar * const *)config_of(self)->plugins.grants);
			entry = g_new0(Entry, 1);
			entry->plugin = plugin;
			g_ptr_array_add(self->entries, entry);
		}
	}
}

/**
 * launch_plugin_manager_is_enabled:
 * @self: a #LaunchPluginManager
 * @id: a plugin id
 *
 * Returns: whether the configuration turns @id on
 */
gboolean
launch_plugin_manager_is_enabled(
	LaunchPluginManager *self,
	const gchar         *id
){
	LaunchConfig *config;

	g_return_val_if_fail(LAUNCH_IS_PLUGIN_MANAGER(self), FALSE);
	config = config_of(self);
	return config->plugins.enabled && config->plugins.enable != NULL &&
	       g_strv_contains((const gchar * const *)config->plugins.enable, id) &&
	       (config->plugins.disabled == NULL || !g_strv_contains((const gchar * const *)config->plugins.disabled, id));
}

/* -- dispatch --------------------------------------------------------------------- */

static Entry *
find_entry(
	LaunchPluginManager *self,
	const gchar         *id
){
	guint i;

	for (i = 0; i < self->entries->len; i++)
	{
		Entry *entry = g_ptr_array_index(self->entries, i);

		if (g_strcmp0(launch_plugin_get_id(entry->plugin), id) == 0)
			return entry;
	}
	return NULL;
}

/* calls @hook on one plugin; FALSE + error on failure */
static gboolean
call_entry(
	Entry        *entry,
	const gchar  *hook,
	GVariant     *payload,
	GVariant    **result,
	GError      **error
){
	if (entry->runtime == NULL || !launch_plugin_is_loaded(entry->plugin))
		return TRUE;
	return launch_plugin_runtime_call_hook(entry->runtime, hook, payload, result, error);
}

/**
 * launch_plugin_manager_dispatch:
 * @self: a #LaunchPluginManager
 * @hook: a broadcast hook
 * @payload: (transfer floating): an a{sv}
 *
 * Calls @hook on every loaded plugin that declares it; failures are logged.
 */
void
launch_plugin_manager_dispatch(
	LaunchPluginManager *self,
	const gchar         *hook,
	GVariant            *payload
){
	g_autoptr(GVariant) owned = NULL;
	guint i;

	g_return_if_fail(LAUNCH_IS_PLUGIN_MANAGER(self));
	owned = g_variant_ref_sink(payload);
	for (i = 0; i < self->entries->len; i++)
	{
		Entry *entry = g_ptr_array_index(self->entries, i);
		g_autoptr(GError) error = NULL;

		if (!launch_plugin_has_hook(entry->plugin, hook))
			continue;
		if (!call_entry(entry, hook, owned, NULL, &error))
			g_warning("plugin %s, %s: %s", launch_plugin_get_id(entry->plugin), hook, error->message);
	}
}

/* before-launch: every plugin in turn may change the command or refuse */
static gboolean
before_launch(
	LaunchService  *service,
	LaunchItem     *item,
	LaunchCommand  *command,
	gpointer        user_data,
	GError        **error
){
	LaunchPluginManager *self = user_data;
	g_autoptr(GVariant) payload = NULL;
	guint i;

	(void)service;
	{
		GVariantDict dict;
		g_auto(GStrv) argv = launch_command_get_argv(command);

		dict_from(&dict, launch_plugin_item_payload(item));
		g_variant_dict_insert_value(&dict, "argv", g_variant_new_strv((const gchar * const *)argv, -1));
		payload = g_variant_ref_sink(g_variant_dict_end(&dict));
	}
	for (i = 0; i < self->entries->len; i++)
	{
		Entry *entry = g_ptr_array_index(self->entries, i);
		g_autoptr(GVariant) answer = NULL;
		g_autoptr(GError) local = NULL;
		const gchar *veto = NULL;

		if (!launch_plugin_has_hook(entry->plugin, LAUNCH_HOOK_BEFORE_LAUNCH))
			continue;
		if (!call_entry(entry, LAUNCH_HOOK_BEFORE_LAUNCH, payload, &answer, &local))
		{
			/* a failing plugin does not stop your launch */
			g_warning("plugin %s, before-launch: %s", launch_plugin_get_id(entry->plugin), local->message);
			continue;
		}
		if (answer == NULL || !g_variant_is_of_type(answer, G_VARIANT_TYPE_VARDICT))
			continue;
		if (g_variant_lookup(answer, "veto", "&s", &veto) && veto != NULL && *veto != '\0')
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_DENIED, "plugin %s refused the launch: %s",
			            launch_plugin_get_id(entry->plugin), veto);
			return FALSE;
		}
		{
			g_autoptr(GVariant) env = g_variant_lookup_value(answer, "env", G_VARIANT_TYPE_VARDICT);
			g_autoptr(GVariant) prepend = g_variant_lookup_value(answer, "prepend", G_VARIANT_TYPE_STRING_ARRAY);
			g_autoptr(GVariant) append = g_variant_lookup_value(answer, "append", G_VARIANT_TYPE_STRING_ARRAY);

			if (env != NULL)
			{
				GVariantIter iter;
				const gchar *key;
				GVariant *value;

				g_variant_iter_init(&iter, env);
				while (g_variant_iter_next(&iter, "{&sv}", &key, &value))
				{
					if (g_variant_is_of_type(value, G_VARIANT_TYPE_STRING))
						launch_command_set_env(command, key, g_variant_get_string(value, NULL));
					g_variant_unref(value);
				}
			}
			if (prepend != NULL && g_variant_n_children(prepend) > 0)
			{
				g_autofree const gchar **strv = g_variant_get_strv(prepend, NULL);

				launch_command_prepend_strv(command, strv);
			}
			if (append != NULL)
			{
				g_autofree const gchar **strv = g_variant_get_strv(append, NULL);

				launch_command_append_strv(command, strv);
			}
		}
	}
	return TRUE;
}

/* -- library and service events --------------------------------------------------- */

static void
watch(
	LaunchPluginManager *self,
	gpointer             instance,
	gulong               handler
){
	g_ptr_array_add(self->handlers, g_object_ref(instance));
	g_ptr_array_add(self->handlers, GSIZE_TO_POINTER((gsize)handler));
}

static void
on_item_added(
	LaunchLibrary *library,
	LaunchItem    *item,
	gpointer       user_data
){
	(void)library;
	launch_plugin_manager_dispatch(user_data, LAUNCH_HOOK_ITEM_ADDED, launch_plugin_item_payload(item));
}

static void
on_item_changed(
	LaunchLibrary *library,
	LaunchItem    *item,
	gpointer       user_data
){
	(void)library;
	launch_plugin_manager_dispatch(user_data, LAUNCH_HOOK_ITEM_CHANGED, launch_plugin_item_payload(item));
}

static GVariant *
session_payload(
	LaunchSession *session
){
	GVariantDict dict;
	LaunchItem *item = launch_session_get_item(session);

	dict_from(&dict, item != NULL ? launch_plugin_item_payload(item) : NULL);
	g_variant_dict_insert(&dict, "session", "x", launch_session_get_id(session));
	g_variant_dict_insert(&dict, "pid", "i", launch_session_get_pid(session));
	g_variant_dict_insert(&dict, "elapsed", "x", launch_session_get_elapsed(session));
	if (launch_session_get_state(session) == LAUNCH_SESSION_EXITED)
	{
		g_autofree gchar *status = g_strdup_printf("%d", launch_session_get_exit_status(session));

		g_variant_dict_insert(&dict, "exit_status", "s", status);
	}
	return g_variant_dict_end(&dict);
}

static void
on_session_started(
	LaunchService *service,
	LaunchSession *session,
	gpointer       user_data
){
	(void)service;
	launch_plugin_manager_dispatch(user_data, LAUNCH_HOOK_SESSION_STARTED, session_payload(session));
}

static void
on_session_ended(
	LaunchService *service,
	LaunchSession *session,
	gpointer       user_data
){
	(void)service;
	launch_plugin_manager_dispatch(user_data, LAUNCH_HOOK_SESSION_ENDED, session_payload(session));
}

static void
on_scan_finished(
	LaunchService *service,
	const gchar   *provider,
	guint          added,
	guint          updated,
	gpointer       user_data
){
	GVariantDict dict;

	(void)service;
	g_variant_dict_init(&dict, NULL);
	g_variant_dict_insert(&dict, "provider", "s", provider != NULL ? provider : "");
	g_variant_dict_insert(&dict, "added", "u", added);
	g_variant_dict_insert(&dict, "updated", "u", updated);
	launch_plugin_manager_dispatch(user_data, LAUNCH_HOOK_SCAN_FINISHED, g_variant_dict_end(&dict));
}

static void
on_metadata_fetched(
	LaunchService *service,
	LaunchItem    *item,
	guint          changes,
	gpointer       user_data
){
	GVariantDict dict;

	(void)service;
	dict_from(&dict, launch_plugin_item_payload(item));
	g_variant_dict_insert(&dict, "changes", "u", changes);
	launch_plugin_manager_dispatch(user_data, LAUNCH_HOOK_METADATA_FETCHED, g_variant_dict_end(&dict));
}

static void
hook_up(
	LaunchPluginManager *self
){
	LaunchLibrary *library = launch_app_get_library(self->app);
	LaunchService *service = launch_app_get_service(self->app);

	if (self->handlers->len > 0)
		return;
	watch(self, library, g_signal_connect(library, "item-added", G_CALLBACK(on_item_added), self));
	watch(self, library, g_signal_connect(library, "item-changed", G_CALLBACK(on_item_changed), self));
	watch(self, service, g_signal_connect(service, "session-started", G_CALLBACK(on_session_started), self));
	watch(self, service, g_signal_connect(service, "session-ended", G_CALLBACK(on_session_ended), self));
	watch(self, service, g_signal_connect(service, "scan-finished", G_CALLBACK(on_scan_finished), self));
	watch(self, service, g_signal_connect(service, "metadata-fetched", G_CALLBACK(on_metadata_fetched), self));
	/* once: the service keeps a reference so a launch never reaches a freed
	 * manager, and before_launch() skips plugins that are not loaded */
	if (!self->launch_hook)
	{
		launch_service_add_launch_hook(service, before_launch, g_object_ref(self), g_object_unref);
		self->launch_hook = TRUE;
	}
}

/* -- loading ---------------------------------------------------------------------- */

/**
 * launch_plugin_manager_load:
 * @self: a #LaunchPluginManager
 *
 * Finds every plugin and loads the enabled ones.  A plugin that fails to
 * load is reported (launch_plugin_get_load_error()) and skipped; the
 * others still load.
 *
 * Returns: how many plugins are loaded
 */
guint
launch_plugin_manager_load(
	LaunchPluginManager *self
){
	guint loaded;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_PLUGIN_MANAGER(self), 0);
	launch_plugin_manager_unload(self);
	discover(self);
	loaded = 0;
	for (i = 0; i < self->entries->len; i++)
	{
		Entry *entry = g_ptr_array_index(self->entries, i);
		g_autoptr(GError) error = NULL;
		const gchar *id = launch_plugin_get_id(entry->plugin);

		if (!launch_plugin_manager_is_enabled(self, id))
			continue;
		entry->runtime = launch_plugin_runtime_new_for_name(launch_plugin_get_runtime(entry->plugin),
		                                                    config_of(self), &error);
		if (entry->runtime == NULL || !launch_plugin_runtime_load(entry->runtime, entry->plugin, &error))
		{
			g_warning("plugin %s did not load: %s", id, error->message);
			launch_plugin_set_loaded(entry->plugin, FALSE, error->message);
			g_clear_object(&entry->runtime);
			continue;
		}
		launch_plugin_set_loaded(entry->plugin, TRUE, NULL);
		loaded++;
	}
	if (loaded > 0)
		hook_up(self);
	return loaded;
}

/**
 * launch_plugin_manager_list:
 * @self: a #LaunchPluginManager
 *
 * Returns: (transfer container) (element-type LaunchPlugin): every plugin
 *   found by the last load, loaded or not
 */
GPtrArray *
launch_plugin_manager_list(
	LaunchPluginManager *self
){
	GPtrArray *out;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_PLUGIN_MANAGER(self), NULL);
	out = g_ptr_array_new_with_free_func(g_object_unref);
	for (i = 0; i < self->entries->len; i++)
		g_ptr_array_add(out, g_object_ref(((Entry *)g_ptr_array_index(self->entries, i))->plugin));
	return out;
}

/**
 * launch_plugin_manager_lookup:
 * @self: a #LaunchPluginManager
 * @id: a plugin id
 *
 * Returns: (transfer none) (nullable): the plugin
 */
LaunchPlugin *
launch_plugin_manager_lookup(
	LaunchPluginManager *self,
	const gchar         *id
){
	Entry *entry;

	g_return_val_if_fail(LAUNCH_IS_PLUGIN_MANAGER(self), NULL);
	entry = find_entry(self, id);
	return entry != NULL ? entry->plugin : NULL;
}

/**
 * launch_plugin_manager_run_command:
 * @self: a #LaunchPluginManager
 * @plugin_id: a loaded plugin
 * @command: one of its commands
 * @argument: (nullable): an argument
 * @output: (out) (optional) (transfer full) (nullable): what it answered
 * @error: return location for a #GError
 *
 * Runs a plugin's command through its "command" hook.
 *
 * Returns: %TRUE when it ran
 */
gboolean
launch_plugin_manager_run_command(
	LaunchPluginManager  *self,
	const gchar          *plugin_id,
	const gchar          *command,
	const gchar          *argument,
	gchar               **output,
	GError              **error
){
	g_autoptr(GVariant) answer = NULL;
	g_autoptr(GVariant) payload = NULL;
	GVariantDict dict;
	Entry *entry;

	g_return_val_if_fail(LAUNCH_IS_PLUGIN_MANAGER(self), FALSE);
	if (output != NULL)
		*output = NULL;
	entry = find_entry(self, plugin_id);
	if (entry == NULL || !launch_plugin_is_loaded(entry->plugin))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no loaded plugin \"%s\"", plugin_id);
		return FALSE;
	}
	if (launch_plugin_get_command_description(entry->plugin, command) == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "plugin %s has no command \"%s\"", plugin_id, command);
		return FALSE;
	}
	g_variant_dict_init(&dict, NULL);
	g_variant_dict_insert(&dict, "command", "s", command);
	g_variant_dict_insert(&dict, "argument", "s", argument != NULL ? argument : "");
	payload = g_variant_ref_sink(g_variant_dict_end(&dict));
	if (!call_entry(entry, LAUNCH_HOOK_COMMAND, payload, &answer, error))
		return FALSE;
	if (output != NULL && answer != NULL && g_variant_is_of_type(answer, G_VARIANT_TYPE_VARDICT))
		g_variant_lookup(answer, "output", "s", output);
	return TRUE;
}

/**
 * launch_plugin_manager_unload:
 * @self: a #LaunchPluginManager
 *
 * Stops calling plugins and releases their runtimes (native code stays
 * resident).
 */
void
launch_plugin_manager_unload(
	LaunchPluginManager *self
){
	guint i;

	g_return_if_fail(LAUNCH_IS_PLUGIN_MANAGER(self));
	disconnect_all(self);
	for (i = 0; i < self->entries->len; i++)
	{
		Entry *entry = g_ptr_array_index(self->entries, i);

		if (entry->runtime != NULL)
			launch_plugin_runtime_unload(entry->runtime);
		g_clear_object(&entry->runtime);
		launch_plugin_set_loaded(entry->plugin, FALSE, launch_plugin_get_load_error(entry->plugin));
	}
}
