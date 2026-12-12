/* launch-control-provider.c - modules that add control methods
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "librelaunch.h"

G_DEFINE_INTERFACE(LaunchControlProvider, launch_control_provider, G_TYPE_OBJECT)

static void
launch_control_provider_default_init(
	LaunchControlProviderInterface *iface
){
	(void)iface;
}

/**
 * launch_control_provider_register_methods:
 * @self: a #LaunchControlProvider
 * @server: the server to add methods to
 *
 * Asks @self to register its methods.  An implementation without the
 * vfunc adds nothing.
 */
void
launch_control_provider_register_methods(
	LaunchControlProvider *self,
	LaunchControlServer   *server
){
	LaunchControlProviderInterface *iface;

	g_return_if_fail(LAUNCH_IS_CONTROL_PROVIDER(self));
	g_return_if_fail(LAUNCH_IS_CONTROL_SERVER(server));
	iface = LAUNCH_CONTROL_PROVIDER_GET_IFACE(self);
	if (iface->register_methods != NULL)
		iface->register_methods(self, server);
}
