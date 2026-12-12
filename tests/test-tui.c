/* test-tui.c - the terminal frontend, driven through a pipe
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Runs the real `librelaunch --frontend tui` with stdin a pipe and
 * $LAUNCH_TUI_SNAPSHOT set: it decodes the bytes written (keys, escape
 * sequences, mouse reports) until the end of input, then writes its last
 * frame as text, which the tests read.  The library is the private one of
 * the hermetic test run, filled through the CLI.
 */

#include <string.h>
#include <gio/gio.h>

#include "launch-test-util.h"

static gchar *test_dir = NULL;

/* the CLI, for setting up and checking the library */
static gchar *
cli(
	const gchar *first,
	...
){
	g_autoptr(GPtrArray) argv = g_ptr_array_new();
	gchar *out = NULL;
	const gchar *arg;
	va_list args;

	g_ptr_array_add(argv, (gpointer)g_getenv("LAUNCH_TEST_BIN"));
	g_ptr_array_add(argv, (gpointer)"--no-c-config");
	va_start(args, first);
	for (arg = first; arg != NULL; arg = va_arg(args, const gchar *))
		g_ptr_array_add(argv, (gpointer)arg);
	va_end(args);
	g_ptr_array_add(argv, NULL);
	g_assert_cmpint(launch_test_run((const gchar * const *)argv->pdata, &out, NULL), ==, 0);
	return out;
}

/*
 * tui:
 *
 * Runs the terminal UI with @keys on stdin (and @config as its YAML
 * configuration when given) and returns the last frame.
 */
static gchar *
tui(
	const gchar *keys,
	const gchar *config
){
	g_autoptr(GSubprocessLauncher) launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDIN_PIPE |
	                                                                     G_SUBPROCESS_FLAGS_STDERR_PIPE);
	g_autoptr(GSubprocess) process = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(GBytes) input = g_bytes_new(keys, strlen(keys));
	g_autoptr(GBytes) err = NULL;
	g_autofree gchar *snapshot = g_build_filename(test_dir, "frame.txt", NULL);
	gchar *frame = NULL;

	g_subprocess_launcher_setenv(launcher, "LAUNCH_TUI_SNAPSHOT", snapshot, TRUE);
	g_subprocess_launcher_setenv(launcher, "LAUNCH_TUI_SIZE", "90x24", TRUE);
	if (config != NULL)
		process = g_subprocess_launcher_spawn(launcher, &error, g_getenv("LAUNCH_TEST_BIN"), "--no-c-config",
		                                      "--config", config, "--frontend", "tui", NULL);
	else
		process = g_subprocess_launcher_spawn(launcher, &error, g_getenv("LAUNCH_TEST_BIN"), "--no-c-config",
		                                      "--frontend", "tui", NULL);
	g_assert_no_error(error);
	g_assert_true(g_subprocess_communicate(process, input, NULL, NULL, &err, &error));
	g_assert_no_error(error);
	if (!g_subprocess_get_successful(process))
		g_error("the TUI failed: %.*s", (gint)g_bytes_get_size(err), (const gchar *)g_bytes_get_data(err, NULL));
	/* a GLib critical or warning is a bug */
	g_assert_cmpuint(g_bytes_get_size(err), ==, 0);
	g_assert_true(g_file_get_contents(snapshot, &frame, NULL, NULL));
	return frame;
}

/* the line of the frame holding @text */
static gchar *
line_with(
	const gchar *frame,
	const gchar *text
){
	g_auto(GStrv) lines = g_strsplit(frame, "\n", -1);
	guint i;

	for (i = 0; lines[i] != NULL; i++)
	{
		if (strstr(lines[i], text) != NULL)
			return g_strdup(lines[i]);
	}
	return NULL;
}

/* whether a line of the frame holds @text */
static gboolean
has_line(
	const gchar *frame,
	const gchar *text
){
	g_autofree gchar *found = line_with(frame, text);

	return found != NULL;
}

/* whether the row of @title is the selected one */
static gboolean
selected(
	const gchar *frame,
	const gchar *title
){
	g_autofree gchar *row = line_with(frame, title);

	return row != NULL && g_str_has_prefix(row, "▸");
}

static gboolean
setup(void)
{
	if (g_getenv("LAUNCH_TEST_BIN") == NULL)
	{
		g_test_skip("LAUNCH_TEST_BIN is not set");
		return FALSE;
	}
	return TRUE;
}

