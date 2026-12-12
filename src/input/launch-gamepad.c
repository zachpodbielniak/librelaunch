/* launch-gamepad.c - game controllers as named buttons and commands
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Reads Linux evdev devices (/dev/input/event*) that have gamepad
 * buttons, without libmanette or SDL: one fd source per device on the
 * thread-default main context.  Raw events become named buttons
 * ("south", "dpad-left", ...): the d-pad, the hat and the left stick all
 * produce dpad-* (a stick past `gamepad.deadzone` counts, with hysteresis
 * so it does not chatter), and a held direction repeats like a key.
 *
 * Each button maps to a command name of the frontend's LaunchCommands
 * registry (the same names keys and M-x run): built-in defaults, then
 * `gamepad.bindings` ("west = tag-item", "west = none").  The object only
 * says which command; the frontend decides whether to run it (the GTK
 * window ignores the pad while it is not focused, so a game being played
 * never drives the launcher).
 *
 * Devices appear and disappear at run time: /dev/input is watched, and a
 * device whose read fails with ENODEV is dropped.
 */

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/input.h>
#include <glib-unix.h>
#include <gio/gio.h>

#include "librelaunch.h"

/* the default repeat of a held direction, like a keyboard's */
#define REPEAT_DELAY_MS    (380)
#define REPEAT_INTERVAL_MS (120)

/* a device node takes a moment to get its permissions after it appears */
#define HOTPLUG_DELAY_MS   (600)

#define BITS_PER_LONG      (sizeof(unsigned long) * 8)
#define NLONGS(n)          (((n) + BITS_PER_LONG - 1) / BITS_PER_LONG)

typedef struct
{
	guint16      code;
	const gchar *name;
} ButtonName;

static const ButtonName button_names[] = {
	{ BTN_SOUTH, "south" },
	{ BTN_EAST, "east" },
	{ BTN_NORTH, "north" },
	{ BTN_WEST, "west" },
	{ BTN_TL, "l1" },
	{ BTN_TR, "r1" },
	{ BTN_TL2, "l2" },
	{ BTN_TR2, "r2" },
	{ BTN_SELECT, "select" },
	{ BTN_START, "start" },
	{ BTN_MODE, "mode" },
	{ BTN_THUMBL, "thumbl" },
	{ BTN_THUMBR, "thumbr" },
	{ BTN_DPAD_UP, "dpad-up" },
	{ BTN_DPAD_DOWN, "dpad-down" },
	{ BTN_DPAD_LEFT, "dpad-left" },
	{ BTN_DPAD_RIGHT, "dpad-right" }
};

/* what each button does with no gamepad.bindings */
static const gchar * const default_bindings[] = {
	"south = launch-item",
	"east = go-back",
	"north = open-item",
	"west = toggle-favorite",
	"l1 = previous-view",
	"r1 = next-view",
	"l2 = zoom-out",
	"r2 = zoom-in",
	"select = toggle-sidebar",
	"start = execute-command",
	"mode = toggle-couch-mode",
	"thumbl = show-continue",
	"thumbr = stop-session",
	"dpad-up = item-up",
	"dpad-down = item-down",
	"dpad-left = item-left",
	"dpad-right = item-right",
	NULL
};

static const gchar * const all_buttons[] = {
	"south", "east", "north", "west", "l1", "r1", "l2", "r2", "select", "start", "mode", "thumbl", "thumbr",
	"dpad-up", "dpad-down", "dpad-left", "dpad-right", NULL
};

typedef struct
{
	LaunchGamepad *owner;
	gint           fd;
	gchar         *name;
	gchar         *path;       /* NULL for an fd given by the caller */
	guint          source;
	GByteArray    *pending;    /* a partly read event */
	gint           axis_min[2];
	gint           axis_max[2];
	gint           stick[2];   /* -1, 0, 1 on x and y */
	gint           hat[2];
} Device;

struct _LaunchGamepad
{
	GObject        parent_instance;

