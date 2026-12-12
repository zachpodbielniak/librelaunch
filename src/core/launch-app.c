/* launch-app.c - the composition root of librelaunch
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "librelaunch.h"

/**
 * LaunchApp:
 *
 * Owns every long-lived service of one librelaunch process: the
 * configuration, the library store, the launch service, the command
 * registry, the plugin manager and the control server.  Frontends receive
 * it in launch_frontend_run() and reach everything through it; nothing in
 * the library is a hidden process-wide singleton.
 */
struct _LaunchApp
{
	GObject                 parent_instance;

	LaunchConfig           *config;
	LaunchLibrary          *library;
	LaunchService          *service;
	LaunchFrontendRegistry *frontends;
	LaunchControlServer    *control;
	LaunchPluginManager    *plugins;
	LaunchSaves            *saves;
	LaunchGowl             *gowl;
	LaunchMediaManager     *media;
};

G_DEFINE_FINAL_TYPE(LaunchApp, launch_app, G_TYPE_OBJECT)

static void
launch_app_dispose(
	GObject *object
){
	LaunchApp *self;

	self = LAUNCH_APP(object);
	if (self->control != NULL)
		launch_control_server_stop(self->control);
	g_clear_object(&self->control);
	g_clear_object(&self->plugins);
	g_clear_object(&self->saves);
	g_clear_object(&self->gowl);
	g_clear_object(&self->media);
	g_clear_object(&self->frontends);
	g_clear_object(&self->service);
	g_clear_object(&self->library);
	g_clear_object(&self->config);
	G_OBJECT_CLASS(launch_app_parent_class)->dispose(object);
}

static void
launch_app_class_init(
	LaunchAppClass *klass
){
	G_OBJECT_CLASS(klass)->dispose = launch_app_dispose;
}

static void
launch_app_init(
	LaunchApp *self
){
	self->frontends = launch_frontend_registry_new();
}

/**
 * launch_app_new:
 * @config: (nullable): the configuration to run with; %NULL uses the
 *   built-in defaults (tests, embedders that configure in code)
 *
 * Returns: (transfer full): a new application core
 */
LaunchApp *
launch_app_new(
	LaunchConfig *config
){
	LaunchApp *self;

	g_return_val_if_fail(config == NULL || LAUNCH_IS_CONFIG(config), NULL);

	self = g_object_new(LAUNCH_TYPE_APP, NULL);
	self->config = config != NULL ? g_object_ref(config) : launch_config_new();
	return self;
}

/**
 * launch_app_get_config:
 * @self: a #LaunchApp
 *
 * Returns: (transfer none): the configuration
 */
LaunchConfig *
launch_app_get_config(
	LaunchApp *self
){
	g_return_val_if_fail(LAUNCH_IS_APP(self), NULL);
	return self->config;
}

/**
 * launch_app_get_frontends:
 * @self: a #LaunchApp
 *
 * Returns: (transfer none): the frontend registry
 */
LaunchFrontendRegistry *
launch_app_get_frontends(
	LaunchApp *self
){
	g_return_val_if_fail(LAUNCH_IS_APP(self), NULL);
	return self->frontends;
}

static void
on_merge_changed(
	LaunchConfig *config,
	const gchar  *key,
	gpointer      user_data
){
	(void)key;
	launch_library_set_merge_duplicates(user_data, config->library.merge_duplicates);
}

static void
on_default_wrappers_changed(
	LaunchConfig *config,
	const gchar  *key,
	gpointer      user_data
){
	(void)key;
	launch_library_set_default_wrappers(user_data, (const gchar * const *)config->launch.default_wrappers);
}

/**
 * launch_app_startup:
 * @self: a #LaunchApp
 * @error: return location for a #GError
 *
 * Opens what every frontend needs: the library database at
 * `library.database` (or the default path) and the #LaunchService with
 * the built-in providers.  Frontends call this once before using either;
 * calling it again does nothing.
 *
 * Returns: %TRUE on success
 */
