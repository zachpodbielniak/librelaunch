/* launch-provider.c - abstract base of the binary providers
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "librelaunch.h"

G_DEFINE_FLAGS_TYPE(LaunchProviderCapabilities, launch_provider_capabilities,
	G_DEFINE_ENUM_VALUE(LAUNCH_PROVIDER_CAN_LAUNCH, "launch"),
	G_DEFINE_ENUM_VALUE(LAUNCH_PROVIDER_CAN_IMPORT, "import"),
	G_DEFINE_ENUM_VALUE(LAUNCH_PROVIDER_CAN_BUILD, "build"),
	G_DEFINE_ENUM_VALUE(LAUNCH_PROVIDER_TRACKS_EXTERNAL, "tracks-external"))

typedef struct
{
	LaunchConfig *config;
} LaunchProviderPrivate;

/**
 * LaunchProvider:
 *
 * Abstract base of every provider.  Built-in providers live in
 * launch-builtin-providers.h; plugins can subclass it too.
 */
G_DEFINE_ABSTRACT_TYPE_WITH_PRIVATE(LaunchProvider, launch_provider, G_TYPE_OBJECT)

enum
{
	PROP_0,
	PROP_CONFIG,
	N_PROPS
};

static GParamSpec *props[N_PROPS];

static void
launch_provider_dispose(
	GObject *object
){
	LaunchProviderPrivate *priv;

	priv = launch_provider_get_instance_private(LAUNCH_PROVIDER(object));
	g_clear_object(&priv->config);
	G_OBJECT_CLASS(launch_provider_parent_class)->dispose(object);
}

static void
launch_provider_get_property(
	GObject    *object,
	guint       prop_id,
	GValue     *value,
	GParamSpec *pspec
){
	LaunchProviderPrivate *priv;

	priv = launch_provider_get_instance_private(LAUNCH_PROVIDER(object));
	if (prop_id == PROP_CONFIG)
		g_value_set_object(value, priv->config);
	else
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
}

static void
launch_provider_set_property(
	GObject      *object,
	guint         prop_id,
	const GValue *value,
	GParamSpec   *pspec
){
	LaunchProviderPrivate *priv;

	priv = launch_provider_get_instance_private(LAUNCH_PROVIDER(object));
	if (prop_id == PROP_CONFIG)
	{
		g_clear_object(&priv->config);
		priv->config = g_value_dup_object(value);
	}
	else
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
}

static void
launch_provider_class_init(
	LaunchProviderClass *klass
){
	GObjectClass *object_class;

	object_class = G_OBJECT_CLASS(klass);
	object_class->dispose = launch_provider_dispose;
	object_class->get_property = launch_provider_get_property;
	object_class->set_property = launch_provider_set_property;

	/**
	 * LaunchProvider:config:
	 *
	 * The configuration the provider reads its options from; %NULL uses
	 * the built-in defaults.
	 */
	props[PROP_CONFIG] = g_param_spec_object("config", NULL, NULL, LAUNCH_TYPE_CONFIG,
	                                         G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);
	g_object_class_install_properties(object_class, N_PROPS, props);
}

static void
launch_provider_init(
	LaunchProvider *self
){
	(void)self;
}

/**
 * launch_provider_get_config:
 * @self: a #LaunchProvider
 *
 * Returns: (transfer none): the configuration (a defaults one is created
 *   on first use when none was given)
 */
LaunchConfig *
launch_provider_get_config(
	LaunchProvider *self
){
	LaunchProviderPrivate *priv;

	g_return_val_if_fail(LAUNCH_IS_PROVIDER(self), NULL);
	priv = launch_provider_get_instance_private(self);
	if (priv->config == NULL)
		priv->config = launch_config_new();
	return priv->config;
}

/**
 * launch_provider_get_id:
 * @self: a #LaunchProvider
 *
 * Returns: (transfer none): the provider's stable id
 */
const gchar *
launch_provider_get_id(
	LaunchProvider *self
){
	LaunchProviderClass *klass;

	g_return_val_if_fail(LAUNCH_IS_PROVIDER(self), NULL);
	klass = LAUNCH_PROVIDER_GET_CLASS(self);
	g_return_val_if_fail(klass->get_id != NULL, NULL);
	return klass->get_id(self);
}