	GPtrArray     *devices;      /* Device */
	GHashTable    *bindings;     /* button -> command */
	GFileMonitor  *monitor;
	gint           deadzone;
	guint          repeat_delay;
	guint          repeat_interval;
	gchar         *held;         /* the direction repeating */
	guint          repeat_source;
	gboolean       repeat_fast;  /* past the first repeat */
};

G_DEFINE_FINAL_TYPE(LaunchGamepad, launch_gamepad, G_TYPE_OBJECT)

enum
{
	SIGNAL_BUTTON_PRESSED,
	SIGNAL_COMMAND,
	SIGNAL_DEVICES_CHANGED,
	N_SIGNALS
};

static guint signals[N_SIGNALS];

/* -- bindings --------------------------------------------------------------- */

/* "BUTTON = command" into the table; malformed lines and unknown buttons are skipped */
static void
add_bindings(
	GHashTable          *table,
	const gchar * const *lines
){
	guint i;

	for (i = 0; lines != NULL && lines[i] != NULL; i++)
	{
		g_auto(GStrv) parts = g_strsplit(lines[i], "=", 2);
		gchar *button;
		gchar *command;

		if (parts[0] == NULL || parts[1] == NULL)
		{
			g_warning("gamepad.bindings: \"%s\" is not \"BUTTON = command\"", lines[i]);
			continue;
		}
		button = g_strstrip(parts[0]);
		command = g_strstrip(parts[1]);
		if (!g_strv_contains(all_buttons, button) || *command == '\0')
		{
			g_warning("gamepad.bindings: unknown button \"%s\"", button);
			continue;
		}
		g_hash_table_replace(table, g_strdup(button), g_strdup(command));
	}
}

/**
 * launch_gamepad_set_bindings:
 * @self: a #LaunchGamepad
 * @bindings: (nullable) (array zero-terminated=1): "BUTTON = command"
 *   lines over the defaults (`gamepad.bindings`); "BUTTON = none" unbinds
 */
void
launch_gamepad_set_bindings(
	LaunchGamepad       *self,
	const gchar * const *bindings
){
	g_return_if_fail(LAUNCH_IS_GAMEPAD(self));
	g_hash_table_remove_all(self->bindings);
	add_bindings(self->bindings, default_bindings);
	add_bindings(self->bindings, bindings);
}

/**
 * launch_gamepad_get_command:
 * @self: a #LaunchGamepad
 * @button: a button name
 *
 * Returns: (nullable): the command @button runs, or %NULL when unbound
 */
const gchar *
launch_gamepad_get_command(
	LaunchGamepad *self,
	const gchar   *button
){
	const gchar *command;

	g_return_val_if_fail(LAUNCH_IS_GAMEPAD(self), NULL);
	command = g_hash_table_lookup(self->bindings, button);
	return command != NULL && g_strcmp0(command, "none") != 0 ? command : NULL;
}

/**
 * launch_gamepad_list_buttons:
 *
 * Returns: (transfer none) (array zero-terminated=1): every button name
 */
const gchar * const *
launch_gamepad_list_buttons(void)
{
	return all_buttons;
}

/* -- pressing ------------------------------------------------------------- */

static void
press(
	LaunchGamepad *self,
	const gchar   *button
){
	const gchar *command;

	g_signal_emit(self, signals[SIGNAL_BUTTON_PRESSED], 0, button);
	command = launch_gamepad_get_command(self, button);
	if (command != NULL)
		g_signal_emit(self, signals[SIGNAL_COMMAND], 0, command, button);
}

static gboolean
on_repeat(
	gpointer user_data
){
	LaunchGamepad *self = user_data;

	if (self->held == NULL)
	{
		self->repeat_source = 0;
		return G_SOURCE_REMOVE;
	}
	press(self, self->held);
	/* after the first repeat, the faster interval */
	if (!self->repeat_fast && self->repeat_interval > 0)
	{
		self->repeat_fast = TRUE;
		self->repeat_source = g_timeout_add(self->repeat_interval, on_repeat, self);
		return G_SOURCE_REMOVE;
	}
	return G_SOURCE_CONTINUE;
}

