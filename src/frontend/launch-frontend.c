/* launch-frontend.c - abstract frontend (gtk, cli, daemon, ...)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "librelaunch.h"

/**
 * LaunchFrontend:
 *
 * Abstract base of every frontend.  The built-in frontends are registered
 * by the `librelaunch` binary; other programs may subclass it (from C or
 * through GI) and register their own with
 * launch_frontend_registry_register().
 *
 * The wrappers below never report success for a missing required vfunc:
 * a frontend without `get_name` or `run` is a programming error.
 */
G_DEFINE_ABSTRACT_TYPE(LaunchFrontend, launch_frontend, G_TYPE_OBJECT)

static const gchar * const no_aliases[] = { NULL };

static void
launch_frontend_class_init(
	LaunchFrontendClass *klass
){
	(void)klass;
}

static void
launch_frontend_init(
	LaunchFrontend *self
){
	(void)self;
}

/**
 * launch_frontend_get_name:
 * @self: a #LaunchFrontend
 *
 * Returns: (transfer none): the canonical name
 */
const gchar *
launch_frontend_get_name(
	LaunchFrontend *self
){
	LaunchFrontendClass *klass;

	g_return_val_if_fail(LAUNCH_IS_FRONTEND(self), NULL);
	klass = LAUNCH_FRONTEND_GET_CLASS(self);
	g_return_val_if_fail(klass->get_name != NULL, NULL);
	return klass->get_name(self);
}

/**
 * launch_frontend_get_aliases:
 * @self: a #LaunchFrontend
 *
 * Returns: (transfer none) (array zero-terminated=1): alternative names
 */
const gchar * const *
launch_frontend_get_aliases(
	LaunchFrontend *self
){
	LaunchFrontendClass *klass;

	g_return_val_if_fail(LAUNCH_IS_FRONTEND(self), no_aliases);
	klass = LAUNCH_FRONTEND_GET_CLASS(self);
	if (klass->get_aliases == NULL)
		return no_aliases;
	return klass->get_aliases(self);
}

/**
 * launch_frontend_get_description:
 * @self: a #LaunchFrontend
 *
 * Returns: (transfer none): a one-line description (possibly empty)
 */
const gchar *
launch_frontend_get_description(
	LaunchFrontend *self
){
	LaunchFrontendClass *klass;

	g_return_val_if_fail(LAUNCH_IS_FRONTEND(self), "");
	klass = LAUNCH_FRONTEND_GET_CLASS(self);
	if (klass->get_description == NULL)
		return "";
	return klass->get_description(self);
}

/**
 * launch_frontend_matches:
 * @self: a #LaunchFrontend
 * @name: (nullable): a name from `--frontend`, the environment or the
 *   config
 *
 * Compares case-insensitively against the name and every alias.
 *
 * Returns: %TRUE if @name selects this frontend
 */
gboolean
launch_frontend_matches(
	LaunchFrontend *self,
	const gchar    *name
){
	const gchar * const *aliases;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_FRONTEND(self), FALSE);

	if (name == NULL)
		return FALSE;
	if (g_ascii_strcasecmp(launch_frontend_get_name(self), name) == 0)
		return TRUE;
	aliases = launch_frontend_get_aliases(self);
	for (i = 0; aliases[i] != NULL; i++)
	{
		if (g_ascii_strcasecmp(aliases[i], name) == 0)
			return TRUE;
	}
	return FALSE;
}

/**
 * launch_frontend_is_available:
 * @self: a #LaunchFrontend
 * @error: return location for a #GError
 *
 * Returns: %TRUE if the frontend can run in this environment; otherwise
 *   %FALSE with @error explaining why
 */
gboolean
launch_frontend_is_available(
	LaunchFrontend  *self,
	GError         **error
){
	LaunchFrontendClass *klass;

	g_return_val_if_fail(LAUNCH_IS_FRONTEND(self), FALSE);
	klass = LAUNCH_FRONTEND_GET_CLASS(self);
	if (klass->is_available == NULL)
		return TRUE;
	return klass->is_available(self, error);
}

/**
 * launch_frontend_get_explicit_only:
 * @self: a #LaunchFrontend
 *
 * Whether @self runs only when it is named explicitly and is never chosen
 * as the fallback for an unavailable default (the daemon must not start
 * because a display was missing).
 *
 * Returns: %TRUE if @self is never a fallback
 */
gboolean
launch_frontend_get_explicit_only(
	LaunchFrontend *self
){
	LaunchFrontendClass *klass;

	g_return_val_if_fail(LAUNCH_IS_FRONTEND(self), FALSE);
	klass = LAUNCH_FRONTEND_GET_CLASS(self);
	if (klass->get_explicit_only == NULL)
		return FALSE;
	return klass->get_explicit_only(self);
}

/**
 * launch_frontend_handles_verb:
 * @self: a #LaunchFrontend
 * @verb: (nullable): the first non-option argument
 *
 * Whether `librelaunch VERB ...` selects this frontend without naming it
 * (`librelaunch list` runs the CLI).
 *
 * Returns: %TRUE if @verb belongs to @self
 */
gboolean
launch_frontend_handles_verb(
	LaunchFrontend *self,
	const gchar    *verb
){
	LaunchFrontendClass *klass;

	g_return_val_if_fail(LAUNCH_IS_FRONTEND(self), FALSE);
	if (verb == NULL)
		return FALSE;
	klass = LAUNCH_FRONTEND_GET_CLASS(self);
	if (klass->handles_verb == NULL)
		return FALSE;
	return klass->handles_verb(self, verb);
}

/**
 * launch_frontend_run:
 * @self: a #LaunchFrontend
 * @app: the application core
 * @argc: remaining argument count
 * @argv: (array length=argc): remaining arguments
 *
 * Runs the frontend until it quits.
 *
 * Returns: the process exit status
 */
gint
launch_frontend_run(
	LaunchFrontend *self,
	LaunchApp      *app,
	gint            argc,
	gchar         **argv
){
	LaunchFrontendClass *klass;

	g_return_val_if_fail(LAUNCH_IS_FRONTEND(self), 1);
	g_return_val_if_fail(LAUNCH_IS_APP(app), 1);

	klass = LAUNCH_FRONTEND_GET_CLASS(self);
	if (klass->run == NULL)
	{
		/* a required vfunc: never pretend a run succeeded */
		g_critical("frontend %s does not implement run()", G_OBJECT_TYPE_NAME(self));
		return 1;
	}
	return klass->run(self, app, argc, argv);
}
