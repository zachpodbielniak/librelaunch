/* test-gamepad.c - evdev gamepad events into buttons and commands
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A pipe stands in for /dev/input/eventN: the tests write `struct
 * input_event` records into it and run the main context.  No real device
 * and no /dev/input access.
 */

#include <string.h>
#include <unistd.h>
#include <linux/input.h>

#include "launch-test-util.h"

typedef struct
{
	LaunchGamepad *gamepad;
	gint           writer;
	GPtrArray     *buttons;   /* names, in order */
	GPtrArray     *commands;  /* names, in order */
	guint          changes;
} Fixture;

static void
on_button(
	LaunchGamepad *gamepad,
	const gchar   *button,
	gpointer       user_data
){
	Fixture *f = user_data;

	(void)gamepad;
	g_ptr_array_add(f->buttons, g_strdup(button));
}

static void
on_command(
	LaunchGamepad *gamepad,
	const gchar   *command,
	const gchar   *button,
	gpointer       user_data
){
	Fixture *f = user_data;

	(void)gamepad;
	(void)button;
	g_ptr_array_add(f->commands, g_strdup(command));
}

static void
on_devices(
	LaunchGamepad *gamepad,
	gpointer       user_data
){
	Fixture *f = user_data;

	(void)gamepad;
	f->changes++;
}

static void
fixture_setup(
	Fixture       *f,
	gconstpointer  data
){
	gint fds[2];

	(void)data;
	g_assert_cmpint(pipe(fds), ==, 0);
	f->gamepad = launch_gamepad_new();
	f->buttons = g_ptr_array_new_with_free_func(g_free);
	f->commands = g_ptr_array_new_with_free_func(g_free);
	g_signal_connect(f->gamepad, "button-pressed", G_CALLBACK(on_button), f);
	g_signal_connect(f->gamepad, "command", G_CALLBACK(on_command), f);
	g_signal_connect(f->gamepad, "devices-changed", G_CALLBACK(on_devices), f);
	g_assert_true(launch_gamepad_add_fd(f->gamepad, fds[0], "test pad"));
	f->writer = fds[1];
}

static void
fixture_teardown(
	Fixture       *f,
	gconstpointer  data
){
	(void)data;
	if (f->writer >= 0)
		close(f->writer);
	g_clear_object(&f->gamepad);
	g_ptr_array_unref(f->buttons);
	g_ptr_array_unref(f->commands);
}

/* writes one event and a SYN_REPORT, then lets the main context read them */
static void
send_event(
	Fixture *f,
	guint16  type,
	guint16  code,
	gint32   value
){
	struct input_event events[2];
	gint i;

	memset(events, 0, sizeof(events));
	events[0].type = type;
	events[0].code = code;
	events[0].value = value;
	events[1].type = EV_SYN;
	events[1].code = SYN_REPORT;
	g_assert_cmpint(write(f->writer, events, sizeof(events)), ==, (gint)sizeof(events));
	for (i = 0; i < 20 && g_main_context_iteration(NULL, FALSE); i++)
		;
}

static void
press(
	Fixture *f,
	guint16  code
){
	send_event(f, EV_KEY, code, 1);
	send_event(f, EV_KEY, code, 0);
}

static void
assert_names(
	GPtrArray   *got,
	const gchar *expected
){
	g_autoptr(GString) joined = g_string_new(NULL);
	guint i;

	for (i = 0; i < got->len; i++)
	{
		if (i > 0)
			g_string_append_c(joined, ' ');
		g_string_append(joined, g_ptr_array_index(got, i));
	}
	g_assert_cmpstr(joined->str, ==, expected);
}

/* face buttons, releases ignored, the default commands */
static void
test_buttons(
	Fixture       *f,
	gconstpointer  data
){
	(void)data;
	g_assert_cmpuint(launch_gamepad_get_n_devices(f->gamepad), ==, 1);
	press(f, BTN_SOUTH);
	press(f, BTN_EAST);
	press(f, BTN_START);
	press(f, BTN_MODE);
	assert_names(f->buttons, "south east start mode");
	assert_names(f->commands, "launch-item go-back execute-command toggle-couch-mode");

	/* a key a gamepad does not have is not a button */
	press(f, KEY_A);
	g_assert_cmpuint(f->buttons->len, ==, 4);
	g_assert_true(g_strv_contains(launch_gamepad_list_buttons(), "dpad-left"));
}

/* gamepad.bindings over the defaults; none unbinds; bad lines warn */
static void
test_bindings(
	Fixture       *f,
	gconstpointer  data
){
	const gchar *bindings[] = { "west = tag-item", "south=none", "nonsense", "paddle1 = quit", NULL };

	(void)data;
	g_test_expect_message("Launch", G_LOG_LEVEL_WARNING, "*\"nonsense\" is not*");
	g_test_expect_message("Launch", G_LOG_LEVEL_WARNING, "*unknown button \"paddle1\"*");
	launch_gamepad_set_bindings(f->gamepad, bindings);
	g_test_assert_expected_messages();
	g_assert_cmpstr(launch_gamepad_get_command(f->gamepad, "west"), ==, "tag-item");
	g_assert_null(launch_gamepad_get_command(f->gamepad, "south"));
	g_assert_cmpstr(launch_gamepad_get_command(f->gamepad, "east"), ==, "go-back");

	press(f, BTN_SOUTH);
	press(f, BTN_WEST);
	assert_names(f->buttons, "south west");
	assert_names(f->commands, "tag-item");

	/* back to the defaults */
	launch_gamepad_set_bindings(f->gamepad, NULL);
	g_assert_cmpstr(launch_gamepad_get_command(f->gamepad, "south"), ==, "launch-item");
}

