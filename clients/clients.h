/* clients.h - constructors of the frontends built into `librelaunch`
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Private to the binary: each frontend lives under clients/<name>/ and is
 * compiled only when its switch in config.mk is on.  main.c registers
 * whichever exist with the application's frontend registry.
 */

#ifndef LAUNCH_CLIENTS_H
#define LAUNCH_CLIENTS_H

#include <librelaunch.h>

G_BEGIN_DECLS

LaunchFrontend *
launch_cli_frontend_new(
	void
);

LaunchFrontend *
launch_daemon_frontend_new(
	void
);

LaunchFrontend *
launch_tui_frontend_new(
	void
);

#ifdef LAUNCH_HAVE_GTK_FRONTEND
LaunchFrontend *
launch_gtk_frontend_new(
	void
);
#endif

G_END_DECLS

#endif /* LAUNCH_CLIENTS_H */