/* a direction goes down (repeats while held) or up */
static void
direction(
	LaunchGamepad *self,
	const gchar   *button,
	gboolean       down
){
	if (down)
	{
		g_clear_handle_id(&self->repeat_source, g_source_remove);
		g_free(self->held);
		self->held = g_strdup(button);
		self->repeat_fast = FALSE;
		press(self, button);
		if (self->repeat_delay > 0)
			self->repeat_source = g_timeout_add(self->repeat_delay, on_repeat, self);
	}
	else if (g_strcmp0(self->held, button) == 0)
	{
		g_clear_handle_id(&self->repeat_source, g_source_remove);
		g_clear_pointer(&self->held, g_free);
	}
}

/* one axis of the stick or hat moved to -1, 0 or 1 */
static void
axis_to(
	LaunchGamepad *self,
	gint          *state,
	gint           value,
	gboolean       vertical
){
	const gchar *negative = vertical ? "dpad-up" : "dpad-left";
	const gchar *positive = vertical ? "dpad-down" : "dpad-right";

	if (*state == value)
		return;
	if (*state != 0)
		direction(self, *state < 0 ? negative : positive, FALSE);
	*state = value;
	if (value != 0)
		direction(self, value < 0 ? negative : positive, TRUE);
}

/* a stick position into -1, 0 or 1 with hysteresis */
static gint
stick_value(
	LaunchGamepad *self,
	Device        *device,
	gint           axis,
	gint           raw
){
	gint64 min = device->axis_min[axis];
	gint64 max = device->axis_max[axis];
	gint64 half = (max - min) / 2;
	gint64 offset = (gint64)raw - (min + half);
	gint64 press_at = half * self->deadzone / 100;
	gint64 release_at = press_at / 2;

	if (half <= 0)
		return 0;
	if (offset > press_at)
		return 1;
	if (offset < -press_at)
		return -1;
	if (offset > -release_at && offset < release_at)
		return 0;
	return device->stick[axis];
}

static void
handle_event(
	Device                   *device,
	const struct input_event *event
){
	LaunchGamepad *self = device->owner;
	guint i;

	if (event->type == EV_KEY)
	{
		for (i = 0; i < G_N_ELEMENTS(button_names); i++)
		{
			const gchar *name = button_names[i].name;

			if (button_names[i].code != event->code)
				continue;
			if (g_str_has_prefix(name, "dpad-"))
			{
				if (event->value != 2)
					direction(self, name, event->value == 1);
			}
			else if (event->value == 1)
				press(self, name);
			return;
		}
	}
	else if (event->type == EV_ABS)
	{
		switch (event->code)
		{
		case ABS_HAT0X:
			axis_to(self, &device->hat[0], CLAMP(event->value, -1, 1), FALSE);
			break;
		case ABS_HAT0Y:
			axis_to(self, &device->hat[1], CLAMP(event->value, -1, 1), TRUE);
			break;
		case ABS_X:
			axis_to(self, &device->stick[0], stick_value(self, device, 0, event->value), FALSE);
			break;
		case ABS_Y:
			axis_to(self, &device->stick[1], stick_value(self, device, 1, event->value), TRUE);
			break;
		default:
			break;
		}
	}
}

/* -- devices -------------------------------------------------------------- */

static void
device_free(
	gpointer data
){
	Device *device = data;

	g_clear_handle_id(&device->source, g_source_remove);
	if (device->fd >= 0)
		close(device->fd);
	g_byte_array_unref(device->pending);
	g_free(device->name);
	g_free(device->path);
	g_free(device);
}

static void
drop_device(
	LaunchGamepad *self,
	Device        *device
){
	g_debug("gamepad: %s gone", device->name);
	device->source = 0;  /* returning G_SOURCE_REMOVE removes it */
	g_ptr_array_remove(self->devices, device);
	g_signal_emit(self, signals[SIGNAL_DEVICES_CHANGED], 0);
}

