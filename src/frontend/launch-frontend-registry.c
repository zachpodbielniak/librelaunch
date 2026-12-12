/* launch-frontend-registry.c - the set of frontends and how one is chosen
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "librelaunch.h"

/**
 * LaunchFrontendRegistry:
 *
 * Holds the registered #LaunchFrontend objects in registration order and
 * applies the selection rule:
 *
 * 1. an explicit name (`--frontend`) must exist and be available;
 * 2. otherwise `$LAUNCH_FRONTEND`, then the configured `ui.frontend`, then
 *    #LAUNCH_FRONTEND_DEFAULT;
 * 3. an implicit choice that cannot run here (no display for GTK) falls
 *    back to the first available frontend that is not explicit-only, with
 *    a notice saying so.
 */
struct _LaunchFrontendRegistry
{
	GObject     parent_instance;

	GListStore *frontends;  /* owned LaunchFrontend, registration order */
};

G_DEFINE_FINAL_TYPE(LaunchFrontendRegistry, launch_frontend_registry, G_TYPE_OBJECT)

static void
launch_frontend_registry_dispose(
	GObject *object
){
	LaunchFrontendRegistry *self;

	self = LAUNCH_FRONTEND_REGISTRY(object);
	g_clear_object(&self->frontends);
	G_OBJECT_CLASS(launch_frontend_registry_parent_class)->dispose(object);
}

static void
launch_frontend_registry_class_init(
	LaunchFrontendRegistryClass *klass
){
	G_OBJECT_CLASS(klass)->dispose = launch_frontend_registry_dispose;
}

static void
launch_frontend_registry_init(
	LaunchFrontendRegistry *self
){
	self->frontends = g_list_store_new(LAUNCH_TYPE_FRONTEND);
}

/**
 * launch_frontend_registry_new:
 *
 * Returns: (transfer full): an empty registry
 */
LaunchFrontendRegistry *
launch_frontend_registry_new(
	void
){
	return g_object_new(LAUNCH_TYPE_FRONTEND_REGISTRY, NULL);
}

/**
 * launch_frontend_registry_lookup:
 * @self: a #LaunchFrontendRegistry
 * @name: (nullable): a frontend name or alias
 *
 * Returns: (transfer none) (nullable): the matching frontend
 */
LaunchFrontend *
launch_frontend_registry_lookup(
	LaunchFrontendRegistry *self,
	const gchar            *name
){
	guint i;
	guint n;

	g_return_val_if_fail(LAUNCH_IS_FRONTEND_REGISTRY(self), NULL);

	if (name == NULL || *name == '\0')
		return NULL;
	n = g_list_model_get_n_items(G_LIST_MODEL(self->frontends));
	for (i = 0; i < n; i++)
	{
		g_autoptr(LaunchFrontend) frontend = NULL;

		frontend = g_list_model_get_item(G_LIST_MODEL(self->frontends), i);
		if (launch_frontend_matches(frontend, name))
			return frontend; /* the store still holds a reference */
	}
	return NULL;
}

/**
 * launch_frontend_registry_lookup_verb:
 * @self: a #LaunchFrontendRegistry
 * @verb: (nullable): the first non-option argument
 *
 * Finds the frontend that claims @verb (`list` belongs to the CLI).
 *
 * Returns: (transfer none) (nullable): the frontend handling @verb
 */
LaunchFrontend *
launch_frontend_registry_lookup_verb(
	LaunchFrontendRegistry *self,
	const gchar            *verb
){
	guint i;
	guint n;

	g_return_val_if_fail(LAUNCH_IS_FRONTEND_REGISTRY(self), NULL);

	if (verb == NULL || *verb == '\0' || *verb == '-')
		return NULL;
	n = g_list_model_get_n_items(G_LIST_MODEL(self->frontends));
	for (i = 0; i < n; i++)
	{
		g_autoptr(LaunchFrontend) frontend = NULL;

		frontend = g_list_model_get_item(G_LIST_MODEL(self->frontends), i);
		if (launch_frontend_handles_verb(frontend, verb))
			return frontend;
	}
	return NULL;
}

/**
 * launch_frontend_registry_register:
 * @self: a #LaunchFrontendRegistry
 * @frontend: the frontend to add
 * @error: return location for a #GError
 *
 * Adds @frontend.  A name (or alias) already claimed by another frontend
 * is a %LAUNCH_ERROR_CONFLICT, so `--frontend X` is never ambiguous.
 *
 * Returns: %TRUE on success
 */
