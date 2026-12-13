/* launch-keymap.c - key names, keymaps (doom, emacs, vim) and commands
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Toolkit-neutral: a frontend turns its key events into Emacs-style names
 * with launch_key_name() and feeds them here; completed sequences come
 * back as command names, which the frontend runs through its
 * #LaunchCommands registry.  Everything a key can do is a named command,
 * so the same names work from M-x, the control socket and plugins.
 */

#include <string.h>
#include "librelaunch.h"

G_DEFINE_FLAGS_TYPE(LaunchKeyModifiers, launch_key_modifiers,
	G_DEFINE_ENUM_VALUE(LAUNCH_KEY_MOD_NONE, "none"),
	G_DEFINE_ENUM_VALUE(LAUNCH_KEY_MOD_CONTROL, "control"),
	G_DEFINE_ENUM_VALUE(LAUNCH_KEY_MOD_META, "meta"),
	G_DEFINE_ENUM_VALUE(LAUNCH_KEY_MOD_SHIFT, "shift"),
	G_DEFINE_ENUM_VALUE(LAUNCH_KEY_MOD_SUPER, "super"))

G_DEFINE_ENUM_TYPE(LaunchKeymapProfile, launch_keymap_profile,
	G_DEFINE_ENUM_VALUE(LAUNCH_KEYMAP_DOOM, "doom"),
	G_DEFINE_ENUM_VALUE(LAUNCH_KEYMAP_EMACS, "emacs"),
	G_DEFINE_ENUM_VALUE(LAUNCH_KEYMAP_VIM, "vim"))

G_DEFINE_ENUM_TYPE(LaunchKeymapState, launch_keymap_state,
	G_DEFINE_ENUM_VALUE(LAUNCH_KEYMAP_NORMAL, "normal"),
	G_DEFINE_ENUM_VALUE(LAUNCH_KEYMAP_INSERT, "insert"))

G_DEFINE_ENUM_TYPE(LaunchKeyResult, launch_key_result,
	G_DEFINE_ENUM_VALUE(LAUNCH_KEY_PASS, "pass"),
	G_DEFINE_ENUM_VALUE(LAUNCH_KEY_PENDING, "pending"),
	G_DEFINE_ENUM_VALUE(LAUNCH_KEY_COMMAND, "command"),
	G_DEFINE_ENUM_VALUE(LAUNCH_KEY_UNDEFINED, "undefined"),
	G_DEFINE_ENUM_VALUE(LAUNCH_KEY_CANCELLED, "cancelled"))

G_DEFINE_BOXED_TYPE(LaunchKeyHint, launch_key_hint, launch_key_hint_copy, launch_key_hint_free)

/**
 * launch_key_hint_copy:
 * @hint: a #LaunchKeyHint
 *
 * Returns: (transfer full): a copy
 */
LaunchKeyHint *
launch_key_hint_copy(
	const LaunchKeyHint *hint
){
	LaunchKeyHint *copy;

	g_return_val_if_fail(hint != NULL, NULL);
	copy = g_new0(LaunchKeyHint, 1);
	copy->key = g_strdup(hint->key);
	copy->label = g_strdup(hint->label);
	copy->is_prefix = hint->is_prefix;
	return copy;
}

/**
 * launch_key_hint_free:
 * @hint: (nullable): a #LaunchKeyHint
 */
void
launch_key_hint_free(
	LaunchKeyHint *hint
){
	if (hint == NULL)
		return;
	g_free(hint->key);
	g_free(hint->label);
	g_free(hint);
}

/* -- key names ----------------------------------------------------------- */

/**
 * launch_key_name:
 * @keyval_name: the toolkit's key name ("a", "Return", "space", "F5")
 * @ch: the character the key types (0 for none)
 * @modifiers: the modifiers held
 *
 * The Emacs-style name of a key press: "j", "G", ":", "SPC", "RET",
 * "TAB", "ESC", "DEL", "C-x", "M-x", "C-S-p", "<up>", "<f5>".  Shift is
 * implied by the character of printing keys ("G") and written only for
 * others ("S-<up>", "C-S-p").
 *
 * Returns: (transfer full) (nullable): the name, or %NULL for a lone
 *   modifier key
 */
