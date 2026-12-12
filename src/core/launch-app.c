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

	LaunchFrontendRegistry *frontends;
};

G_DEFINE_FINAL_TYPE(LaunchApp, launch_app, G_TYPE_OBJECT)

static void
launch_app_dispose(
	GObject *object
){
	LaunchApp *self;

	self = LAUNCH_APP(object);
	g_clear_object(&self->frontends);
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
 *
 * Returns: (transfer full): a new application core
 */
LaunchApp *
launch_app_new(
	void
){
	return g_object_new(LAUNCH_TYPE_APP, NULL);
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
