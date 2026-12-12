/* launch-provider.h - abstract base of the binary providers
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_PROVIDER_H
#define LAUNCH_PROVIDER_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <gio/gio.h>
#include "core/launch-types.h"
#include "model/launch-item.h"
#include "model/launch-profile.h"
#include "launch/launch-command.h"

G_BEGIN_DECLS

/**
 * LaunchProviderCapabilities:
 * @LAUNCH_PROVIDER_CAN_LAUNCH: builds commands for its items
 * @LAUNCH_PROVIDER_CAN_IMPORT: finds items itself (#LaunchImporter)
 * @LAUNCH_PROVIDER_CAN_BUILD: builds items from source before launching
 * @LAUNCH_PROVIDER_TRACKS_EXTERNAL: its items are started by another
 *   client (Steam, Lutris), so sessions are followed by process matching
 *
 * What a provider can do.  Append-only.
 */
typedef enum /*< flags >*/
{
	LAUNCH_PROVIDER_CAN_LAUNCH      = 1 << 0,
	LAUNCH_PROVIDER_CAN_IMPORT      = 1 << 1,
	LAUNCH_PROVIDER_CAN_BUILD       = 1 << 2,
	LAUNCH_PROVIDER_TRACKS_EXTERNAL = 1 << 3
} LaunchProviderCapabilities;

#define LAUNCH_TYPE_PROVIDER_CAPABILITIES (launch_provider_capabilities_get_type ())
GType
launch_provider_capabilities_get_type(
	void
) G_GNUC_CONST;

#define LAUNCH_TYPE_PROVIDER (launch_provider_get_type ())
G_DECLARE_DERIVABLE_TYPE(LaunchProvider, launch_provider, LAUNCH, PROVIDER, GObject)

/**
 * LaunchProviderClass:
 * @parent_class: the parent class
 * @get_id: the stable id stored with items ("path", "steam"); required
 * @get_name: a display name ("Steam"); optional, defaults to the id
 * @get_capabilities: what the provider can do; optional, defaults to
 *   %LAUNCH_PROVIDER_CAN_LAUNCH
 * @is_available: whether it can work here (Steam installed, flatpak
 *   present); optional, defaults to %TRUE
 * @build_command: the base command for @item (before the profile's
 *   overrides and wrappers are applied); required for providers that can
 *   launch
 * @resolve_icon: an icon name or image path for @item when it has none;
 *   optional, defaults to %NULL
 * @get_external_match: for providers whose launcher hands the program to
 *   another process (Steam, Lutris): text found in the command line of
 *   the program's processes, so the session follows them instead of the
 *   launcher; optional, defaults to %NULL (follow the launched process)
 *
 * A provider knows one way programs are installed and started: a desktop
 * entry, a flatpak, an AppImage, a Steam game.  Providers that also find
 * their items implement #LaunchImporter.  Configuration reaches a
 * provider through the #LaunchConfig it is constructed with.
 */
struct _LaunchProviderClass
{
	GObjectClass parent_class;

	const gchar *              (*get_id)(LaunchProvider *self);
	const gchar *              (*get_name)(LaunchProvider *self);
	LaunchProviderCapabilities (*get_capabilities)(LaunchProvider *self);
	gboolean                   (*is_available)(LaunchProvider *self, GError **error);
	LaunchCommand *            (*build_command)(LaunchProvider *self, LaunchItem *item, LaunchProfile *profile,
	                                            GError **error);
	gchar *                    (*resolve_icon)(LaunchProvider *self, LaunchItem *item);
	gchar *                    (*get_external_match)(LaunchProvider *self, LaunchItem *item);

	/*< private >*/
	gpointer padding[9];
};

const gchar *
launch_provider_get_id(
	LaunchProvider *self
);

const gchar *
launch_provider_get_name(
	LaunchProvider *self
);

LaunchProviderCapabilities
launch_provider_get_capabilities(
	LaunchProvider *self
);

gboolean
launch_provider_is_available(
	LaunchProvider  *self,
	GError         **error
);

LaunchCommand *
launch_provider_build_command(
	LaunchProvider  *self,
	LaunchItem      *item,
	LaunchProfile   *profile,
	GError         **error
);

gchar *
launch_provider_resolve_icon(
	LaunchProvider *self,
	LaunchItem     *item
);

gchar *
launch_provider_get_external_match(
	LaunchProvider *self,
	LaunchItem     *item
);

LaunchConfig *
launch_provider_get_config(
	LaunchProvider *self
);

G_END_DECLS

#endif /* LAUNCH_PROVIDER_H */