gchar *
launch_key_name(
	const gchar        *keyval_name,
	gunichar            ch,
	LaunchKeyModifiers  modifiers
){
	static const struct { const gchar *keyval; const gchar *name; } special[] = {
		{ "space", "SPC" }, { "Return", "RET" }, { "KP_Enter", "RET" }, { "Tab", "TAB" },
		{ "ISO_Left_Tab", "TAB" }, { "Escape", "ESC" }, { "BackSpace", "DEL" },
	};
	g_autofree gchar *base = NULL;
	GString *name;
	gboolean printable;
	guint i;

	if (keyval_name == NULL)
		return NULL;
	if (g_str_has_prefix(keyval_name, "Shift_") || g_str_has_prefix(keyval_name, "Control_") ||
	    g_str_has_prefix(keyval_name, "Alt_") || g_str_has_prefix(keyval_name, "Meta_") ||
	    g_str_has_prefix(keyval_name, "Super_") || g_str_has_prefix(keyval_name, "Hyper_") ||
	    g_strcmp0(keyval_name, "Caps_Lock") == 0 || g_strcmp0(keyval_name, "ISO_Level3_Shift") == 0)
		return NULL;

	/* the key itself */
	for (i = 0; i < G_N_ELEMENTS(special) && base == NULL; i++)
	{
		if (g_strcmp0(keyval_name, special[i].keyval) == 0)
			base = g_strdup(special[i].name);
	}
	printable = FALSE;
	if (base == NULL && ch != 0 && g_unichar_isprint(ch) && !g_unichar_isspace(ch))
	{
		gchar buf[8];
		gint len;

		/* with Control, letters are named in lower case and Shift written */
		if ((modifiers & LAUNCH_KEY_MOD_CONTROL) && g_unichar_isalpha(ch))
			ch = g_unichar_tolower(ch);
		len = g_unichar_to_utf8(ch, buf);
		base = g_strndup(buf, len);
		printable = TRUE;
	}
	if (base == NULL)
	{
		g_autofree gchar *lower = g_ascii_strdown(keyval_name, -1);

		base = g_strdup_printf("<%s>", lower);
	}

	/* modifiers, Emacs order */
	name = g_string_new(NULL);
	if (modifiers & LAUNCH_KEY_MOD_CONTROL)
		g_string_append(name, "C-");
	if (modifiers & LAUNCH_KEY_MOD_META)
		g_string_append(name, "M-");
	if (modifiers & LAUNCH_KEY_MOD_SUPER)
		g_string_append(name, "s-");
	if ((modifiers & LAUNCH_KEY_MOD_SHIFT) && (!printable || (modifiers & LAUNCH_KEY_MOD_CONTROL)))
		g_string_append(name, "S-");
	g_string_append(name, base);
	return g_string_free(name, FALSE);
}

/* -- the built-in profiles --------------------------------------------------- */

typedef struct
{
	const gchar *sequence;
	const gchar *command;
} Binding;

/* motion and actions shared by the modal profiles (doom, vim) */
static const Binding modal_normal[] = {
	{ "h", "item-left" }, { "j", "item-down" }, { "k", "item-up" }, { "l", "item-right" },
	{ "<left>", "item-left" }, { "<down>", "item-down" }, { "<up>", "item-up" }, { "<right>", "item-right" },
	{ "g g", "first-item" }, { "G", "last-item" },
	{ "RET", "launch-item" }, { "o", "open-item" }, { "q", "go-back" }, { "/", "focus-search" },
	{ ":", "execute-command" }, { "x", "stop-session" }, { "*", "toggle-favorite" }, { "t", "tag-item" },
	{ "a", "add-note" }, { "p", "launch-with-profile" }, { "r", "refresh" },
	{ "A", "add-item" }, { "e", "edit-item" }, { "m", "item-menu" }, { "S-<f10>", "item-menu" },
	{ "R", "random-item" }, { "C", "choose-cover" },
	{ "C-+", "zoom-in" }, { "C-=", "zoom-in" }, { "C--", "zoom-out" },
	{ "g l", "show-library" }, { "g f", "show-favorites" }, { "g r", "show-recent" }, { "g s", "show-running" },
	{ "g c", "switch-collection" }, { "g t", "next-theme" },
	{ "g w", "show-continue" }, { "E", "play-episode" }, { "W", "toggle-watched" }, { "g h", "show-health" }, { "g p", "show-stats" }, { "g p", "show-stats" },
	{ NULL, NULL }
};

