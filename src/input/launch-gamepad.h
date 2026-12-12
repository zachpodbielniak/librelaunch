/* launch-gamepad.h - game controllers as named buttons and commands
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_GAMEPAD_H
#define LAUNCH_GAMEPAD_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <glib-object.h>

G_BEGIN_DECLS

#define LAUNCH_TYPE_GAMEPAD (launch_gamepad_get_type ())
G_DECLARE_FINAL_TYPE(LaunchGamepad, launch_gamepad, LAUNCH, GAMEPAD, GObject)

LaunchGamepad *
launch_gamepad_new(void);

guint
launch_gamepad_start(
	LaunchGamepad  *self,
	GError        **error
);

void
launch_gamepad_stop(
	LaunchGamepad *self
);

gboolean
launch_gamepad_add_fd(
	LaunchGamepad *self,
	gint           fd,
	const gchar   *name
);

guint
launch_gamepad_get_n_devices(
	LaunchGamepad *self
);

void
launch_gamepad_set_bindings(
	LaunchGamepad        *self,
	const gchar * const  *bindings
);

const gchar *
launch_gamepad_get_command(
	LaunchGamepad *self,
	const gchar   *button
);

void
launch_gamepad_set_deadzone(
	LaunchGamepad *self,
	gint           percent
);

void
launch_gamepad_set_repeat(
	LaunchGamepad *self,
	guint          delay_ms,
	guint          interval_ms
);

const gchar * const *
launch_gamepad_list_buttons(void);

G_END_DECLS

#endif /* LAUNCH_GAMEPAD_H */
