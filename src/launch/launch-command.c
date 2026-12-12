/* launch-command.c - a command ready to run: argv, environment, directory
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include <string.h>
#include "librelaunch.h"

struct _LaunchCommand
{
	gatomicrefcount  ref;
	GPtrArray       *argv;      /* owned strings, no NULL terminator */
	GPtrArray       *env_names; /* owned, insertion order */
	GHashTable      *env;       /* name -> value (NULL value = unset) */
	gchar           *cwd;       /* (nullable) */
};

G_DEFINE_BOXED_TYPE(LaunchCommand, launch_command, launch_command_ref, launch_command_unref)

/**
 * launch_command_new:
 * @argv: (array zero-terminated=1): the program and its arguments; at
 *   least the program
 *
 * Returns: (transfer full): a new command
 */
LaunchCommand *
launch_command_new(
	const gchar * const *argv
){
	LaunchCommand *self;

	g_return_val_if_fail(argv != NULL && argv[0] != NULL, NULL);

	self = g_new0(LaunchCommand, 1);
	g_atomic_ref_count_init(&self->ref);
	self->argv = g_ptr_array_new_with_free_func(g_free);
	self->env_names = g_ptr_array_new_with_free_func(g_free);
	self->env = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, g_free);
	launch_command_append_strv(self, argv);
	return self;
}

/**
 * launch_command_new_from_string:
 * @command_line: a command line, split with shell quoting rules (no
 *   shell runs it: no variables, globs, pipes or redirections)
 * @error: return location for a #GError
 *
 * Returns: (transfer full) (nullable): the command, or %NULL when
 *   @command_line is empty or does not parse (%LAUNCH_ERROR_INVALID)
 */
LaunchCommand *
launch_command_new_from_string(
	const gchar  *command_line,
	GError      **error
){
	g_auto(GStrv) argv = NULL;
	g_autoptr(GError) local = NULL;

	if (command_line == NULL || !g_shell_parse_argv(command_line, NULL, &argv, &local))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "command \"%s\" does not parse: %s",
		            command_line != NULL ? command_line : "", local != NULL ? local->message : "empty");
		return NULL;
	}
	return launch_command_new((const gchar * const *)argv);
}

/**
 * launch_command_ref:
 * @self: a #LaunchCommand
 *
 * Returns: (transfer full): @self
 */
LaunchCommand *
launch_command_ref(
	LaunchCommand *self
){
	g_return_val_if_fail(self != NULL, NULL);
	g_atomic_ref_count_inc(&self->ref);
	return self;
}

/**
 * launch_command_unref:
 * @self: (nullable): a #LaunchCommand
 */
void
launch_command_unref(
	LaunchCommand *self
){
	if (self == NULL || !g_atomic_ref_count_dec(&self->ref))
		return;
	g_ptr_array_unref(self->argv);
	g_hash_table_unref(self->env);
	g_ptr_array_unref(self->env_names);
	g_free(self->cwd);
	g_free(self);
}

/**
 * launch_command_copy:
 * @self: a #LaunchCommand
 *
 * Returns: (transfer full): an independent copy, for a transformation
 *   that must not affect other holders
 */
LaunchCommand *
launch_command_copy(
	LaunchCommand *self
){
	LaunchCommand *copy;
	g_auto(GStrv) argv = NULL;
	guint i;

	g_return_val_if_fail(self != NULL, NULL);

	argv = launch_command_get_argv(self);
	copy = launch_command_new((const gchar * const *)argv);
	for (i = 0; i < self->env_names->len; i++)
	{
		const gchar *name = g_ptr_array_index(self->env_names, i);
		const gchar *value = g_hash_table_lookup(self->env, name);

		if (value != NULL)
			launch_command_set_env(copy, name, value);
		else
			launch_command_unset_env(copy, name);
	}
	launch_command_set_cwd(copy, self->cwd);
	return copy;
}

/**
 * launch_command_get_argv:
 * @self: a #LaunchCommand
 *
 * Returns: (transfer full) (array zero-terminated=1): the argument vector
 */
gchar **
launch_command_get_argv(
	LaunchCommand *self
){
	gchar **argv;
	guint i;

	g_return_val_if_fail(self != NULL, NULL);

	argv = g_new0(gchar *, self->argv->len + 1);
	for (i = 0; i < self->argv->len; i++)
		argv[i] = g_strdup(g_ptr_array_index(self->argv, i));
	return argv;
}

/**
 * launch_command_get_program:
 * @self: a #LaunchCommand
 *
 * Returns: (transfer none): the first argument, the program run
 */
const gchar *
launch_command_get_program(
	LaunchCommand *self
){
	g_return_val_if_fail(self != NULL, NULL);
	return g_ptr_array_index(self->argv, 0);
}

/**
 * launch_command_get_n_args:
 * @self: a #LaunchCommand
 *
 * Returns: the number of arguments, the program included
 */