/* Doom's SPC leader (also M-SPC from a text field) */
static const Binding doom_leader[] = {
	{ "SPC", "find-item" }, { ":", "execute-command" }, { ".", "find-item" },
	{ "l r", "random-item" }, { "l l", "launch-item" }, { "l p", "launch-with-profile" }, { "l s", "stop-session" }, { "l d", "open-item" },
	{ "c c", "switch-collection" }, { "c n", "new-collection" }, { "c a", "add-to-collection" },
	{ "t t", "tag-item" }, { "t v", "toggle-view" }, { "t s", "toggle-sidebar" }, { "t f", "toggle-favorite" },
	{ "t h", "toggle-hidden" }, { "t T", "next-theme" },
	{ "n a", "add-note" }, { "n l", "add-link" },
	{ "i a", "add-item" }, { "i e", "edit-item" }, { "i d", "remove-item" }, { "i m", "item-menu" },
	{ "i c", "choose-cover" },
	{ "g l", "show-library" }, { "g f", "show-favorites" }, { "g r", "show-recent" }, { "g s", "show-running" },
	{ "g w", "show-continue" }, { "g h", "show-health" }, { "g p", "show-stats" }, { "l e", "play-episode" }, { "t w", "toggle-watched" },
	{ "r s", "scan-library" }, { "r m", "fetch-metadata" }, { "r r", "refresh" },
	{ "s s", "focus-search" }, { "s q", "query" },
	{ "h b", "describe-bindings" }, { "h t", "next-theme" },
	{ "o p", "preferences" }, { "o d", "open-item" },
	{ "q q", "quit" },
	{ NULL, NULL }
};

/* labels of Doom's leader groups for which-key */
static const Binding doom_groups[] = {
	{ "l", "+launch" }, { "c", "+collections" }, { "t", "+toggle/tag" }, { "n", "+notes" }, { "i", "+item" }, { "g", "+go" },
	{ "r", "+refresh" }, { "s", "+search" }, { "h", "+help" }, { "o", "+open" }, { "q", "+quit" },
	{ NULL, NULL }
};

/* Emacs: chords, everywhere */
static const Binding emacs_global[] = {
	{ "M-x", "execute-command" }, { "C-x C-f", "find-item" }, { "C-x b", "switch-collection" },
	{ "C-n", "item-down" }, { "C-p", "item-up" }, { "C-f", "item-right" }, { "C-b", "item-left" },
	{ "M-<", "first-item" }, { "M->", "last-item" }, { "C-s", "focus-search" },
	{ "C-c l", "launch-item" }, { "C-c p", "launch-with-profile" }, { "C-c k", "stop-session" },
	{ "C-c o", "open-item" }, { "C-c t", "tag-item" }, { "C-c f", "toggle-favorite" }, { "C-c n", "add-note" },
	{ "C-c s", "scan-library" }, { "C-c m", "fetch-metadata" }, { "C-c ,", "preferences" },
	{ "C-c a", "add-item" }, { "C-c E", "edit-item" }, { "C-c i", "item-menu" }, { "S-<f10>", "item-menu" },
	{ "C-c r", "random-item" }, { "C-c h", "show-health" }, { "C-c S", "show-stats" }, { "C-c C", "choose-cover" },
	{ "C-c v", "show-continue" }, { "C-c e", "play-episode" }, { "C-c w", "toggle-watched" },
	{ "C-x t v", "toggle-view" }, { "C-x t s", "toggle-sidebar" }, { "C-x t t", "next-theme" },
	{ "C-h b", "describe-bindings" }, { "C-x C-c", "quit" }, { "C-x k", "go-back" },
	{ "C-+", "zoom-in" }, { "C-=", "zoom-in" }, { "C--", "zoom-out" },
	{ NULL, NULL }
};

static const Binding emacs_groups[] = {
	{ "C-x", "+C-x" }, { "C-c", "+launch" }, { "C-h", "+help" }, { "C-x t", "+toggle" },
	{ NULL, NULL }
};

/* chords every profile shares */
static const Binding common_global[] = {
	{ "M-x", "execute-command" }, { "C-,", "preferences" }, { "<f5>", "refresh" }, { "C-q", "quit" },
	{ NULL, NULL }
};

/* -- LaunchKeymap ----------------------------------------------------------------- */