static gboolean
on_readable(
	gint         fd,
	GIOCondition condition,
	gpointer     user_data
){
	Device *device = user_data;
	g_autoptr(LaunchGamepad) self = g_object_ref(device->owner);
	guint8 buffer[sizeof(struct input_event) * 32];
	gssize got;

	if ((condition & (G_IO_ERR | G_IO_HUP)) != 0 && (condition & G_IO_IN) == 0)
	{
		drop_device(self, device);
		return G_SOURCE_REMOVE;
	}
	got = read(fd, buffer, sizeof(buffer));
	if (got < 0 && (errno == EAGAIN || errno == EINTR))
		return G_SOURCE_CONTINUE;
	if (got <= 0)
	{
		drop_device(self, device);
		return G_SOURCE_REMOVE;
	}
	/* whole events only: keep a partial one for the next read */
	g_byte_array_append(device->pending, buffer, (guint)got);
	while (device->pending->len >= sizeof(struct input_event))
	{
		struct input_event event;

		memcpy(&event, device->pending->data, sizeof(event));
		g_byte_array_remove_range(device->pending, 0, sizeof(event));
		handle_event(device, &event);
		/* a handler may have stopped the gamepad, freeing @device */
		if (!g_ptr_array_find(self->devices, device, NULL))
			return G_SOURCE_REMOVE;
	}
	return G_SOURCE_CONTINUE;
}

static Device *
add_device(
	LaunchGamepad *self,
	gint           fd,
	const gchar   *name,
	const gchar   *path
){
	Device *device = g_new0(Device, 1);
	guint i;

	device->owner = self;
	device->fd = fd;
	device->name = g_strdup(name);
	device->path = g_strdup(path);
	device->pending = g_byte_array_new();
	/* an fd that is not an evdev node (tests) gets the usual 16-bit range */
	for (i = 0; i < 2; i++)
	{
		struct input_absinfo info;

		memset(&info, 0, sizeof(info));
		if (ioctl(fd, EVIOCGABS(i == 0 ? ABS_X : ABS_Y), &info) == 0 && info.maximum > info.minimum)
		{
			device->axis_min[i] = info.minimum;
			device->axis_max[i] = info.maximum;
		}
		else
		{
			device->axis_min[i] = -32768;
			device->axis_max[i] = 32767;
		}
	}
	device->source = g_unix_fd_add(fd, G_IO_IN | G_IO_ERR | G_IO_HUP, on_readable, device);
	g_ptr_array_add(self->devices, device);
	g_debug("gamepad: %s (%s)", name, path != NULL ? path : "fd");
	g_signal_emit(self, signals[SIGNAL_DEVICES_CHANGED], 0);
	return device;
}

static gboolean
has_device(
	LaunchGamepad *self,
	const gchar   *path
){
	guint i;

	for (i = 0; i < self->devices->len; i++)
	{
		Device *device = g_ptr_array_index(self->devices, i);

		if (g_strcmp0(device->path, path) == 0)
			return TRUE;
	}
	return FALSE;
}

/* opens @path when it is a gamepad (it has the south button) */
static gboolean
try_open(
	LaunchGamepad *self,
	const gchar   *path
){
	unsigned long keys[NLONGS(KEY_CNT)];
	gchar name[256];
	gint fd;

	if (has_device(self, path))
		return FALSE;
	fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return FALSE;
	memset(keys, 0, sizeof(keys));
	if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys) < 0 ||
	    (keys[BTN_SOUTH / BITS_PER_LONG] & (1UL << (BTN_SOUTH % BITS_PER_LONG))) == 0)
	{
		close(fd);
		return FALSE;
	}
	memset(name, 0, sizeof(name));
	if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) < 0)
		g_strlcpy(name, "gamepad", sizeof(name));
	add_device(self, fd, name, path);
	return TRUE;
}

typedef struct
{
	LaunchGamepad *self;
	gchar         *path;
} Pending;

static void
pending_free(
	gpointer data
){
	Pending *pending = data;

	g_object_unref(pending->self);
	g_free(pending->path);
	g_free(pending);
}

