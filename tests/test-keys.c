/* test-keys.c - key names, keymaps, commands, the minibuffer and themes
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * These are the toolkit-neutral pieces the GTK client drives; they live
 * in the library so every frontend (and later a gamepad) shares them.
 */

#include "launch-test-util.h"

/* feeds a space-separated key sequence, returning the last result */
static LaunchKeyResult
feed_all(
	LaunchKeymap       *map,
	LaunchKeymapState   state,
	const gchar        *sequence,
	gchar             **command
){
	g_auto(GStrv) keys = NULL;
	LaunchKeyResult result;
	guint i;

	keys = g_strsplit(sequence, " ", -1);
	result = LAUNCH_KEY_PASS;
	for (i = 0; keys[i] != NULL; i++)
	{
		g_clear_pointer(command, g_free);
		result = launch_keymap_feed(map, state, keys[i], command);
	}
	return result;
}

/* -- key names ------------------------------------------------------------ */

static void
test_key_name(
	void
){
	g_autofree gchar *a = launch_key_name("a", 'a', LAUNCH_KEY_MOD_NONE);
	g_autofree gchar *ca = launch_key_name("a", 'a', LAUNCH_KEY_MOD_CONTROL);
	g_autofree gchar *mx = launch_key_name("x", 'x', LAUNCH_KEY_MOD_META);
	g_autofree gchar *spc = launch_key_name("space", ' ', LAUNCH_KEY_MOD_NONE);
	g_autofree gchar *ret = launch_key_name("Return", '\r', LAUNCH_KEY_MOD_NONE);
	g_autofree gchar *f5 = launch_key_name("F5", 0, LAUNCH_KEY_MOD_NONE);
	g_autofree gchar *shift = launch_key_name("Shift_L", 0, LAUNCH_KEY_MOD_SHIFT);

	g_assert_cmpstr(a, ==, "a");
	g_assert_cmpstr(ca, ==, "C-a");
	g_assert_cmpstr(mx, ==, "M-x");
	g_assert_cmpstr(spc, ==, "SPC");
	g_assert_cmpstr(ret, ==, "RET");
	g_assert_cmpstr(f5, ==, "<f5>");
	/* a lone modifier is not a key */
	g_assert_null(shift);
}

/* -- keymaps -------------------------------------------------------------- */

static void
test_keymap_doom_leader(
	void
){
	g_autoptr(LaunchKeymap) map = launch_keymap_new(LAUNCH_KEYMAP_DOOM);
	g_autofree gchar *command = NULL;
	g_autoptr(GPtrArray) hints = NULL;
	guint i;
	gboolean saw_launch;

	g_assert_cmpint(launch_keymap_get_profile(map), ==, LAUNCH_KEYMAP_DOOM);

	/* SPC is a prefix whose continuations carry which-key group labels */
	g_assert_cmpint(launch_keymap_feed(map, LAUNCH_KEYMAP_NORMAL, "SPC", &command), ==, LAUNCH_KEY_PENDING);
	g_assert_null(command);
	g_assert_cmpstr(launch_keymap_get_pending(map), ==, "SPC");
	hints = launch_keymap_get_continuations(map, LAUNCH_KEYMAP_NORMAL);
	saw_launch = FALSE;
	for (i = 0; i < hints->len; i++)
	{
		LaunchKeyHint *hint = g_ptr_array_index(hints, i);

		if (g_strcmp0(hint->key, "l") == 0)
		{
			g_assert_true(hint->is_prefix);
			g_assert_cmpstr(hint->label, ==, "+launch");
			saw_launch = TRUE;
		}
	}
	g_assert_true(saw_launch);

	g_assert_cmpint(launch_keymap_feed(map, LAUNCH_KEYMAP_NORMAL, "l", &command), ==, LAUNCH_KEY_PENDING);
	g_assert_cmpint(launch_keymap_feed(map, LAUNCH_KEYMAP_NORMAL, "l", &command), ==, LAUNCH_KEY_COMMAND);
	g_assert_cmpstr(command, ==, "launch-item");
	g_assert_cmpstr(launch_keymap_get_pending(map), ==, "");

	/* the vim layer underneath the leader */
	g_assert_cmpint(feed_all(map, LAUNCH_KEYMAP_NORMAL, "g g", &command), ==, LAUNCH_KEY_COMMAND);
	g_assert_cmpstr(command, ==, "first-item");
	g_assert_cmpint(feed_all(map, LAUNCH_KEYMAP_NORMAL, "j", &command), ==, LAUNCH_KEY_COMMAND);
	g_assert_cmpstr(command, ==, "item-down");
}

