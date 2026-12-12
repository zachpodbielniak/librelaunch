/* launch-keymap.h - key names, keymaps (doom, emacs, vim) and commands
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_KEYMAP_H
#define LAUNCH_KEYMAP_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <gio/gio.h>
#include "core/launch-types.h"

G_BEGIN_DECLS

/**
 * LaunchKeyModifiers:
 * @LAUNCH_KEY_MOD_NONE: no modifier
 * @LAUNCH_KEY_MOD_CONTROL: Control ("C-")
 * @LAUNCH_KEY_MOD_META: Alt / Meta ("M-")
 * @LAUNCH_KEY_MOD_SHIFT: Shift ("S-"), only written for non-printing keys
 * @LAUNCH_KEY_MOD_SUPER: Super ("s-")
 *
 * Modifiers of a key press, toolkit-neutral.  Append-only.
 */
typedef enum /*< flags >*/
{
	LAUNCH_KEY_MOD_NONE    = 0,
	LAUNCH_KEY_MOD_CONTROL = 1 << 0,
	LAUNCH_KEY_MOD_META    = 1 << 1,
	LAUNCH_KEY_MOD_SHIFT   = 1 << 2,
	LAUNCH_KEY_MOD_SUPER   = 1 << 3
} LaunchKeyModifiers;

/**
 * LaunchKeymapProfile:
 * @LAUNCH_KEYMAP_DOOM: Doom Emacs: evil normal state with a SPC leader
 * @LAUNCH_KEYMAP_EMACS: Emacs: C-x and M-x prefixes, C-n/C-p motion
 * @LAUNCH_KEYMAP_VIM: vim: normal state, ':' commands, no leader menu
 *
 * The keybinding profile (`keys.profile`).  Append-only.
 */
typedef enum
{
	LAUNCH_KEYMAP_DOOM,
	LAUNCH_KEYMAP_EMACS,
	LAUNCH_KEYMAP_VIM
} LaunchKeymapProfile;

/**
 * LaunchKeymapState:
 * @LAUNCH_KEYMAP_NORMAL: navigating (single keys are commands)
 * @LAUNCH_KEYMAP_INSERT: typing into a text field (only chords and
 *   Escape are commands)
 *
 * Where keys go.  Emacs has no modal state: its bindings are chords and
 * apply in both.  Append-only.
 */
typedef enum
{
	LAUNCH_KEYMAP_NORMAL,
	LAUNCH_KEYMAP_INSERT
} LaunchKeymapState;

/**
 * LaunchKeyResult:
 * @LAUNCH_KEY_PASS: not a binding; let the toolkit handle the key
 * @LAUNCH_KEY_PENDING: a prefix of a longer sequence; wait for more
 * @LAUNCH_KEY_COMMAND: a sequence completed; run the returned command
 * @LAUNCH_KEY_UNDEFINED: a prefix was pending and this key ends no
 *   sequence; the pending keys are dropped
 * @LAUNCH_KEY_CANCELLED: C-g or Escape cancelled a pending sequence
 *
 * What launch_keymap_feed() decided.  Append-only.
 */
typedef enum
{
	LAUNCH_KEY_PASS,
	LAUNCH_KEY_PENDING,
	LAUNCH_KEY_COMMAND,
	LAUNCH_KEY_UNDEFINED,
	LAUNCH_KEY_CANCELLED
} LaunchKeyResult;

/**
 * LaunchKeyHint:
 * @key: the next key ("f", "SPC")
 * @label: what it does: a command name, or "+group" for a prefix
 * @is_prefix: whether more keys follow
 *
 * One continuation of a pending sequence, for which-key.
 */
typedef struct
{
	gchar    *key;
	gchar    *label;
	gboolean  is_prefix;
} LaunchKeyHint;

#define LAUNCH_TYPE_KEY_HINT (launch_key_hint_get_type ())
GType
launch_key_hint_get_type(
	void
) G_GNUC_CONST;

LaunchKeyHint *
launch_key_hint_copy(
	const LaunchKeyHint *hint
);

void
launch_key_hint_free(
	LaunchKeyHint *hint
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchKeyHint, launch_key_hint_free)

#define LAUNCH_TYPE_KEY_MODIFIERS (launch_key_modifiers_get_type ())
GType
launch_key_modifiers_get_type(
	void
) G_GNUC_CONST;

#define LAUNCH_TYPE_KEYMAP_PROFILE (launch_keymap_profile_get_type ())
GType
launch_keymap_profile_get_type(
	void
) G_GNUC_CONST;

#define LAUNCH_TYPE_KEYMAP_STATE (launch_keymap_state_get_type ())
GType
launch_keymap_state_get_type(
	void
) G_GNUC_CONST;

#define LAUNCH_TYPE_KEY_RESULT (launch_key_result_get_type ())
GType
launch_key_result_get_type(
	void
) G_GNUC_CONST;

gchar *
launch_key_name(
	const gchar        *keyval_name,
	gunichar            ch,
	LaunchKeyModifiers  modifiers
);

#define LAUNCH_TYPE_KEYMAP (launch_keymap_get_type ())
G_DECLARE_FINAL_TYPE(LaunchKeymap, launch_keymap, LAUNCH, KEYMAP, GObject)

LaunchKeymap *
launch_keymap_new(
	LaunchKeymapProfile profile
);

LaunchKeymapProfile
launch_keymap_get_profile(
	LaunchKeymap *self
);

void
launch_keymap_set_profile(
	LaunchKeymap        *self,
	LaunchKeymapProfile  profile
);

gboolean
launch_keymap_bind(
	LaunchKeymap      *self,
	LaunchKeymapState  state,
	const gchar       *sequence,
	const gchar       *command
);

gboolean
launch_keymap_bind_from_string(
	LaunchKeymap  *self,
	const gchar   *binding,
	GError       **error
);

LaunchKeyResult
launch_keymap_feed(
	LaunchKeymap       *self,
	LaunchKeymapState   state,
	const gchar        *key,
	gchar             **command
);

const gchar *
launch_keymap_get_pending(
	LaunchKeymap *self
);

void
launch_keymap_reset(
	LaunchKeymap *self
);

GPtrArray *
launch_keymap_get_continuations(
	LaunchKeymap      *self,
	LaunchKeymapState  state
);

gchar *
launch_keymap_where_is(
	LaunchKeymap      *self,
	LaunchKeymapState  state,
	const gchar       *command
);

const gchar *
launch_keymap_lookup(
	LaunchKeymap      *self,
	LaunchKeymapState  state,
	const gchar       *sequence
);

G_END_DECLS

#endif /* LAUNCH_KEYMAP_H */