/**
 * launch_provider_get_name:
 * @self: a #LaunchProvider
 *
 * Returns: (transfer none): a display name
 */
const gchar *
launch_provider_get_name(
	LaunchProvider *self
){
	LaunchProviderClass *klass;

	g_return_val_if_fail(LAUNCH_IS_PROVIDER(self), NULL);
	klass = LAUNCH_PROVIDER_GET_CLASS(self);
	if (klass->get_name == NULL)
		return launch_provider_get_id(self);
	return klass->get_name(self);
}

/**
 * launch_provider_get_capabilities:
 * @self: a #LaunchProvider
 *
 * Returns: what the provider can do
 */
LaunchProviderCapabilities
launch_provider_get_capabilities(
	LaunchProvider *self
){
	LaunchProviderClass *klass;
	LaunchProviderCapabilities caps;

	g_return_val_if_fail(LAUNCH_IS_PROVIDER(self), 0);
	klass = LAUNCH_PROVIDER_GET_CLASS(self);
	caps = klass->get_capabilities != NULL ? klass->get_capabilities(self) : LAUNCH_PROVIDER_CAN_LAUNCH;
	/* an importer is an importer whether or not the class says so */
	if (LAUNCH_IS_IMPORTER(self))
		caps |= LAUNCH_PROVIDER_CAN_IMPORT;
	return caps;
}

/**
 * launch_provider_is_available:
 * @self: a #LaunchProvider
 * @error: return location for a #GError
 *
 * Returns: %TRUE if the provider can work here; otherwise %FALSE with
 *   @error saying why
 */
gboolean
launch_provider_is_available(
	LaunchProvider  *self,
	GError         **error
){
	LaunchProviderClass *klass;

	g_return_val_if_fail(LAUNCH_IS_PROVIDER(self), FALSE);
	klass = LAUNCH_PROVIDER_GET_CLASS(self);
	if (klass->is_available == NULL)
		return TRUE;
	return klass->is_available(self, error);
}

/**
 * launch_provider_build_command:
 * @self: a #LaunchProvider
 * @item: an item of this provider
 * @profile: (nullable): the profile being launched
 * @error: return location for a #GError
 *
 * The provider's base command for @item.  The launch pipeline applies the
 * profile (command override, arguments, environment, wrappers) on top.
 *
 * Returns: (transfer full) (nullable): the command
 */
LaunchCommand *
launch_provider_build_command(
	LaunchProvider  *self,
	LaunchItem      *item,
	LaunchProfile   *profile,
	GError         **error
){
	LaunchProviderClass *klass;

	g_return_val_if_fail(LAUNCH_IS_PROVIDER(self), NULL);
	g_return_val_if_fail(LAUNCH_IS_ITEM(item), NULL);

	klass = LAUNCH_PROVIDER_GET_CLASS(self);
	if (klass->build_command == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_SUPPORTED, "provider %s cannot launch items",
		            launch_provider_get_id(self));
		return NULL;
	}
	return klass->build_command(self, item, profile, error);
}

/**
 * launch_provider_get_external_match:
 * @self: a #LaunchProvider
 * @item: an item of this provider
 *
 * Returns: (transfer full) (nullable): text the command line of @item's
 *   processes contains when the provider launches it indirectly, or %NULL
 */
gchar *
launch_provider_get_external_match(
	LaunchProvider *self,
	LaunchItem     *item
){
	LaunchProviderClass *klass;

	g_return_val_if_fail(LAUNCH_IS_PROVIDER(self), NULL);
	klass = LAUNCH_PROVIDER_GET_CLASS(self);
	if (klass->get_external_match == NULL)
		return NULL;
	return klass->get_external_match(self, item);
}

/**
 * launch_provider_resolve_icon:
 * @self: a #LaunchProvider
 * @item: an item of this provider
 *
 * Returns: (transfer full) (nullable): an icon name or image path
 */
gchar *
launch_provider_resolve_icon(
	LaunchProvider *self,
	LaunchItem     *item
){
	LaunchProviderClass *klass;

	g_return_val_if_fail(LAUNCH_IS_PROVIDER(self), NULL);
	klass = LAUNCH_PROVIDER_GET_CLASS(self);
	if (klass->resolve_icon == NULL)
		return NULL;
	return klass->resolve_icon(self, item);
}