/* the hat and the left stick are the d-pad; the stick has hysteresis */
static void
test_directions(
	Fixture       *f,
	gconstpointer  data
){
	(void)data;
	launch_gamepad_set_repeat(f->gamepad, 0, 0);
	send_event(f, EV_ABS, ABS_HAT0X, -1);
	send_event(f, EV_ABS, ABS_HAT0X, 0);
	send_event(f, EV_ABS, ABS_HAT0Y, 1);
	send_event(f, EV_ABS, ABS_HAT0Y, 0);
	press(f, BTN_DPAD_UP);
	assert_names(f->buttons, "dpad-left dpad-down dpad-up");
	g_ptr_array_set_size(f->buttons, 0);
	g_ptr_array_set_size(f->commands, 0);

	/* deadzone 50%: 20000 of 32767 counts, 10000 does not */
	send_event(f, EV_ABS, ABS_X, 10000);
	g_assert_cmpuint(f->buttons->len, ==, 0);
	send_event(f, EV_ABS, ABS_X, 20000);
	/* wobbling between the release and press points stays pressed */
	send_event(f, EV_ABS, ABS_X, 12000);
	send_event(f, EV_ABS, ABS_X, 20000);
	g_assert_cmpuint(f->buttons->len, ==, 1);
	/* back to the middle releases; the other way presses the opposite */
	send_event(f, EV_ABS, ABS_X, 0);
	send_event(f, EV_ABS, ABS_X, -30000);
	send_event(f, EV_ABS, ABS_Y, -30000);
	assert_names(f->buttons, "dpad-right dpad-left dpad-up");
	assert_names(f->commands, "item-right item-left item-up");

	/* a smaller deadzone counts the small push */
	g_ptr_array_set_size(f->buttons, 0);
	send_event(f, EV_ABS, ABS_X, 0);
	launch_gamepad_set_deadzone(f->gamepad, 20);
	send_event(f, EV_ABS, ABS_X, 10000);
	assert_names(f->buttons, "dpad-right");
}

static gboolean
on_quit_loop(
	gpointer user_data
){
	g_main_loop_quit(user_data);
	return G_SOURCE_REMOVE;
}

/* a held direction repeats until released */
static void
test_repeat(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
	guint held;

	(void)data;
	launch_gamepad_set_repeat(f->gamepad, 60, 20);
	send_event(f, EV_KEY, BTN_DPAD_DOWN, 1);
	g_timeout_add(250, on_quit_loop, loop);
	g_main_loop_run(loop);
	held = f->buttons->len;
	/* the press, the first repeat after 60 ms, then every 20 ms */
	g_assert_cmpuint(held, >=, 4);
	send_event(f, EV_KEY, BTN_DPAD_DOWN, 0);
	g_timeout_add(120, on_quit_loop, loop);
	g_main_loop_run(loop);
	g_assert_cmpuint(f->buttons->len, ==, held);
}

/* the device closing is a disconnect */
static void
test_disconnect(
	Fixture       *f,
	gconstpointer  data
){
	gint i;

	(void)data;
	f->changes = 0;
	close(f->writer);
	f->writer = -1;
	for (i = 0; i < 20 && launch_gamepad_get_n_devices(f->gamepad) > 0; i++)
		g_main_context_iteration(NULL, TRUE);
	g_assert_cmpuint(launch_gamepad_get_n_devices(f->gamepad), ==, 0);
	g_assert_cmpuint(f->changes, ==, 1);
}

/* a handler that stops the gamepad from inside an event is safe */
static void
on_command_stop(
	LaunchGamepad *gamepad,
	const gchar   *command,
	const gchar   *button,
	gpointer       user_data
){
	(void)command;
	(void)button;
	(void)user_data;
	launch_gamepad_stop(gamepad);
}

static void
test_stop_in_handler(
	Fixture       *f,
	gconstpointer  data
){
	struct input_event events[4];

	(void)data;
	g_signal_connect(f->gamepad, "command", G_CALLBACK(on_command_stop), NULL);
	memset(events, 0, sizeof(events));
	events[0].type = EV_KEY;
	events[0].code = BTN_SOUTH;
	events[0].value = 1;
	events[1].type = EV_KEY;
	events[1].code = BTN_EAST;
	events[1].value = 1;
	g_assert_cmpint(write(f->writer, events, sizeof(events)), ==, (gint)sizeof(events));
	while (g_main_context_iteration(NULL, FALSE))
		;
	g_assert_cmpuint(launch_gamepad_get_n_devices(f->gamepad), ==, 0);
	assert_names(f->buttons, "south");
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);
#define ADD(path, func) g_test_add(path, Fixture, NULL, fixture_setup, func, fixture_teardown)
	ADD("/gamepad/buttons", test_buttons);
	ADD("/gamepad/bindings", test_bindings);
	ADD("/gamepad/directions", test_directions);
	ADD("/gamepad/repeat", test_repeat);
	ADD("/gamepad/disconnect", test_disconnect);
	ADD("/gamepad/stop-in-handler", test_stop_in_handler);
#undef ADD
	return g_test_run();
}