/* the first frame: header, columns, rows, the detail and the key hints */
static void
test_frame(void)
{
	g_autofree gchar *frame = NULL;
	g_autofree gchar *header = NULL;

	if (!setup())
		return;
	frame = tui("", NULL);
	header = line_with(frame, "librelaunch ·");
	g_assert_nonnull(header);
	g_assert_nonnull(strstr(header, "Library · 3 items"));
	g_assert_true(has_line(frame, "TITLE"));
	g_assert_true(selected(frame, "Echo Tool"));
	g_assert_true(has_line(frame, "#cozy"));
	g_assert_true(has_line(frame, "RET launch"));
	/* the detail shows the command, with the home directory as ~ */
	g_assert_true(has_line(frame, "$ /bin/echo"));
}

/* doom keys: j, G, g g */
static void
test_navigation(void)
{
	g_autofree gchar *down = NULL;
	g_autofree gchar *last = NULL;
	g_autofree gchar *first = NULL;
	g_autofree gchar *arrow = NULL;

	if (!setup())
		return;
	down = tui("j", NULL);
	g_assert_true(selected(down, "Quiet Hills"));
	last = tui("G", NULL);
	g_assert_true(selected(last, "Tide Runner"));
	first = tui("Ggg", NULL);
	g_assert_true(selected(first, "Echo Tool"));
	/* an arrow key's escape sequence */
	arrow = tui("\033[B\033[B", NULL);
	g_assert_true(selected(arrow, "Tide Runner"));
}

/* the search line: fuzzy words, nothing found, and LQL after '|' */
static void
test_search(void)
{
	g_autofree gchar *fuzzy = NULL;
	g_autofree gchar *none = NULL;
	g_autofree gchar *lql = NULL;
	g_autofree gchar *bad = NULL;

	if (!setup())
		return;
	fuzzy = tui("/tide", NULL);
	g_assert_true(has_line(fuzzy, "1 item"));
	g_assert_true(selected(fuzzy, "Tide Runner"));
	g_assert_true(has_line(fuzzy, "/tide█"));
	none = tui("/zzzz", NULL);
	g_assert_true(has_line(none, "nothing here"));
	lql = tui("/| filter kind == \"tool\"\r", NULL);
	g_assert_true(has_line(lql, "1 item"));
	g_assert_true(selected(lql, "Echo Tool"));
	/* a query that does not parse says why */
	bad = tui("/| filter ==", NULL);
	g_assert_true(has_line(bad, "LQL:"));
}

/* M-x runs a command through the minibuffer; t tags */
static void
test_minibuffer(void)
{
	g_autofree gchar *open = NULL;
	g_autofree gchar *ran = NULL;
	g_autofree gchar *json = NULL;
	g_autofree gchar *tagged = NULL;

	if (!setup())
		return;
	open = tui(":toggle-fav", NULL);
	g_assert_true(has_line(open, "M-x toggle-fav█"));
	g_assert_true(has_line(open, "› toggle-favorite"));

	/* on Quiet Hills (second), mark it a favourite */
	ran = tui("j:toggle-favorite\r", NULL);
	g_assert_true(has_line(ran, "★ Quiet Hills"));
	json = cli("show", "Quiet Hills", "--format=json", NULL);
	g_assert_nonnull(strstr(json, "\"favorite\" : true"));

	/* t asks for a tag; a new one is added */
	tagged = tui("Gtspeedrun\r", NULL);
	g_assert_true(has_line(tagged, "#speedrun"));
}

/* SPC waits for more and says what follows (which-key) */
static void
test_which_key(void)
{
	g_autofree gchar *frame = NULL;

	if (!setup())
		return;
	frame = tui(" ", NULL);
	g_assert_true(has_line(frame, "+launch"));
	g_assert_true(has_line(frame, " SPC-"));
}

/* a mouse click selects a row; the page opens with o */
static void
test_mouse_and_page(void)
{
	g_autofree gchar *clicked = NULL;
	g_autofree gchar *page = NULL;
	g_autofree gchar *help = NULL;

	if (!setup())
		return;
	/* rows start on the third line: the second row is y = 4 */
	clicked = tui("\033[<0;10;4M", NULL);
	g_assert_true(selected(clicked, "Quiet Hills"));
	page = tui("jo", NULL);
	g_assert_true(has_line(page, "Profiles"));
	g_assert_true(has_line(page, "Recent sessions"));
	help = tui("?", NULL);
	g_assert_true(has_line(help, "launch-item"));
	g_assert_true(has_line(help, "describe-bindings"));
}