/**
 * LaunchKeymap:
 *
 * The key bindings of one frontend window: a profile's built-in tables
 * plus the user's `keys.bindings`.  Sequences are space-separated key
 * names ("SPC l p", "C-x C-f").  There is no timeout: a pending prefix
 * waits until the next key; C-g or Escape cancels it.
 */
struct _LaunchKeymap
{
	GObject              parent_instance;

	LaunchKeymapProfile  profile;
	GHashTable          *bindings[2];  /* per state: sequence -> command */
	GHashTable          *groups;       /* prefix -> "+label" */
	GString             *pending;
};

G_DEFINE_FINAL_TYPE(LaunchKeymap, launch_keymap, G_TYPE_OBJECT)

static void
launch_keymap_finalize(
	GObject *object
){
	LaunchKeymap *self;

	self = LAUNCH_KEYMAP(object);
	g_hash_table_unref(self->bindings[LAUNCH_KEYMAP_NORMAL]);
	g_hash_table_unref(self->bindings[LAUNCH_KEYMAP_INSERT]);
	g_hash_table_unref(self->groups);
	g_string_free(self->pending, TRUE);
	G_OBJECT_CLASS(launch_keymap_parent_class)->finalize(object);
}

static void
launch_keymap_class_init(
	LaunchKeymapClass *klass
){
	G_OBJECT_CLASS(klass)->finalize = launch_keymap_finalize;
}

static void
launch_keymap_init(
	LaunchKeymap *self
){
	self->bindings[LAUNCH_KEYMAP_NORMAL] = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	self->bindings[LAUNCH_KEYMAP_INSERT] = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	self->groups = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	self->pending = g_string_new(NULL);
}

static void
add_table(
	GHashTable    *table,
	const gchar   *prefix,
	const Binding *bindings
){
	guint i;

	for (i = 0; bindings[i].sequence != NULL; i++)
	{
		gchar *sequence = prefix != NULL ? g_strdup_printf("%s %s", prefix, bindings[i].sequence)
		                                 : g_strdup(bindings[i].sequence);

		g_hash_table_replace(table, sequence, g_strdup(bindings[i].command));
	}
}

/* (re)builds the built-in tables of the current profile */
static void
load_profile(
	LaunchKeymap *self
){
	GHashTable *normal;
	GHashTable *insert;

	normal = self->bindings[LAUNCH_KEYMAP_NORMAL];
	insert = self->bindings[LAUNCH_KEYMAP_INSERT];
	g_hash_table_remove_all(normal);
	g_hash_table_remove_all(insert);
	g_hash_table_remove_all(self->groups);
	g_string_truncate(self->pending, 0);

	add_table(normal, NULL, common_global);
	add_table(insert, NULL, common_global);
	switch (self->profile)
	{
	case LAUNCH_KEYMAP_DOOM:
		add_table(normal, NULL, modal_normal);
		add_table(normal, "SPC", doom_leader);
		add_table(normal, "M-SPC", doom_leader);
		add_table(insert, "M-SPC", doom_leader);
		add_table(self->groups, "SPC", doom_groups);
		add_table(self->groups, "M-SPC", doom_groups);
		g_hash_table_replace(self->groups, g_strdup("SPC"), g_strdup("+leader"));
		g_hash_table_replace(self->groups, g_strdup("M-SPC"), g_strdup("+leader"));
		g_hash_table_replace(self->groups, g_strdup("g"), g_strdup("+go"));
		break;
	case LAUNCH_KEYMAP_VIM:
		add_table(normal, NULL, modal_normal);
		g_hash_table_replace(self->groups, g_strdup("g"), g_strdup("+go"));
		break;
	case LAUNCH_KEYMAP_EMACS:
	default:
		add_table(normal, NULL, emacs_global);
		add_table(insert, NULL, emacs_global);
		add_table(self->groups, NULL, emacs_groups);
		/* the arrows still move */
		g_hash_table_replace(normal, g_strdup("<left>"), g_strdup("item-left"));
		g_hash_table_replace(normal, g_strdup("<right>"), g_strdup("item-right"));
		g_hash_table_replace(normal, g_strdup("<up>"), g_strdup("item-up"));
		g_hash_table_replace(normal, g_strdup("<down>"), g_strdup("item-down"));
		g_hash_table_replace(normal, g_strdup("RET"), g_strdup("launch-item"));
		break;
	}
}