static gboolean
on_hotplug_settled(
	gpointer user_data
){
	Pending *pending = user_data;

	if (pending->self->monitor != NULL)
		try_open(pending->self, pending->path);
	return G_SOURCE_REMOVE;
}

static void
on_input_dir_changed(
	GFileMonitor      *monitor,
	GFile             *file,
	GFile             *other,
	GFileMonitorEvent  event,
	gpointer           user_data
){
	LaunchGamepad *self = user_data;
	g_autofree gchar *base = g_file_get_basename(file);
	Pending *pending;

	(void)monitor;
	(void)other;
	if (event != G_FILE_MONITOR_EVENT_CREATED || !g_str_has_prefix(base, "event"))
		return;
	pending = g_new0(Pending, 1);
	pending->self = g_object_ref(self);
	pending->path = g_file_get_path(file);
	g_timeout_add_full(G_PRIORITY_DEFAULT, HOTPLUG_DELAY_MS, on_hotplug_settled, pending, pending_free);
}

/**
 * launch_gamepad_start:
 * @self: a #LaunchGamepad
 * @error: return location for a #GError
 *
 * Opens every gamepad in /dev/input (the ones this user may read; game
 * controllers normally are) and follows new ones.
 *
 * Returns: the number of gamepads open; 0 with @error set when
 *   /dev/input cannot be read
 */
guint
launch_gamepad_start(
	LaunchGamepad  *self,
	GError        **error
){
	g_autoptr(GDir) dir = NULL;
	g_autoptr(GFile) input = NULL;
	const gchar *name;

	g_return_val_if_fail(LAUNCH_IS_GAMEPAD(self), 0);
	dir = g_dir_open("/dev/input", 0, NULL);
	if (dir == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "/dev/input cannot be read");
		return 0;
	}
	while ((name = g_dir_read_name(dir)) != NULL)
	{
		g_autofree gchar *path = NULL;

		if (!g_str_has_prefix(name, "event"))
			continue;
		path = g_build_filename("/dev/input", name, NULL);
		try_open(self, path);
	}
	if (self->monitor == NULL)
	{
		input = g_file_new_for_path("/dev/input");
		self->monitor = g_file_monitor_directory(input, G_FILE_MONITOR_NONE, NULL, NULL);
		if (self->monitor != NULL)
			g_signal_connect(self->monitor, "changed", G_CALLBACK(on_input_dir_changed), self);
	}
	return self->devices->len;
}

/**
 * launch_gamepad_stop:
 * @self: a #LaunchGamepad
 *
 * Closes every device and stops following new ones.
 */
void
launch_gamepad_stop(
	LaunchGamepad *self
){
	g_return_if_fail(LAUNCH_IS_GAMEPAD(self));
	if (self->monitor != NULL)
	{
		g_signal_handlers_disconnect_by_data(self->monitor, self);
		g_file_monitor_cancel(self->monitor);
		g_clear_object(&self->monitor);
	}
	g_clear_handle_id(&self->repeat_source, g_source_remove);
	g_clear_pointer(&self->held, g_free);
	if (self->devices->len > 0)
	{
		g_ptr_array_set_size(self->devices, 0);
		g_signal_emit(self, signals[SIGNAL_DEVICES_CHANGED], 0);
	}
}

/**
 * launch_gamepad_add_fd:
 * @self: a #LaunchGamepad
 * @fd: a file descriptor that delivers `struct input_event` records (an
 *   evdev node, a uinput device, a pipe in tests); @self owns it from now
 * @name: a name for it
 *
 * Reads events from @fd like from a gamepad found by
 * launch_gamepad_start().  @fd is made non-blocking and closed with the
 * device.
 *
 * Returns: %TRUE when added
 */
gboolean
launch_gamepad_add_fd(
	LaunchGamepad *self,
	gint           fd,
	const gchar   *name
){
	g_return_val_if_fail(LAUNCH_IS_GAMEPAD(self), FALSE);
	g_return_val_if_fail(fd >= 0, FALSE);
	if (!g_unix_set_fd_nonblocking(fd, TRUE, NULL))
		return FALSE;
	add_device(self, fd, name != NULL ? name : "gamepad", NULL);
	return TRUE;
}

