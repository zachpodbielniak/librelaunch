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