gboolean
launch_app_startup(
	LaunchApp  *self,
	GError    **error
){
	g_autofree gchar *path = NULL;

	g_return_val_if_fail(LAUNCH_IS_APP(self), FALSE);

	if (self->library != NULL)
		return TRUE;
	path = launch_config_expand_path(self->config->library.database);
	self->library = launch_library_open(path, error);
	if (self->library == NULL)
		return FALSE;
	self->service = launch_service_new(self->config, self->library);
	launch_library_set_default_wrappers(self->library, (const gchar * const *)self->config->launch.default_wrappers);
	launch_library_set_merge_duplicates(self->library, self->config->library.merge_duplicates);
	g_signal_connect_object(self->config, "changed::library.merge_duplicates", G_CALLBACK(on_merge_changed),
	                        self->library, 0);
	g_signal_connect_object(self->config, "changed::launch.default_wrappers", G_CALLBACK(on_default_wrappers_changed),
	                        self->library, 0);

	/* save-game backups (and their automatic runs around sessions) */
	self->saves = launch_saves_new(self->config, self->library, self->service);
	/* the gowl compositor places what this process launches (while it runs) */
	self->gowl = launch_gowl_new(self->config, self->library, self->service);
	/* media servers: a provider per backend, sync, playback reporting */
	self->media = launch_media_manager_new(self->config, self->library, self->service);

	/* plugins are opt-in: with none enabled nothing is loaded or run */
	self->plugins = launch_plugin_manager_new(self);
	if (self->config->plugins.enabled && self->config->plugins.enable != NULL && self->config->plugins.enable[0] != NULL)
		launch_plugin_manager_load(self->plugins);
	return TRUE;
}

/**
 * launch_app_get_service:
 * @self: a #LaunchApp
 *
 * Returns: (transfer none) (nullable): the launch service, %NULL before
 *   launch_app_startup()
 */
LaunchService *
launch_app_get_service(
	LaunchApp *self
){
	g_return_val_if_fail(LAUNCH_IS_APP(self), NULL);
	return self->service;
}

/**
 * launch_app_get_library:
 * @self: a #LaunchApp
 *
 * Returns: (transfer none) (nullable): the library, %NULL before
 *   launch_app_startup()
 */
LaunchLibrary *
launch_app_get_library(
	LaunchApp *self
){
	g_return_val_if_fail(LAUNCH_IS_APP(self), NULL);
	return self->library;
}

/* library.watch itself, or a watched path or provider switch: rebuild the watches */
static void
on_watch_changed(
	LaunchConfig *config,
	const gchar  *key,
	gpointer      user_data
){
	if (g_strcmp0(key, "library.watch") != 0 && !g_str_has_prefix(key, "providers.") &&
	    g_strcmp0(key, "emulation.rom_dirs") != 0)
		return;
	launch_service_set_watching(user_data, config->library.watch);
}

/**
 * launch_app_start_control:
 * @self: a started #LaunchApp
 * @error: return location for a #GError
 *
 * Serves the control socket and so makes this process the primary
 * instance, unless `control.enabled` is off (then it does nothing and
 * succeeds).  Fails with %LAUNCH_ERROR_CONFLICT when another instance is
 * already primary: hand work to it with #LaunchControlClient.
 *
 * Returns: %TRUE when this process is primary or control is disabled
 */
gboolean
launch_app_start_control(
	LaunchApp  *self,
	GError    **error
){
	g_return_val_if_fail(LAUNCH_IS_APP(self), FALSE);
	g_return_val_if_fail(self->library != NULL, FALSE);

	if (!self->config->control.enabled)
		return TRUE;
	if (self->control == NULL)
		self->control = launch_control_server_new(self);
	if (!launch_control_server_start(self->control, NULL, error))
	{
		g_clear_object(&self->control);
		return FALSE;
	}
	/* the primary instance follows the library's folders (library.watch) */
	launch_service_set_watching(self->service, self->config->library.watch);
	g_signal_connect_object(self->config, "changed", G_CALLBACK(on_watch_changed), self->service, 0);
	/* and runs the save-backup routine (saves.interval_hours) */
	launch_saves_set_scheduled(self->saves, TRUE);
	/* and syncs the media servers (media.sync_minutes) */
	launch_media_manager_set_scheduled(self->media, TRUE);
	return TRUE;
}

