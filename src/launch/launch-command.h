/* launch-command.h - a command ready to run: argv, environment, directory
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_COMMAND_H
#define LAUNCH_COMMAND_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <glib-object.h>

G_BEGIN_DECLS

/**
 * LaunchCommand:
 *
 * An argument vector plus environment changes and a working directory.
 * Providers produce one; the launch pipeline transforms it (profile
 * arguments, wrappers, sandbox, runner, plugins) and the runner executes
 * it.  A command is never run through a shell: each argument stays one
 * argument.  Reference-counted boxed type.
 */
typedef struct _LaunchCommand LaunchCommand;

#define LAUNCH_TYPE_COMMAND (launch_command_get_type ())
GType
launch_command_get_type(
	void
) G_GNUC_CONST;

LaunchCommand *
launch_command_new(
	const gchar * const *argv
);

LaunchCommand *
launch_command_new_from_string(
	const gchar  *command_line,
	GError      **error
);

LaunchCommand *
launch_command_ref(
	LaunchCommand *self
);

void
launch_command_unref(
	LaunchCommand *self
);

LaunchCommand *
launch_command_copy(
	LaunchCommand *self
);

gchar **
launch_command_get_argv(
	LaunchCommand *self
);

const gchar *
launch_command_get_program(
	LaunchCommand *self
);

guint
launch_command_get_n_args(
	LaunchCommand *self
);

void
launch_command_append(
	LaunchCommand *self,
	const gchar   *arg
);

gboolean
launch_command_replace_arg(
	LaunchCommand       *self,
	const gchar         *arg,
	const gchar * const *replacement
);

void
launch_command_append_strv(
	LaunchCommand       *self,
	const gchar * const *args
);

void
launch_command_prepend_strv(
	LaunchCommand       *self,
	const gchar * const *prefix
);

void
launch_command_set_env(
	LaunchCommand *self,
	const gchar   *name,
	const gchar   *value
);

void
launch_command_unset_env(
	LaunchCommand *self,
	const gchar   *name
);

const gchar *
launch_command_get_env(
	LaunchCommand *self,
	const gchar   *name
);

gchar **
launch_command_list_env(
	LaunchCommand *self
);

gchar **
launch_command_build_envp(
	LaunchCommand       *self,
	const gchar * const *base
);

const gchar *
launch_command_get_cwd(
	LaunchCommand *self
);

void
launch_command_set_cwd(
	LaunchCommand *self,
	const gchar   *cwd
);

gchar *
launch_command_to_string(
	LaunchCommand *self
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchCommand, launch_command_unref)

G_END_DECLS

#endif /* LAUNCH_COMMAND_H */