gboolean
launch_frontend_registry_register(
	LaunchFrontendRegistry  *self,
	LaunchFrontend          *frontend,
	GError                 **error
){
	const gchar * const *aliases;
	const gchar *name;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_FRONTEND_REGISTRY(self), FALSE);
	g_return_val_if_fail(LAUNCH_IS_FRONTEND(frontend), FALSE);
	g_return_val_if_fail(error == NULL || *error == NULL, FALSE);

	/* refuse any name that already resolves to a registered frontend */
	name = launch_frontend_get_name(frontend);
	if (name == NULL || launch_frontend_registry_lookup(self, name) != NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFLICT,
		            "frontend name '%s' is already registered", name != NULL ? name : "(null)");
		return FALSE;
	}
	aliases = launch_frontend_get_aliases(frontend);
	for (i = 0; aliases[i] != NULL; i++)
	{
		if (launch_frontend_registry_lookup(self, aliases[i]) != NULL)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFLICT,
			            "frontend alias '%s' of '%s' is already registered", aliases[i], name);
			return FALSE;
		}
	}

	g_list_store_append(self->frontends, frontend);
	return TRUE;
}

/**
 * launch_frontend_registry_list:
 * @self: a #LaunchFrontendRegistry
 *
 * Returns: (transfer none): a #GListModel of #LaunchFrontend in
 *   registration order
 */
GListModel *
launch_frontend_registry_list(
	LaunchFrontendRegistry *self
){
	g_return_val_if_fail(LAUNCH_IS_FRONTEND_REGISTRY(self), NULL);
	return G_LIST_MODEL(self->frontends);
}

/**
 * launch_frontend_registry_select:
 * @self: a #LaunchFrontendRegistry
 * @explicit_name: (nullable): the name given with `--frontend`
 * @configured_name: (nullable): the configured `ui.frontend`
 * @notice: (out) (optional) (nullable) (transfer full): set to a
 *   human-readable note when the choice fell back to another frontend
 * @error: return location for a #GError
 *
 * Applies the selection rule described on #LaunchFrontendRegistry.
 *
 * Returns: (transfer none) (nullable): the frontend to run, or %NULL with
 *   @error set
 */
LaunchFrontend *
launch_frontend_registry_select(
	LaunchFrontendRegistry  *self,
	const gchar             *explicit_name,
	const gchar             *configured_name,
	gchar                  **notice,
	GError                 **error
){
	g_autoptr(GError) unavailable = NULL;
	LaunchFrontend *chosen;
	const gchar *wanted;
	guint i;
	guint n;

	g_return_val_if_fail(LAUNCH_IS_FRONTEND_REGISTRY(self), NULL);
	g_return_val_if_fail(error == NULL || *error == NULL, NULL);

	if (notice != NULL)
		*notice = NULL;

	/* 1. an explicit name is a promise: no silent fallback */
	if (explicit_name != NULL && *explicit_name != '\0')
	{
		chosen = launch_frontend_registry_lookup(self, explicit_name);
		if (chosen == NULL)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND,
			            "unknown frontend '%s' (see --list-frontends)", explicit_name);
			return NULL;
		}
		if (!launch_frontend_is_available(chosen, error))
			return NULL;
		return chosen;
	}

	/* 2. environment, then configuration, then the built-in default */
	wanted = g_getenv("LAUNCH_FRONTEND");
	if (wanted == NULL || *wanted == '\0')
		wanted = configured_name;
	if (wanted == NULL || *wanted == '\0')
		wanted = LAUNCH_FRONTEND_DEFAULT;

	chosen = launch_frontend_registry_lookup(self, wanted);
	if (chosen != NULL && launch_frontend_is_available(chosen, &unavailable))
		return chosen;

	/* 3. fall back to the first available, non-explicit-only frontend */
	n = g_list_model_get_n_items(G_LIST_MODEL(self->frontends));
	for (i = 0; i < n; i++)
	{
		g_autoptr(LaunchFrontend) candidate = NULL;

		candidate = g_list_model_get_item(G_LIST_MODEL(self->frontends), i);
		if (candidate == chosen || launch_frontend_get_explicit_only(candidate))
			continue;
		if (!launch_frontend_is_available(candidate, NULL))
			continue;
		if (notice != NULL)
			*notice = g_strdup_printf("frontend '%s' is not available here (%s); using '%s'", wanted,
			                          unavailable != NULL ? unavailable->message : "not built in",
			                          launch_frontend_get_name(candidate));
		return candidate;
	}

	g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_SUPPORTED, "no usable frontend: '%s' %s", wanted,
	            unavailable != NULL ? unavailable->message : "is not built in");
	return NULL;
}