static void
test_keymap_undefined_and_cancel(
	void
){
	g_autoptr(LaunchKeymap) map = launch_keymap_new(LAUNCH_KEYMAP_DOOM);
	g_autofree gchar *command = NULL;

	/* a dead end inside a prefix is undefined and clears the prefix */
	g_assert_cmpint(launch_keymap_feed(map, LAUNCH_KEYMAP_NORMAL, "SPC", &command), ==, LAUNCH_KEY_PENDING);
	g_assert_cmpint(launch_keymap_feed(map, LAUNCH_KEYMAP_NORMAL, "z", &command), ==, LAUNCH_KEY_UNDEFINED);
	g_assert_cmpstr(launch_keymap_get_pending(map), ==, "");

	/* ESC or C-g abandon a pending prefix */
	g_assert_cmpint(launch_keymap_feed(map, LAUNCH_KEYMAP_NORMAL, "g", &command), ==, LAUNCH_KEY_PENDING);
	g_assert_cmpint(launch_keymap_feed(map, LAUNCH_KEYMAP_NORMAL, "C-g", &command), ==, LAUNCH_KEY_CANCELLED);
	g_assert_cmpstr(launch_keymap_get_pending(map), ==, "");

	/* typing in insert state passes through to the focused widget */
	g_assert_cmpint(launch_keymap_feed(map, LAUNCH_KEYMAP_INSERT, "j", &command), ==, LAUNCH_KEY_PASS);
	g_assert_null(command);
}

static void
test_keymap_emacs(
	void
){
	g_autoptr(LaunchKeymap) map = launch_keymap_new(LAUNCH_KEYMAP_EMACS);
	g_autofree gchar *command = NULL;

	/* chords work in either state: emacs has no modal layer */
	g_assert_cmpint(feed_all(map, LAUNCH_KEYMAP_INSERT, "C-c l", &command), ==, LAUNCH_KEY_COMMAND);
	g_assert_cmpstr(command, ==, "launch-item");
	g_assert_cmpint(feed_all(map, LAUNCH_KEYMAP_NORMAL, "M-x", &command), ==, LAUNCH_KEY_COMMAND);
	g_assert_cmpstr(command, ==, "execute-command");
	g_assert_null(launch_keymap_lookup(map, LAUNCH_KEYMAP_NORMAL, "SPC l l"));
}