guint
launch_command_get_n_args(
	LaunchCommand *self
){
	g_return_val_if_fail(self != NULL, 0);
	return self->argv->len;
}

/**
 * launch_command_append:
 * @self: a #LaunchCommand
 * @arg: one argument
 */
void
launch_command_append(
	LaunchCommand *self,
	const gchar   *arg
){
	g_return_if_fail(self != NULL);
	g_return_if_fail(arg != NULL);
	g_ptr_array_add(self->argv, g_strdup(arg));
}

/**
 * launch_command_replace_arg:
 * @self: a #LaunchCommand
 * @arg: the argument to replace (its first occurrence)
 * @replacement: (array zero-terminated=1): what goes in its place (none
 *   removes it)
 *
 * Replaces one argument with several, keeping what comes before and
 * after it (wrappers, options): a launch hook turning a placeholder into
 * real arguments.
 *
 * Returns: %TRUE when @arg was found
 */
gboolean
launch_command_replace_arg(
	LaunchCommand       *self,
	const gchar         *arg,
	const gchar * const *replacement
){
	guint i;
	guint r;

	g_return_val_if_fail(self != NULL, FALSE);
	g_return_val_if_fail(arg != NULL, FALSE);

	for (i = 0; i < self->argv->len; i++)
	{
		if (g_strcmp0(g_ptr_array_index(self->argv, i), arg) != 0)
			continue;
		g_ptr_array_remove_index(self->argv, i);
		for (r = 0; replacement != NULL && replacement[r] != NULL; r++)
			g_ptr_array_insert(self->argv, (gint)(i + r), g_strdup(replacement[r]));
		return TRUE;
	}
	return FALSE;
}

/**
 * launch_command_append_strv:
 * @self: a #LaunchCommand
 * @args: (array zero-terminated=1) (nullable): arguments to append
 */
void
launch_command_append_strv(
	LaunchCommand       *self,
	const gchar * const *args
){
	guint i;

	g_return_if_fail(self != NULL);
	for (i = 0; args != NULL && args[i] != NULL; i++)
		g_ptr_array_add(self->argv, g_strdup(args[i]));
}

/**
 * launch_command_prepend_strv:
 * @self: a #LaunchCommand
 * @prefix: (array zero-terminated=1) (nullable): a wrapper's arguments,
 *   put in front of the program (`gamemoderun`, `bwrap ... --`)
 */
void
launch_command_prepend_strv(
	LaunchCommand       *self,
	const gchar * const *prefix
){
	guint n;
	guint i;

	g_return_if_fail(self != NULL);
	if (prefix == NULL)
		return;
	n = g_strv_length((gchar **)prefix);
	for (i = n; i > 0; i--)
		g_ptr_array_insert(self->argv, 0, g_strdup(prefix[i - 1]));
}

/* remembers @name's first appearance so the environment keeps an order */
static void
note_env_name(
	LaunchCommand *self,
	const gchar   *name
){
	guint i;

	for (i = 0; i < self->env_names->len; i++)
	{
		if (strcmp(g_ptr_array_index(self->env_names, i), name) == 0)
			return;
	}
	g_ptr_array_add(self->env_names, g_strdup(name));
}

/**
 * launch_command_set_env:
 * @self: a #LaunchCommand
 * @name: a variable name (no '=')
 * @value: its value
 */
void
launch_command_set_env(
	LaunchCommand *self,
	const gchar   *name,
	const gchar   *value
){
	g_return_if_fail(self != NULL);
	g_return_if_fail(name != NULL && *name != '\0' && strchr(name, '=') == NULL);
	g_return_if_fail(value != NULL);

	note_env_name(self, name);
	g_hash_table_insert(self->env, (gpointer)g_intern_string(name), g_strdup(value));
}

/**
 * launch_command_unset_env:
 * @self: a #LaunchCommand
 * @name: a variable to remove from the inherited environment
 */
void
launch_command_unset_env(
	LaunchCommand *self,
	const gchar   *name
){
	g_return_if_fail(self != NULL);
	g_return_if_fail(name != NULL && *name != '\0');

	note_env_name(self, name);
	g_hash_table_insert(self->env, (gpointer)g_intern_string(name), NULL);
}

/**
 * launch_command_get_env:
 * @self: a #LaunchCommand
 * @name: a variable name
 *
 * Returns: (transfer none) (nullable): the value the command sets, or
 *   %NULL when it does not set (or unsets) @name
 */
const gchar *
launch_command_get_env(
	LaunchCommand *self,
	const gchar   *name
){
	g_return_val_if_fail(self != NULL, NULL);
	if (name == NULL)
		return NULL;
	return g_hash_table_lookup(self->env, g_intern_string(name));
}

