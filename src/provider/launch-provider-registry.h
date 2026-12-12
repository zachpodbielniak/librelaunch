/* launch-provider-registry.h - the providers known to a process
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_PROVIDER_REGISTRY_H
#define LAUNCH_PROVIDER_REGISTRY_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <gio/gio.h>
#include "core/launch-types.h"
#include "provider/launch-provider.h"

G_BEGIN_DECLS

#define LAUNCH_TYPE_PROVIDER_REGISTRY (launch_provider_registry_get_type ())
G_DECLARE_FINAL_TYPE(LaunchProviderRegistry, launch_provider_registry, LAUNCH, PROVIDER_REGISTRY, GObject)

LaunchProviderRegistry *
launch_provider_registry_new(
	void
);

gboolean
launch_provider_registry_register(
	LaunchProviderRegistry  *self,
	LaunchProvider          *provider,
	GError                 **error
);

LaunchProvider *
launch_provider_registry_lookup(
	LaunchProviderRegistry *self,
	const gchar            *id
);

GListModel *
launch_provider_registry_list(
	LaunchProviderRegistry *self
);

void
launch_provider_registry_add_builtins(
	LaunchProviderRegistry *self,
	LaunchConfig           *config
);

G_END_DECLS

#endif /* LAUNCH_PROVIDER_REGISTRY_H */