/**
 * launch_keymap_new:
 * @profile: the built-in bindings to start from
 *
 * Returns: (transfer full): a keymap
 */
LaunchKeymap *
launch_keymap_new(
	LaunchKeymapProfile profile
){
	LaunchKeymap *self;

	self = g_object_new(LAUNCH_TYPE_KEYMAP, NULL);
	self->profile = profile;
	load_profile(self);
	return self;
}

/**
 * launch_keymap_get_profile:
 * @self: a #LaunchKeymap
 *
 * Returns: the profile
 */
LaunchKeymapProfile
launch_keymap_get_profile(
	LaunchKeymap *self
){
	g_return_val_if_fail(LAUNCH_IS_KEYMAP(self), LAUNCH_KEYMAP_DOOM);
	return self->profile;
}

/**
 * launch_keymap_set_profile:
 * @self: a #LaunchKeymap
 * @profile: the new profile
 *
 * Replaces every binding with @profile's built-in ones; re-apply the
 * user's bindings afterwards.
 */
void
launch_keymap_set_profile(
	LaunchKeymap        *self,
	LaunchKeymapProfile  profile
){
	g_return_if_fail(LAUNCH_IS_KEYMAP(self));
	self->profile = profile;
	load_profile(self);
}

/* normalizes "C-x   C-f" to "C-x C-f"; NULL for an empty sequence */
static gchar *
normalize_sequence(
	const gchar *sequence
){
	g_auto(GStrv) keys = NULL;
	GString *out;
	guint i;

	if (sequence == NULL)
		return NULL;
	keys = g_strsplit_set(sequence, " \t", -1);
	out = g_string_new(NULL);
	for (i = 0; keys[i] != NULL; i++)
	{
		if (*keys[i] == '\0')
			continue;
		if (out->len > 0)
			g_string_append_c(out, ' ');
		g_string_append(out, keys[i]);
	}
	if (out->len == 0)
	{
		g_string_free(out, TRUE);
		return NULL;
	}
	return g_string_free(out, FALSE);
}

/**
 * launch_keymap_bind:
 * @self: a #LaunchKeymap
 * @state: the state the binding applies in
 * @sequence: space-separated key names ("SPC l p", "C-c p")
 * @command: (nullable): a command name; %NULL or "none" removes the
 *   binding
 *
 * Returns: %TRUE if @sequence was valid
 */
gboolean
launch_keymap_bind(
	LaunchKeymap      *self,
	LaunchKeymapState  state,
	const gchar       *sequence,
	const gchar       *command
){
	gchar *normalized;

	g_return_val_if_fail(LAUNCH_IS_KEYMAP(self), FALSE);
	g_return_val_if_fail(state == LAUNCH_KEYMAP_NORMAL || state == LAUNCH_KEYMAP_INSERT, FALSE);

	normalized = normalize_sequence(sequence);
	if (normalized == NULL)
		return FALSE;
	if (command == NULL || g_strcmp0(command, "none") == 0)
	{
		g_hash_table_remove(self->bindings[state], normalized);
		g_free(normalized);
		return TRUE;
	}
	g_hash_table_replace(self->bindings[state], normalized, g_strdup(command));
	return TRUE;
}

/**
 * launch_keymap_bind_from_string:
 * @self: a #LaunchKeymap
 * @binding: "KEYS = command", optionally prefixed "normal:" or "insert:";
 *   without a state it binds both ("C-c p = launch-with-profile");
 *   "KEYS = none" removes
 * @error: return location for a #GError
 *
 * Applies one `keys.bindings` entry.
 *
 * Returns: %TRUE on success
 */
