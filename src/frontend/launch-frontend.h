/* launch-frontend.h - abstract frontend (gtk, cli, daemon, ...)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_FRONTEND_H
#define LAUNCH_FRONTEND_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <glib-object.h>
#include "core/launch-types.h"

G_BEGIN_DECLS

#define LAUNCH_TYPE_FRONTEND (launch_frontend_get_type ())
G_DECLARE_DERIVABLE_TYPE(LaunchFrontend, launch_frontend, LAUNCH, FRONTEND, GObject)

/**
 * LaunchFrontendClass:
 * @parent_class: the parent class
 * @get_name: returns the canonical name ("gtk", "cli", "daemon"); required
 * @get_aliases: returns extra names accepted by `--frontend` ("gtk4");
 *   optional, defaults to none
 * @get_description: one-line description for `--list-frontends`;
 *   optional, defaults to an empty string
 * @is_available: whether the frontend can run here (a display for GTK);
 *   optional, defaults to %TRUE
 * @run: runs the frontend until it quits and returns the exit status;
 *   required
 * @get_explicit_only: whether the frontend runs only when it is named and
 *   is never the fallback for a default that cannot run; optional,
 *   defaults to %FALSE
 * @handles_verb: whether a bare first argument (`librelaunch list`)
 *   selects this frontend; optional, defaults to %FALSE
 *
 * A frontend is presentation only: every decision (what to list, what a
 * launch does) comes from #LaunchApp and the services it owns, so a new
 * frontend is a renderer, not a second launcher.
 */
struct _LaunchFrontendClass
{
	GObjectClass parent_class;

	const gchar *         (*get_name)(LaunchFrontend *self);
	const gchar * const * (*get_aliases)(LaunchFrontend *self);
	const gchar *         (*get_description)(LaunchFrontend *self);
	gboolean              (*is_available)(LaunchFrontend *self, GError **error);
	gint                  (*run)(LaunchFrontend *self, LaunchApp *app, gint argc, gchar **argv);
	gboolean              (*get_explicit_only)(LaunchFrontend *self);
	gboolean              (*handles_verb)(LaunchFrontend *self, const gchar *verb);

	/*< private >*/
	gpointer padding[8];
};

const gchar *
launch_frontend_get_name(
	LaunchFrontend *self
);

const gchar * const *
launch_frontend_get_aliases(
	LaunchFrontend *self
);

const gchar *
launch_frontend_get_description(
	LaunchFrontend *self
);

gboolean
launch_frontend_matches(
	LaunchFrontend *self,
	const gchar    *name
);

gboolean
launch_frontend_is_available(
	LaunchFrontend  *self,
	GError         **error
);

gboolean
launch_frontend_get_explicit_only(
	LaunchFrontend *self
);

gboolean
launch_frontend_handles_verb(
	LaunchFrontend *self,
	const gchar    *verb
);

gint
launch_frontend_run(
	LaunchFrontend *self,
	LaunchApp      *app,
	gint            argc,
	gchar         **argv
);

G_END_DECLS

#endif /* LAUNCH_FRONTEND_H */