/**
 * launch_gamepad_get_n_devices:
 * @self: a #LaunchGamepad
 *
 * Returns: how many gamepads are open
 */
guint
launch_gamepad_get_n_devices(
	LaunchGamepad *self
){
	g_return_val_if_fail(LAUNCH_IS_GAMEPAD(self), 0);
	return self->devices->len;
}

/**
 * launch_gamepad_set_deadzone:
 * @self: a #LaunchGamepad
 * @percent: stick travel (10-90) that counts as a direction
 */
void
launch_gamepad_set_deadzone(
	LaunchGamepad *self,
	gint           percent
){
	g_return_if_fail(LAUNCH_IS_GAMEPAD(self));
	self->deadzone = CLAMP(percent, 10, 90);
}

/**
 * launch_gamepad_set_repeat:
 * @self: a #LaunchGamepad
 * @delay_ms: how long a direction is held before it repeats; 0 never
 * @interval_ms: the repeat interval after that
 */
void
launch_gamepad_set_repeat(
	LaunchGamepad *self,
	guint          delay_ms,
	guint          interval_ms
){
	g_return_if_fail(LAUNCH_IS_GAMEPAD(self));
	self->repeat_delay = delay_ms;
	self->repeat_interval = interval_ms;
}

/* -- GObject -------------------------------------------------------------- */

static void
launch_gamepad_dispose(
	GObject *object
){
	LaunchGamepad *self = LAUNCH_GAMEPAD(object);

	if (self->devices != NULL)
		launch_gamepad_stop(self);
	G_OBJECT_CLASS(launch_gamepad_parent_class)->dispose(object);
}

static void
launch_gamepad_finalize(
	GObject *object
){
	LaunchGamepad *self = LAUNCH_GAMEPAD(object);

	g_ptr_array_unref(self->devices);
	g_hash_table_unref(self->bindings);
	G_OBJECT_CLASS(launch_gamepad_parent_class)->finalize(object);
}

static void
launch_gamepad_class_init(
	LaunchGamepadClass *klass
){
	GObjectClass *object_class = G_OBJECT_CLASS(klass);

	object_class->dispose = launch_gamepad_dispose;
	object_class->finalize = launch_gamepad_finalize;

	/**
	 * LaunchGamepad::button-pressed:
	 * @self: the gamepad
	 * @button: the button name ("south", "dpad-left", ...); held
	 *   directions repeat
	 */
	signals[SIGNAL_BUTTON_PRESSED] = g_signal_new("button-pressed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0,
	                                              NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_STRING);

	/**
	 * LaunchGamepad::command:
	 * @self: the gamepad
	 * @command: the command the button is bound to
	 * @button: the button
	 */
	signals[SIGNAL_COMMAND] = g_signal_new("command", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL,
	                                       NULL, G_TYPE_NONE, 2, G_TYPE_STRING, G_TYPE_STRING);

	/**
	 * LaunchGamepad::devices-changed:
	 * @self: the gamepad
	 *
	 * A gamepad was connected or disconnected.
	 */
	signals[SIGNAL_DEVICES_CHANGED] = g_signal_new("devices-changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST,
	                                               0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
launch_gamepad_init(
	LaunchGamepad *self
){
	self->devices = g_ptr_array_new_with_free_func(device_free);
	self->bindings = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	self->deadzone = 50;
	self->repeat_delay = REPEAT_DELAY_MS;
	self->repeat_interval = REPEAT_INTERVAL_MS;
	add_bindings(self->bindings, default_bindings);
}

/**
 * launch_gamepad_new:
 *
 * A gamepad reader with the default bindings and no devices: call
 * launch_gamepad_start() to open the system's.
 *
 * Returns: (transfer full): a new #LaunchGamepad
 */
LaunchGamepad *
launch_gamepad_new(void)
{
	return g_object_new(LAUNCH_TYPE_GAMEPAD, NULL);
}
