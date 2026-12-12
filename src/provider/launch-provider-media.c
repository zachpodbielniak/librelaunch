/* launch-provider-media.c - the provider of a media-server backend's items
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * One class for every backend: #LaunchMediaManager makes one instance per
 * backend it knows (built in or added by a plugin), whose id is the
 * backend's ("jellyfin", "plex").  Items reach the library through the
 * manager's sync, not through #LaunchImporter: a sync knows its servers,
 * their tokens and what to prune, which a generic scan does not.  Building
 * a command asks the manager, which reads the server and starts the
 * player bridge when the session starts.
 */

#include "media/launch-media-private.h"

struct _LaunchMediaProvider
{
	LaunchProvider      parent_instance;

	LaunchMediaManager *manager; /* weak: the manager owns the provider's registration */
	LaunchMediaBackend *backend;
};

G_DEFINE_FINAL_TYPE(LaunchMediaProvider, launch_media_provider, LAUNCH_TYPE_PROVIDER)

static const gchar *
media_get_id(
	LaunchProvider *provider
){
	return launch_media_backend_get_id(LAUNCH_MEDIA_PROVIDER(provider)->backend);
}

static const gchar *
media_get_name(
	LaunchProvider *provider
){
	return launch_media_backend_get_name(LAUNCH_MEDIA_PROVIDER(provider)->backend);
}

static LaunchProviderCapabilities
media_get_capabilities(
	LaunchProvider *provider
){
	(void)provider;
	return LAUNCH_PROVIDER_CAN_LAUNCH;
}

/* playable while media is on and the manager is still there */
static gboolean
media_is_available(
	LaunchProvider  *provider,
	GError         **error
){
	LaunchMediaProvider *self = LAUNCH_MEDIA_PROVIDER(provider);
	LaunchConfig *config = launch_provider_get_config(provider);

	if (self->manager == NULL || (config != NULL && !config->media.enabled))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_SUPPORTED, "media servers are turned off (media.enabled)");
		return FALSE;
	}
	return TRUE;
}

static LaunchCommand *
media_build_command(
	LaunchProvider  *provider,
	LaunchItem      *item,
	LaunchProfile   *profile,
	GError         **error
){
	LaunchMediaProvider *self = LAUNCH_MEDIA_PROVIDER(provider);

	if (!media_is_available(provider, error))
		return NULL;
	return launch_media_manager_build_command(self->manager, item, profile, error);
}

/* a symbolic icon by kind, for items without cover art */
static gchar *
media_resolve_icon(
	LaunchProvider *provider,
	LaunchItem     *item
){
	(void)provider;
	switch (launch_item_get_kind(item))
	{
	case LAUNCH_ITEM_KIND_ALBUM:
		return g_strdup("media-optical-cd-audio-symbolic");
	case LAUNCH_ITEM_KIND_SHOW:
		return g_strdup("video-display-symbolic");
	default:
		return g_strdup("video-x-generic-symbolic");
	}
}

static void
media_dispose(
	GObject *object
){
	LaunchMediaProvider *self = LAUNCH_MEDIA_PROVIDER(object);

	if (self->manager != NULL)
	{
		g_object_remove_weak_pointer(G_OBJECT(self->manager), (gpointer *)&self->manager);
		self->manager = NULL;
	}
	g_clear_object(&self->backend);
	G_OBJECT_CLASS(launch_media_provider_parent_class)->dispose(object);
}

static void
launch_media_provider_class_init(
	LaunchMediaProviderClass *klass
){
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	LaunchProviderClass *provider_class = LAUNCH_PROVIDER_CLASS(klass);

	object_class->dispose = media_dispose;
	provider_class->get_id = media_get_id;
	provider_class->get_name = media_get_name;
	provider_class->get_capabilities = media_get_capabilities;
	provider_class->is_available = media_is_available;
	provider_class->build_command = media_build_command;
	provider_class->resolve_icon = media_resolve_icon;
}

static void
launch_media_provider_init(
	LaunchMediaProvider *self
){
	(void)self;
}

/* the provider of @backend's items; holds @manager weakly */
LaunchProvider *
launch_media_provider_new(
	LaunchMediaManager *manager,
	LaunchMediaBackend *backend,
	LaunchConfig       *config
){
	LaunchMediaProvider *self;

	g_return_val_if_fail(LAUNCH_IS_MEDIA_BACKEND(backend), NULL);

	self = g_object_new(LAUNCH_TYPE_MEDIA_PROVIDER, "config", config, NULL);
	self->backend = g_object_ref(backend);
	self->manager = manager;
	if (manager != NULL)
		g_object_add_weak_pointer(G_OBJECT(manager), (gpointer *)&self->manager);
	return LAUNCH_PROVIDER(self);
}