/**
 * launch_command_list_env:
 * @self: a #LaunchCommand
 *
 * Returns: (transfer full) (array zero-terminated=1): the changes as
 *   `NAME=VALUE`, or `NAME` alone for an unset, in the order first set
 */
gchar **
launch_command_list_env(
	LaunchCommand *self
){
	gchar **out;
	guint i;

	g_return_val_if_fail(self != NULL, NULL);

	out = g_new0(gchar *, self->env_names->len + 1);
	for (i = 0; i < self->env_names->len; i++)
	{
		const gchar *name = g_ptr_array_index(self->env_names, i);
		const gchar *value = g_hash_table_lookup(self->env, g_intern_string(name));

		out[i] = value != NULL ? g_strdup_printf("%s=%s", name, value) : g_strdup(name);
	}
	return out;
}

/**
 * launch_command_build_envp:
 * @self: a #LaunchCommand
 * @base: (array zero-terminated=1) (nullable): the environment to start
 *   from; %NULL for this process's
 *
 * Returns: (transfer full) (array zero-terminated=1): @base with the
 *   command's changes applied, for spawning
 */
gchar **
launch_command_build_envp(
	LaunchCommand       *self,
	const gchar * const *base
){
	g_auto(GStrv) own = NULL;
	gchar **envp;
	guint i;

	g_return_val_if_fail(self != NULL, NULL);

	if (base == NULL)
	{
		own = g_get_environ();
		base = (const gchar * const *)own;
	}
	envp = g_strdupv((gchar **)base);
	for (i = 0; i < self->env_names->len; i++)
	{
		const gchar *name = g_ptr_array_index(self->env_names, i);
		const gchar *value = g_hash_table_lookup(self->env, g_intern_string(name));

		envp = value != NULL ? g_environ_setenv(envp, name, value, TRUE) : g_environ_unsetenv(envp, name);
	}
	return envp;
}

/**
 * launch_command_get_cwd:
 * @self: a #LaunchCommand
 *
 * Returns: (transfer none) (nullable): the working directory, %NULL to
 *   inherit
 */
const gchar *
launch_command_get_cwd(
	LaunchCommand *self
){
	g_return_val_if_fail(self != NULL, NULL);
	return self->cwd;
}

/**
 * launch_command_set_cwd:
 * @self: a #LaunchCommand
 * @cwd: (nullable): the working directory; %NULL or empty to inherit
 */
void
launch_command_set_cwd(
	LaunchCommand *self,
	const gchar   *cwd
){
	g_return_if_fail(self != NULL);
	g_free(self->cwd);
	self->cwd = cwd != NULL && *cwd != '\0' ? g_strdup(cwd) : NULL;
}

/* appends @word, shell-quoted only when it needs quoting */
static void
append_word(
	GString     *out,
	const gchar *word
){
	gboolean plain;
	const gchar *p;

	plain = *word != '\0';
	for (p = word; *p != '\0' && plain; p++)
		plain = g_ascii_isalnum(*p) || strchr("-_./:=+,@%", *p) != NULL;
	if (plain)
		g_string_append(out, word);
	else
	{
		g_autofree gchar *quoted = g_shell_quote(word);

		g_string_append(out, quoted);
	}
}

/**
 * launch_command_to_string:
 * @self: a #LaunchCommand
 *
 * Renders the command as one shell-quoted line, environment first, for
 * display, logs and `librelaunch show --command` (`DXVK_HUD=fps
 * gamemoderun /games/x 'with space'`).  Pasting it into a shell runs the
 * same thing.
 *
 * Returns: (transfer full): the line
 */
gchar *
launch_command_to_string(
	LaunchCommand *self
){
	GString *out;
	guint i;

	g_return_val_if_fail(self != NULL, NULL);

	out = g_string_new(NULL);
	if (self->cwd != NULL)
	{
		g_string_append(out, "cd ");
		append_word(out, self->cwd);
		g_string_append(out, " && ");
	}
	/* an unset needs env(1): plain NAME=VALUE prefixes cannot express it */
	for (i = 0; i < self->env_names->len; i++)
	{
		if (g_hash_table_lookup(self->env, g_intern_string(g_ptr_array_index(self->env_names, i))) == NULL)
		{
			g_string_append(out, "env ");
			break;
		}
	}
	for (i = 0; i < self->env_names->len; i++)
	{
		const gchar *name = g_ptr_array_index(self->env_names, i);
		const gchar *value = g_hash_table_lookup(self->env, g_intern_string(name));

		if (value != NULL)
		{
			g_string_append_printf(out, "%s=", name);
			append_word(out, value);
			g_string_append_c(out, ' ');
		}
		else
			g_string_append_printf(out, "-u %s ", name);
	}
	for (i = 0; i < self->argv->len; i++)
	{
		if (i > 0)
			g_string_append_c(out, ' ');
		append_word(out, g_ptr_array_index(self->argv, i));
	}
	return g_string_free(out, FALSE);
}