/**
 * launch_app_get_control:
 * @self: a #LaunchApp
 *
 * Returns: (transfer none) (nullable): the control server while this
 *   process is the primary instance
 */
LaunchControlServer *
launch_app_get_control(
	LaunchApp *self
){
	g_return_val_if_fail(LAUNCH_IS_APP(self), NULL);
	return self->control;
}

/**
 * launch_app_get_plugins:
 * @self: a started #LaunchApp
 *
 * Returns: (transfer none) (nullable): the plugin manager
 */
LaunchPluginManager *
launch_app_get_plugins(
	LaunchApp *self
){
	g_return_val_if_fail(LAUNCH_IS_APP(self), NULL);
	return self->plugins;
}

/**
 * launch_app_get_saves:
 * @self: a started #LaunchApp
 *
 * Returns: (transfer none) (nullable): the save-game backups, %NULL before
 *   launch_app_startup()
 */
LaunchSaves *
launch_app_get_saves(
	LaunchApp *self
){
	g_return_val_if_fail(LAUNCH_IS_APP(self), NULL);
	return self->saves;
}

/**
 * launch_app_get_media:
 * @self: a started #LaunchApp
 *
 * Returns: (transfer none) (nullable): the media servers, %NULL before
 *   launch_app_startup()
 */
LaunchMediaManager *
launch_app_get_media(
	LaunchApp *self
){
	g_return_val_if_fail(LAUNCH_IS_APP(self), NULL);
	return self->media;
}

/**
 * launch_app_item_in_all_items:
 * @self: a #LaunchApp
 * @item: a library item
 *
 * Whether @item belongs in the "All items" view.  It does not when:
 *
 * - it is marked hidden (and `ui.show_hidden` is off);
 * - its kind is in `all_items.hide_kinds`, its provider in
 *   `all_items.hide_providers`, or one of its tags in
 *   `all_items.hide_tags`;
 * - it came from a media-server library switched out of All items.
 *
 * Every client's All items uses this; other views (a provider, a tag, a
 * media server or library, a search) show such items anyway.
 *
 * Returns: %TRUE when @item shows in All items
 */
gboolean
launch_app_item_in_all_items(
	LaunchApp  *self,
	LaunchItem *item
){
	const LaunchConfigAllItems *rules;
	const gchar * const *tags;
	const gchar *kind;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_APP(self), TRUE);
	g_return_val_if_fail(LAUNCH_IS_ITEM(item), TRUE);

	if (launch_item_get_hidden(item) && !self->config->ui.show_hidden)
		return FALSE;

	/* the general rules: kinds, providers, tags */
	rules = &self->config->all_items;
	kind = launch_enum_to_nick(LAUNCH_TYPE_ITEM_KIND, launch_item_get_kind(item));
	if (rules->hide_kinds != NULL && kind != NULL && g_strv_contains((const gchar * const *)rules->hide_kinds, kind))
		return FALSE;
	if (rules->hide_providers != NULL &&
	    g_strv_contains((const gchar * const *)rules->hide_providers, launch_item_get_provider(item)))
		return FALSE;
	tags = launch_item_get_tags(item);
	for (i = 0; rules->hide_tags != NULL && tags != NULL && tags[i] != NULL; i++)
	{
		if (g_strv_contains((const gchar * const *)rules->hide_tags, tags[i]))
			return FALSE;
	}

	/* a media library switched out */
	return self->media == NULL || launch_media_manager_item_in_all_items(self->media, item);
}

/**
 * launch_app_get_gowl:
 * @self: a started #LaunchApp
 *
 * Returns: (transfer none) (nullable): the gowl integration, %NULL before
 *   launch_app_startup()
 */
LaunchGowl *
launch_app_get_gowl(
	LaunchApp *self
){
	g_return_val_if_fail(LAUNCH_IS_APP(self), NULL);
	return self->gowl;
}
