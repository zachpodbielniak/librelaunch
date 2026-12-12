/* launch-commands.h - named commands and the minibuffer
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_COMMANDS_H
#define LAUNCH_COMMANDS_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <gio/gio.h>
#include "core/launch-types.h"

G_BEGIN_DECLS

/**
 * LaunchCommandFunc:
 * @argument: (nullable): an argument ("" or %NULL when none was given)
 * @user_data: the data given at registration
 * @error: return location for a #GError
 *
 * A named command's implementation.
 *
 * Returns: %TRUE on success
 */
typedef gboolean (*LaunchCommandFunc)(const gchar  *argument,
                                      gpointer      user_data,
                                      GError      **error);

#define LAUNCH_TYPE_COMMANDS (launch_commands_get_type ())
G_DECLARE_FINAL_TYPE(LaunchCommands, launch_commands, LAUNCH, COMMANDS, GObject)

LaunchCommands *
launch_commands_new(
	void
);

void
launch_commands_register(
	LaunchCommands    *self,
	const gchar       *name,
	const gchar       *description,
	LaunchCommandFunc  func,
	gpointer           user_data,
	GDestroyNotify     destroy
);

gboolean
launch_commands_unregister(
	LaunchCommands *self,
	const gchar    *name
);

gboolean
launch_commands_has(
	LaunchCommands *self,
	const gchar    *name
);

gboolean
launch_commands_run(
	LaunchCommands  *self,
	const gchar     *name,
	const gchar     *argument,
	GError         **error
);

gchar **
launch_commands_list(
	LaunchCommands *self
);

const gchar *
launch_commands_get_description(
	LaunchCommands *self,
	const gchar    *name
);

/* -- the minibuffer ------------------------------------------------------- */

/**
 * LaunchCandidate:
 * @id: what accepting the candidate returns (an item id, a command name)
 * @label: what is shown and matched
 * @detail: (nullable): a dimmer second column (a key binding, a provider)
 *
 * One choice offered by the minibuffer.
 */
typedef struct
{
	gchar *id;
	gchar *label;
	gchar *detail;
} LaunchCandidate;

#define LAUNCH_TYPE_CANDIDATE (launch_candidate_get_type ())
GType
launch_candidate_get_type(
	void
) G_GNUC_CONST;

LaunchCandidate *
launch_candidate_new(
	const gchar *id,
	const gchar *label,
	const gchar *detail
);

LaunchCandidate *
launch_candidate_copy(
	const LaunchCandidate *candidate
);

void
launch_candidate_free(
	LaunchCandidate *candidate
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchCandidate, launch_candidate_free)

gboolean
launch_fuzzy_match(
	const gchar *pattern,
	const gchar *text
);

#define LAUNCH_TYPE_MINIBUFFER (launch_minibuffer_get_type ())
G_DECLARE_FINAL_TYPE(LaunchMinibuffer, launch_minibuffer, LAUNCH, MINIBUFFER, GObject)

LaunchMinibuffer *
launch_minibuffer_new(
	void
);

void
launch_minibuffer_read(
	LaunchMinibuffer *self,
	const gchar      *purpose,
	const gchar      *prompt,
	GPtrArray        *candidates,
	gboolean          require_match
);

gboolean
launch_minibuffer_is_active(
	LaunchMinibuffer *self
);

const gchar *
launch_minibuffer_get_purpose(
	LaunchMinibuffer *self
);

const gchar *
launch_minibuffer_get_prompt(
	LaunchMinibuffer *self
);

const gchar *
launch_minibuffer_get_input(
	LaunchMinibuffer *self
);

void
launch_minibuffer_set_input(
	LaunchMinibuffer *self,
	const gchar      *input
);

GPtrArray *
launch_minibuffer_get_matches(
	LaunchMinibuffer *self
);

guint
launch_minibuffer_get_selected(
	LaunchMinibuffer *self
);

void
launch_minibuffer_select(
	LaunchMinibuffer *self,
	guint             index
);

gboolean
launch_minibuffer_handle_key(
	LaunchMinibuffer *self,
	const gchar      *key,
	gunichar          ch
);

void
launch_minibuffer_accept(
	LaunchMinibuffer *self
);

void
launch_minibuffer_cancel(
	LaunchMinibuffer *self
);

void
launch_minibuffer_message(
	LaunchMinibuffer *self,
	const gchar      *text
);

const gchar *
launch_minibuffer_get_message(
	LaunchMinibuffer *self
);

G_END_DECLS

#endif /* LAUNCH_COMMANDS_H */
