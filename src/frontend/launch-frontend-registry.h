/* launch-frontend-registry.h - the set of frontends and how one is chosen
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_FRONTEND_REGISTRY_H
#define LAUNCH_FRONTEND_REGISTRY_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <gio/gio.h>
#include "core/launch-types.h"

G_BEGIN_DECLS

#define LAUNCH_TYPE_FRONTEND_REGISTRY (launch_frontend_registry_get_type ())
G_DECLARE_FINAL_TYPE(LaunchFrontendRegistry, launch_frontend_registry, LAUNCH, FRONTEND_REGISTRY, GObject)

/**
 * LAUNCH_FRONTEND_DEFAULT:
 *
 * The frontend used when nothing names one: the GTK client.
 */
#define LAUNCH_FRONTEND_DEFAULT "gtk"

LaunchFrontendRegistry *
launch_frontend_registry_new(
	void
);

gboolean
launch_frontend_registry_register(
	LaunchFrontendRegistry  *self,
	LaunchFrontend          *frontend,
	GError                 **error
);

LaunchFrontend *
launch_frontend_registry_lookup(
	LaunchFrontendRegistry *self,
	const gchar            *name
);

LaunchFrontend *
launch_frontend_registry_lookup_verb(
	LaunchFrontendRegistry *self,
	const gchar            *verb
);

GListModel *
launch_frontend_registry_list(
	LaunchFrontendRegistry *self
);

LaunchFrontend *
launch_frontend_registry_select(
	LaunchFrontendRegistry  *self,
	const gchar             *explicit_name,
	const gchar             *configured_name,
	gchar                  **notice,
	GError                 **error
);

G_END_DECLS

#endif /* LAUNCH_FRONTEND_REGISTRY_H */