gboolean
launch_keymap_bind_from_string(
	LaunchKeymap  *self,
	const gchar   *binding,
	GError       **error
){
	g_auto(GStrv) parts = NULL;
	g_autofree gchar *keys = NULL;
	const gchar *rest;
	gboolean normal;
	gboolean insert;

	g_return_val_if_fail(LAUNCH_IS_KEYMAP(self), FALSE);

	rest = binding != NULL ? binding : "";
	while (g_ascii_isspace(*rest))
		rest++;
	normal = TRUE;
	insert = TRUE;
	if (g_str_has_prefix(rest, "normal:"))
	{
		insert = FALSE;
		rest += strlen("normal:");
	}
	else if (g_str_has_prefix(rest, "insert:"))
	{
		normal = FALSE;
		rest += strlen("insert:");
	}
	parts = g_strsplit(rest, "=", 2);
	if (parts[0] == NULL || parts[1] == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG, "key binding \"%s\" is not \"KEYS = command\"",
		            binding != NULL ? binding : "");
		return FALSE;
	}
	keys = g_strdup(parts[0]);
	g_strstrip(keys);
	g_strstrip(parts[1]);
	if (*keys == '\0' || *parts[1] == '\0')
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG, "key binding \"%s\" is incomplete", binding);
		return FALSE;
	}
	if (normal)
		launch_keymap_bind(self, LAUNCH_KEYMAP_NORMAL, keys, parts[1]);
	if (insert)
		launch_keymap_bind(self, LAUNCH_KEYMAP_INSERT, keys, parts[1]);
	return TRUE;
}

/* whether any binding of @table continues @prefix */
static gboolean
has_prefix(
	GHashTable  *table,
	const gchar *prefix
){
	g_autofree gchar *with_space = NULL;
	GHashTableIter iter;
	gpointer key;

	with_space = g_strdup_printf("%s ", prefix);
	g_hash_table_iter_init(&iter, table);
	while (g_hash_table_iter_next(&iter, &key, NULL))
	{
		if (g_str_has_prefix(key, with_space))
			return TRUE;
	}
	return FALSE;
}

/**
 * launch_keymap_feed:
 * @self: a #LaunchKeymap
 * @state: where the focus is
 * @key: one key name (launch_key_name())
 * @command: (out) (optional) (transfer full) (nullable): the command when
 *   the result is %LAUNCH_KEY_COMMAND
 *
 * Advances the pending sequence with @key.
 *
 * Returns: what happened
 */
LaunchKeyResult
launch_keymap_feed(
	LaunchKeymap       *self,
	LaunchKeymapState   state,
	const gchar        *key,
	gchar             **command
){
	g_autofree gchar *candidate = NULL;
	GHashTable *table;
	const gchar *found;

	g_return_val_if_fail(LAUNCH_IS_KEYMAP(self), LAUNCH_KEY_PASS);
	g_return_val_if_fail(state == LAUNCH_KEYMAP_NORMAL || state == LAUNCH_KEYMAP_INSERT, LAUNCH_KEY_PASS);

	if (command != NULL)
		*command = NULL;
	if (key == NULL || *key == '\0')
		return LAUNCH_KEY_PASS;

	/* C-g and Escape cancel a pending sequence */
	if (self->pending->len > 0 && (g_strcmp0(key, "C-g") == 0 || g_strcmp0(key, "ESC") == 0))
	{
		g_string_truncate(self->pending, 0);
		return LAUNCH_KEY_CANCELLED;
	}

	table = self->bindings[state];
	candidate = self->pending->len > 0 ? g_strdup_printf("%s %s", self->pending->str, key) : g_strdup(key);
	found = g_hash_table_lookup(table, candidate);
	if (found != NULL && !has_prefix(table, candidate))
	{
		g_string_truncate(self->pending, 0);
		if (command != NULL)
			*command = g_strdup(found);
		return LAUNCH_KEY_COMMAND;
	}
	if (has_prefix(table, candidate))
	{
		g_string_assign(self->pending, candidate);
		return LAUNCH_KEY_PENDING;
	}
	if (self->pending->len > 0)
	{
		g_string_truncate(self->pending, 0);
		return LAUNCH_KEY_UNDEFINED;
	}
	return LAUNCH_KEY_PASS;
}

/**
 * launch_keymap_get_pending:
 * @self: a #LaunchKeymap
 *
 * Returns: (transfer none): the keys typed so far of an unfinished
 *   sequence ("SPC l"), or ""
 */
const gchar *
launch_keymap_get_pending(
	LaunchKeymap *self
){
	g_return_val_if_fail(LAUNCH_IS_KEYMAP(self), "");
	return self->pending->str;
}

/**
 * launch_keymap_reset:
 * @self: a #LaunchKeymap
 *
 * Drops a pending sequence (focus moved, a dialog opened).
 */
void
launch_keymap_reset(
	LaunchKeymap *self
){
	g_return_if_fail(LAUNCH_IS_KEYMAP(self));
	g_string_truncate(self->pending, 0);
}