/* the emacs profile: C-n moves, a letter starts a search, M-x reads a command */
static void
test_emacs_profile(void)
{
	g_autofree gchar *config = g_build_filename(test_dir, "emacs.yaml", NULL);
	g_autofree gchar *moved = NULL;
	g_autofree gchar *typed = NULL;
	g_autofree gchar *mx = NULL;

	if (!setup())
		return;
	g_assert_true(g_file_set_contents(config, "keys:\n  profile: emacs\n", -1, NULL));
	moved = tui("\016", config);
	g_assert_true(selected(moved, "Quiet Hills"));
	typed = tui("qui", config);
	g_assert_true(has_line(typed, "/qui█"));
	g_assert_true(has_line(typed, "1 item"));
	mx = tui("\033xfind", config);
	g_assert_true(has_line(mx, "M-x find█"));
}

/* m marks rows (for backup-saves / restore-saves); the detail shows compatibility */
static void
test_marks_and_compat(void)
{
	g_autofree gchar *marked = NULL;
	g_autofree gchar *compat = NULL;
	g_autofree gchar *row = NULL;
	g_autofree gchar *a = NULL;
	g_autofree gchar *b = NULL;

	if (!setup())
		return;
	/* m marks Echo Tool and moves on to Quiet Hills */
	marked = tui("m", NULL);
	row = line_with(marked, "Echo Tool");
	g_assert_nonnull(row);
	g_assert_true(g_str_has_prefix(row, "+"));
	g_assert_true(selected(marked, "Quiet Hills"));

	a = cli("meta", "Quiet Hills", "protondb_tier", "platinum", NULL);
	b = cli("meta", "Quiet Hills", "frame_compat", "verified", NULL);
	compat = tui("j", NULL);
	g_assert_true(has_line(compat, "ProtonDB platinum · Frame ✓"));
}

/* without a terminal and a snapshot it refuses */
static void
test_needs_terminal(void)
{
	const gchar *argv[5];
	g_autofree gchar *err = NULL;

	if (!setup())
		return;
	argv[0] = g_getenv("LAUNCH_TEST_BIN");
	argv[1] = "--no-c-config";
	argv[2] = "--frontend";
	argv[3] = "tui";
	argv[4] = NULL;
	g_assert_cmpint(launch_test_run(argv, NULL, &err), !=, 0);
	g_assert_nonnull(strstr(err, "terminal"));
}

int
main(
	int    argc,
	char **argv
){
	gint status;

	g_test_init(&argc, &argv, NULL);
	if (g_getenv("LAUNCH_TEST_BIN") != NULL)
	{
		g_autofree gchar *a = NULL;
		g_autofree gchar *b = NULL;
		g_autofree gchar *c = NULL;
		g_autofree gchar *d = NULL;

		test_dir = launch_test_tmpdir();
		a = cli("add", "/bin/true", "--title", "Quiet Hills", "--kind", "game", NULL);
		b = cli("add", "/bin/sh", "--title", "Tide Runner", "--kind", "game", NULL);
		c = cli("add", "/bin/echo", "--title", "Echo Tool", "--kind", "tool", NULL);
		d = cli("tag", "Quiet Hills", "cozy", NULL);
	}
	g_test_add_func("/tui/frame", test_frame);
	g_test_add_func("/tui/navigation", test_navigation);
	g_test_add_func("/tui/search", test_search);
	g_test_add_func("/tui/minibuffer", test_minibuffer);
	g_test_add_func("/tui/which-key", test_which_key);
	g_test_add_func("/tui/mouse-and-page", test_mouse_and_page);
	g_test_add_func("/tui/emacs-profile", test_emacs_profile);
	g_test_add_func("/tui/marks-and-compat", test_marks_and_compat);
	g_test_add_func("/tui/needs-terminal", test_needs_terminal);
	status = g_test_run();
	if (test_dir != NULL)
		launch_test_rmdir(test_dir);
	g_free(test_dir);
	return status;
}
