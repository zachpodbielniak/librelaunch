/* launch-control-provider.h - modules that add control methods
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_CONTROL_PROVIDER_H
#define LAUNCH_CONTROL_PROVIDER_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include "control/launch-control-server.h"

G_BEGIN_DECLS

#define LAUNCH_TYPE_CONTROL_PROVIDER (launch_control_provider_get_type ())
G_DECLARE_INTERFACE(LaunchControlProvider, launch_control_provider, LAUNCH, CONTROL_PROVIDER, GObject)

/**
 * LaunchControlProviderInterface:
 * @parent_iface: the parent interface
 * @register_methods: add methods to @server (and remember to remove them
 *   when the provider goes away)
 *
 * Implemented by frontends and native plugins that add control methods.
 */
struct _LaunchControlProviderInterface
{
	GTypeInterface parent_iface;

	void (*register_methods)(LaunchControlProvider *self,
	                         LaunchControlServer   *server);

	/*< private >*/
	gpointer padding[4];
};

void
launch_control_provider_register_methods(
	LaunchControlProvider *self,
	LaunchControlServer   *server
);

G_END_DECLS

#endif /* LAUNCH_CONTROL_PROVIDER_H */
