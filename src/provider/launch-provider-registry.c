/* launch-provider-registry.c - the providers known to a process
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "librelaunch.h"

/**
 * LaunchProviderRegistry:
 *
 * The providers of one process, keyed by id, in registration order.  The
 * built-ins are added with launch_provider_registry_add_builtins();
 * plugins add theirs the same way.  A provider id is stored with every
 * item, so ids are unique: a second registration is a conflict.
 */
struct _LaunchProviderRegistry
{
	GObject     parent_instance;

	GListStore *providers;  /* owned LaunchProvider */
};

G_DEFINE_FINAL_TYPE(LaunchProviderRegistry, launch_provider_registry, G_TYPE_OBJECT)

static void
launch_provider_registry_dispose(
	GObject *object
){
	g_clear_object(&LAUNCH_PROVIDER_REGISTRY(object)->providers);
	G_OBJECT_CLASS(launch_provider_registry_parent_class)->dispose(object);
}

static void
launch_provider_registry_class_init(
	LaunchProviderRegistryClass *klass
){
	G_OBJECT_CLASS(klass)->dispose = launch_provider_registry_dispose;
}

static void
launch_provider_registry_init(
	LaunchProviderRegistry *self
){
	self->providers = g_list_store_new(LAUNCH_TYPE_PROVIDER);
}

/**
 * launch_provider_registry_new:
 *
 * Returns: (transfer full): an empty registry
 */
LaunchProviderRegistry *
launch_provider_registry_new(
	void
){
	return g_object_new(LAUNCH_TYPE_PROVIDER_REGISTRY, NULL);
}

/**
 * launch_provider_registry_lookup:
 * @self: a #LaunchProviderRegistry
 * @id: (nullable): a provider id
 *
 * Returns: (transfer none) (nullable): the provider
 */
LaunchProvider *
launch_provider_registry_lookup(
	LaunchProviderRegistry *self,
	const gchar            *id
){
	guint i;
	guint n;

	g_return_val_if_fail(LAUNCH_IS_PROVIDER_REGISTRY(self), NULL);

	if (id == NULL)
		return NULL;
	n = g_list_model_get_n_items(G_LIST_MODEL(self->providers));
	for (i = 0; i < n; i++)
	{
		g_autoptr(LaunchProvider) provider = g_list_model_get_item(G_LIST_MODEL(self->providers), i);

		if (g_strcmp0(launch_provider_get_id(provider), id) == 0)
			return provider; /* the store keeps it alive */
	}
	return NULL;
}

/**
 * launch_provider_registry_register:
 * @self: a #LaunchProviderRegistry
 * @provider: the provider to add
 * @error: return location for a #GError
 *
 * Returns: %TRUE on success; %LAUNCH_ERROR_CONFLICT if the id is taken
 */
gboolean
launch_provider_registry_register(
	LaunchProviderRegistry  *self,
	LaunchProvider          *provider,
	GError                 **error
){
	const gchar *id;

	g_return_val_if_fail(LAUNCH_IS_PROVIDER_REGISTRY(self), FALSE);
	g_return_val_if_fail(LAUNCH_IS_PROVIDER(provider), FALSE);

	id = launch_provider_get_id(provider);
	if (id == NULL || *id == '\0' || launch_provider_registry_lookup(self, id) != NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFLICT, "provider id \"%s\" is already registered",
		            id != NULL ? id : "");
		return FALSE;
	}
	g_list_store_append(self->providers, provider);
	return TRUE;
}

/**
 * launch_provider_registry_list:
 * @self: a #LaunchProviderRegistry
 *
 * Returns: (transfer none): a #GListModel of #LaunchProvider
 */
GListModel *
launch_provider_registry_list(
	LaunchProviderRegistry *self
){
	g_return_val_if_fail(LAUNCH_IS_PROVIDER_REGISTRY(self), NULL);
	return G_LIST_MODEL(self->providers);
}

/**
 * launch_provider_registry_add_builtins:
 * @self: a #LaunchProviderRegistry
 * @config: (nullable): the configuration the providers read
 *
 * Registers every built-in provider, enabled or not in the configuration:
 * a disabled provider still launches the items it already has; it is only
 * skipped by scans.
 */
void
launch_provider_registry_add_builtins(
	LaunchProviderRegistry *self,
	LaunchConfig           *config
){
	LaunchProvider *builtins[13];
	guint i;

	g_return_if_fail(LAUNCH_IS_PROVIDER_REGISTRY(self));

	builtins[0] = launch_path_provider_new(config);
	builtins[1] = launch_system_provider_new(config);
	builtins[2] = launch_flatpak_provider_new(config);
	builtins[3] = launch_appimage_provider_new(config);
	builtins[4] = launch_steam_provider_new(config);
	builtins[5] = launch_lutris_provider_new(config);
	builtins[6] = launch_emulator_provider_new(config);
	builtins[7] = launch_wine_provider_new(config);
	builtins[8] = launch_source_provider_new(config);
	builtins[9] = launch_heroic_provider_new(config);
	builtins[10] = launch_itch_provider_new(config);
	builtins[11] = launch_bottles_provider_new(config);
	builtins[12] = launch_uri_provider_new(config);
	for (i = 0; i < G_N_ELEMENTS(builtins); i++)
	{
		launch_provider_registry_register(self, builtins[i], NULL);
		g_object_unref(builtins[i]);
	}
}