static gint
compare_hints(
	gconstpointer a,
	gconstpointer b
){
	const LaunchKeyHint *x = *(LaunchKeyHint **)a;
	const LaunchKeyHint *y = *(LaunchKeyHint **)b;

	if (x->is_prefix != y->is_prefix)
		return x->is_prefix ? 1 : -1;
	return g_strcmp0(x->key, y->key);
}

/**
 * launch_keymap_get_continuations:
 * @self: a #LaunchKeymap
 * @state: where the focus is
 *
 * The keys that continue the pending sequence, for which-key: commands
 * first, then groups, each sorted by key.
 *
 * Returns: (transfer container) (element-type LaunchKeyHint): the hints;
 *   unreffing the array frees them
 */
GPtrArray *
launch_keymap_get_continuations(
	LaunchKeymap      *self,
	LaunchKeymapState  state
){
	g_autofree gchar *prefix = NULL;
	g_autoptr(GHashTable) seen = NULL;
	GHashTableIter iter;
	gpointer key;
	gpointer value;
	GPtrArray *hints;

	g_return_val_if_fail(LAUNCH_IS_KEYMAP(self), NULL);

	hints = g_ptr_array_new_with_free_func((GDestroyNotify)launch_key_hint_free);
	if (self->pending->len == 0)
		return hints;
	prefix = g_strdup_printf("%s ", self->pending->str);
	seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	g_hash_table_iter_init(&iter, self->bindings[state]);
	while (g_hash_table_iter_next(&iter, &key, &value))
	{
		const gchar *rest;
		const gchar *space;
		g_autofree gchar *next = NULL;
		LaunchKeyHint *hint;

		if (!g_str_has_prefix(key, prefix))
			continue;
		rest = (const gchar *)key + strlen(prefix);
		space = strchr(rest, ' ');
		next = space != NULL ? g_strndup(rest, (gsize)(space - rest)) : g_strdup(rest);
		if (g_hash_table_contains(seen, next))
			continue;
		hint = g_new0(LaunchKeyHint, 1);
		hint->key = g_strdup(next);
		hint->is_prefix = space != NULL;
		if (hint->is_prefix)
		{
			g_autofree gchar *group = g_strdup_printf("%s%s", prefix, next);
			const gchar *label = g_hash_table_lookup(self->groups, group);

			hint->label = g_strdup(label != NULL ? label : "+prefix");
		}
		else
			hint->label = g_strdup(value);
		g_hash_table_add(seen, g_steal_pointer(&next));
		g_ptr_array_add(hints, hint);
	}
	g_ptr_array_sort(hints, compare_hints);
	return hints;
}

/**
 * launch_keymap_where_is:
 * @self: a #LaunchKeymap
 * @state: the state to look in
 * @command: a command name
 *
 * Returns: (transfer full) (nullable): the shortest sequence bound to
 *   @command, for menus and M-x ("SPC l p")
 */
gchar *
launch_keymap_where_is(
	LaunchKeymap      *self,
	LaunchKeymapState  state,
	const gchar       *command
){
	GHashTableIter iter;
	gpointer key;
	gpointer value;
	const gchar *best;

	g_return_val_if_fail(LAUNCH_IS_KEYMAP(self), NULL);

	best = NULL;
	g_hash_table_iter_init(&iter, self->bindings[state]);
	while (g_hash_table_iter_next(&iter, &key, &value))
	{
		if (g_strcmp0(value, command) != 0)
			continue;
		if (best == NULL || strlen(key) < strlen(best) || (strlen(key) == strlen(best) && g_strcmp0(key, best) < 0))
			best = key;
	}
	return g_strdup(best);
}

/**
 * launch_keymap_lookup:
 * @self: a #LaunchKeymap
 * @state: the state
 * @sequence: a complete sequence
 *
 * Returns: (transfer none) (nullable): the command bound to @sequence
 */
const gchar *
launch_keymap_lookup(
	LaunchKeymap      *self,
	LaunchKeymapState  state,
	const gchar       *sequence
){
	g_autofree gchar *normalized = NULL;

	g_return_val_if_fail(LAUNCH_IS_KEYMAP(self), NULL);
	normalized = normalize_sequence(sequence);
	return normalized != NULL ? g_hash_table_lookup(self->bindings[state], normalized) : NULL;
}