static void
test_keymap_user_bindings(
	void
){
	g_autoptr(LaunchKeymap) map = launch_keymap_new(LAUNCH_KEYMAP_VIM);
	g_autoptr(GError) error = NULL;
	g_autofree gchar *where = NULL;

	g_assert_true(launch_keymap_bind_from_string(map, "normal: C-c p = launch-with-profile", &error));
	g_assert_no_error(error);
	g_assert_cmpstr(launch_keymap_lookup(map, LAUNCH_KEYMAP_NORMAL, "C-c p"), ==, "launch-with-profile");
	where = launch_keymap_where_is(map, LAUNCH_KEYMAP_NORMAL, "first-item");
	g_assert_cmpstr(where, ==, "g g");

	/* a profile switch reloads the built-ins only: callers re-apply user bindings */
	launch_keymap_set_profile(map, LAUNCH_KEYMAP_DOOM);
	g_assert_null(launch_keymap_lookup(map, LAUNCH_KEYMAP_NORMAL, "C-c p"));
	g_assert_cmpstr(launch_keymap_lookup(map, LAUNCH_KEYMAP_NORMAL, "SPC l l"), ==, "launch-item");

	/* malformed bindings are rejected with an error, not a warning */
	g_assert_false(launch_keymap_bind_from_string(map, "no equals sign here", &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG);
}

/* -- commands ------------------------------------------------------------- */

static gboolean
count_command(
	const gchar  *argument,
	gpointer      user_data,
	GError      **error
){
	gint *count = user_data;

	(void)error;
	*count += argument != NULL ? (gint)strlen(argument) : 1;
	return TRUE;
}

static void
test_commands(
	void
){
	g_autoptr(LaunchCommands) commands = launch_commands_new();
	g_autoptr(GError) error = NULL;
	g_auto(GStrv) names = NULL;
	gint count;

	count = 0;
	launch_commands_register(commands, "count", "Counts.", count_command, &count, NULL);
	g_assert_true(launch_commands_has(commands, "count"));
	g_assert_cmpstr(launch_commands_get_description(commands, "count"), ==, "Counts.");
	g_assert_true(launch_commands_run(commands, "count", NULL, &error));
	g_assert_true(launch_commands_run(commands, "count", "abc", &error));
	g_assert_no_error(error);
	g_assert_cmpint(count, ==, 4);
	names = launch_commands_list(commands);
	g_assert_true(g_strv_contains((const gchar * const *)names, "count"));

	g_assert_false(launch_commands_run(commands, "missing", NULL, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND);
	g_assert_true(launch_commands_unregister(commands, "count"));
	g_assert_false(launch_commands_has(commands, "count"));
}

/* -- the minibuffer ------------------------------------------------------- */

static void
on_accepted(
	LaunchMinibuffer *mini,
	const gchar      *purpose,
	const gchar      *value,
	gpointer          user_data
){
	gchar **out = user_data;

	(void)mini;
	g_free(*out);
	*out = g_strdup_printf("%s=%s", purpose, value);
}

static void
test_fuzzy(
	void
){
	g_assert_true(launch_fuzzy_match("", "anything"));
	g_assert_true(launch_fuzzy_match("star", "Starfall Odyssey"));
	/* orderless: every space-separated word must match somewhere */
	g_assert_true(launch_fuzzy_match("odys star", "Starfall Odyssey"));
	g_assert_false(launch_fuzzy_match("star deep", "Starfall Odyssey"));
}

static void
test_minibuffer(
	void
){
	g_autoptr(LaunchMinibuffer) mini = launch_minibuffer_new();
	g_autoptr(GPtrArray) candidates = NULL;
	g_autofree gchar *accepted = NULL;
	GPtrArray *matches;

	candidates = g_ptr_array_new_with_free_func((GDestroyNotify)launch_candidate_free);
	g_ptr_array_add(candidates, launch_candidate_new("1", "Starfall Odyssey", NULL));
	g_ptr_array_add(candidates, launch_candidate_new("2", "Deepwell", NULL));
	g_ptr_array_add(candidates, launch_candidate_new("3", "Frostbound", NULL));
	g_signal_connect(mini, "accepted", G_CALLBACK(on_accepted), &accepted);

	launch_minibuffer_read(mini, "find", "Find:", g_steal_pointer(&candidates), TRUE);
	g_assert_true(launch_minibuffer_is_active(mini));
	g_assert_cmpstr(launch_minibuffer_get_purpose(mini), ==, "find");
	matches = launch_minibuffer_get_matches(mini);
	g_assert_cmpuint(matches->len, ==, 3);

	/* typing narrows; C-n moves the selection */
	g_assert_true(launch_minibuffer_handle_key(mini, "o", 'o'));
	matches = launch_minibuffer_get_matches(mini);
	g_assert_cmpuint(matches->len, ==, 2);
	g_assert_true(launch_minibuffer_handle_key(mini, "C-n", 0));
	g_assert_cmpuint(launch_minibuffer_get_selected(mini), ==, 1);
	g_assert_true(launch_minibuffer_handle_key(mini, "RET", 0));
	g_assert_cmpstr(accepted, ==, "find=3");
	g_assert_false(launch_minibuffer_is_active(mini));

	/* ESC cancels without accepting */
	g_clear_pointer(&accepted, g_free);
	launch_minibuffer_read(mini, "note", "Note:", NULL, FALSE);
	launch_minibuffer_set_input(mini, "draft");
	g_assert_true(launch_minibuffer_handle_key(mini, "ESC", 0));
	g_assert_null(accepted);
	g_assert_false(launch_minibuffer_is_active(mini));

	/* free text is accepted as typed when no match is required */
	launch_minibuffer_read(mini, "note", "Note:", NULL, FALSE);
	launch_minibuffer_set_input(mini, "remember the merchant");
	launch_minibuffer_accept(mini);
	g_assert_cmpstr(accepted, ==, "note=remember the merchant");
}

/* -- themes --------------------------------------------------------------- */

static void
test_themes(
	void
){
	g_auto(GStrv) names = launch_theme_list();
	g_autoptr(GError) error = NULL;
	guint i;

	g_assert_true(g_strv_contains((const gchar * const *)names, "system"));
	g_assert_true(g_strv_contains((const gchar * const *)names, "catppuccin-mocha"));
	for (i = 0; names[i] != NULL; i++)
	{
		g_autofree gchar *css = NULL;
		g_autofree gchar *label = NULL;
		LaunchThemeVariant variant;

		css = launch_theme_get_css(names[i], &variant, &error);
		g_assert_no_error(error);
		g_assert_nonnull(css);
		label = launch_theme_get_label(names[i]);
		g_assert_nonnull(label);
		g_assert_cmpstr(label, !=, "");
		/* every concrete palette defines the launch_* colours the CSS uses */
		if (g_strcmp0(names[i], "system") != 0)
			g_assert_nonnull(strstr(css, "launch_glow_color"));
	}

	/* next-theme cycles through every theme and wraps */
	g_assert_cmpstr(launch_theme_next(names[g_strv_length(names) - 1]), ==, names[0]);
	g_assert_cmpstr(launch_theme_next(names[0]), ==, names[1]);

	g_assert_null(launch_theme_get_css("no-such-theme", NULL, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND);
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/keys/name", test_key_name);
	g_test_add_func("/keys/keymap/doom-leader", test_keymap_doom_leader);
	g_test_add_func("/keys/keymap/undefined-and-cancel", test_keymap_undefined_and_cancel);
	g_test_add_func("/keys/keymap/emacs", test_keymap_emacs);
	g_test_add_func("/keys/keymap/user-bindings", test_keymap_user_bindings);
	g_test_add_func("/keys/commands", test_commands);
	g_test_add_func("/keys/fuzzy", test_fuzzy);
	g_test_add_func("/keys/minibuffer", test_minibuffer);
	g_test_add_func("/theme/palettes", test_themes);
	return g_test_run();
}
