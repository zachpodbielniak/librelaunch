/* launch-session.c - one running (or finished) launch
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "librelaunch.h"
#include "launch/launch-session-private.h"

G_DEFINE_ENUM_TYPE(LaunchSessionState, launch_session_state,
	G_DEFINE_ENUM_VALUE(LAUNCH_SESSION_RUNNING, "running"),
	G_DEFINE_ENUM_VALUE(LAUNCH_SESSION_EXITED, "exited"))

/**
 * LaunchSession:
 *
 * A launch made by #LaunchService: the item, the profile, the exact
 * command, the process and (with systemd) the scope unit holding every
 * process it started.  Its state and exit status change when it ends;
 * #LaunchSession::exited fires then.
 */
G_DEFINE_FINAL_TYPE(LaunchSession, launch_session, G_TYPE_OBJECT)

enum
{
	PROP_0,
	PROP_STATE,
	PROP_EXIT_STATUS,
	PROP_ENDED,
	N_PROPS
};

static GParamSpec *props[N_PROPS];

enum
{
	SIGNAL_EXITED,
	N_SIGNALS
};

static guint signals[N_SIGNALS];

static void
launch_session_dispose(
	GObject *object
){
	LaunchSession *self;

	self = LAUNCH_SESSION(object);
	g_clear_handle_id(&self->kill_timeout, g_source_remove);
	g_clear_object(&self->subprocess);
	g_clear_object(&self->item);
	g_clear_pointer(&self->command, launch_command_unref);
	G_OBJECT_CLASS(launch_session_parent_class)->dispose(object);
}

static void
launch_session_finalize(
	GObject *object
){
	LaunchSession *self;

	self = LAUNCH_SESSION(object);
	g_free(self->profile_id);
	g_free(self->scope);
	g_free(self->log_path);
	g_clear_pointer(&self->external_pids, g_array_unref);
	g_free(self->post_exit);
	G_OBJECT_CLASS(launch_session_parent_class)->finalize(object);
}

static void
launch_session_get_property(
	GObject    *object,
	guint       prop_id,
	GValue     *value,
	GParamSpec *pspec
){
	LaunchSession *self;

	self = LAUNCH_SESSION(object);
	switch (prop_id)
	{
	case PROP_STATE:       g_value_set_enum(value, self->state); break;
	case PROP_EXIT_STATUS: g_value_set_int(value, self->exit_status); break;
	case PROP_ENDED:       g_value_set_int64(value, self->ended); break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
	}
}

static void
launch_session_class_init(
	LaunchSessionClass *klass
){
	GObjectClass *object_class;
	const GParamFlags ro = G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS;

	object_class = G_OBJECT_CLASS(klass);
	object_class->dispose = launch_session_dispose;
	object_class->finalize = launch_session_finalize;
	object_class->get_property = launch_session_get_property;

	/**
	 * LaunchSession:state:
	 *
	 * Running or exited.
	 */
	props[PROP_STATE] = g_param_spec_enum("state", NULL, NULL, LAUNCH_TYPE_SESSION_STATE, LAUNCH_SESSION_RUNNING, ro);
	/**
	 * LaunchSession:exit-status:
	 *
	 * The exit status once exited (128 + N for death by signal N), -1
	 * before.
	 */
	props[PROP_EXIT_STATUS] = g_param_spec_int("exit-status", NULL, NULL, -1, G_MAXINT, -1, ro);
	/**
	 * LaunchSession:ended:
	 *
	 * When it exited, Unix seconds (0 while running).
	 */
	props[PROP_ENDED] = g_param_spec_int64("ended", NULL, NULL, 0, G_MAXINT64, 0, ro);
	g_object_class_install_properties(object_class, N_PROPS, props);

	/**
	 * LaunchSession::exited:
	 * @self: the session
	 *
	 * Emitted once, after the process exited and the session was
	 * recorded.
	 */
	signals[SIGNAL_EXITED] = g_signal_new("exited", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL,
	                                      NULL, G_TYPE_NONE, 0);
}

static void
launch_session_init(
	LaunchSession *self
){
	self->state = LAUNCH_SESSION_RUNNING;
	self->exit_status = -1;
}

/* -- library-private ---------------------------------------------------------- */

LaunchSession *
launch_session_new_running(
	LaunchItem    *item,
	const gchar   *profile_id,
	LaunchCommand *command,
	GSubprocess   *subprocess,
	const gchar   *scope,
	const gchar   *log_path
){
	LaunchSession *self;
	const gchar *identifier;

	self = g_object_new(LAUNCH_TYPE_SESSION, NULL);
	self->item = g_object_ref(item);
	self->profile_id = g_strdup(profile_id);
	self->command = launch_command_ref(command);
	self->subprocess = subprocess != NULL ? g_object_ref(subprocess) : NULL;
	self->scope = g_strdup(scope);
	self->log_path = g_strdup(log_path);
	self->started = g_get_real_time() / G_USEC_PER_SEC;
	self->started_monotonic = g_get_monotonic_time();
	identifier = subprocess != NULL ? g_subprocess_get_identifier(subprocess) : NULL;
	self->pid = identifier != NULL ? (gint)g_ascii_strtoll(identifier, NULL, 10) : 0;
	return self;
}

void
launch_session_mark_exited(
	LaunchSession *self,
	gint           exit_status
){
	if (self->state == LAUNCH_SESSION_EXITED)
		return;
	g_object_freeze_notify(G_OBJECT(self));
	self->state = LAUNCH_SESSION_EXITED;
	self->exit_status = exit_status;
	self->ended = g_get_real_time() / G_USEC_PER_SEC;
	g_clear_handle_id(&self->kill_timeout, g_source_remove);
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_STATE]);
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_EXIT_STATUS]);
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_ENDED]);
	g_object_thaw_notify(G_OBJECT(self));
	g_signal_emit(self, signals[SIGNAL_EXITED], 0);
}

/* -- public ------------------------------------------------------------------- */

/**
 * launch_session_get_id:
 * @self: a #LaunchSession
 *
 * Returns: the session's id in the library's history (0 if not recorded)
 */
gint64
launch_session_get_id(
	LaunchSession *self
){
	g_return_val_if_fail(LAUNCH_IS_SESSION(self), 0);
	return self->id;
}

/**
 * launch_session_get_item:
 * @self: a #LaunchSession
 *
 * Returns: (transfer none): the item launched
 */
LaunchItem *
launch_session_get_item(
	LaunchSession *self
){
	g_return_val_if_fail(LAUNCH_IS_SESSION(self), NULL);
	return self->item;
}

/**
 * launch_session_get_profile_id:
 * @self: a #LaunchSession
 *
 * Returns: (transfer none) (nullable): the profile used
 */
const gchar *
launch_session_get_profile_id(
	LaunchSession *self
){
	g_return_val_if_fail(LAUNCH_IS_SESSION(self), NULL);
	return self->profile_id;
}

/**
 * launch_session_get_command:
 * @self: a #LaunchSession
 *
 * Returns: (transfer none): the exact command that was run
 */
LaunchCommand *
launch_session_get_command(
	LaunchSession *self
){
	g_return_val_if_fail(LAUNCH_IS_SESSION(self), NULL);
	return self->command;
}

/**
 * launch_session_get_pid:
 * @self: a #LaunchSession
 *
 * Returns: the process id (0 if unknown)
 */
gint
launch_session_get_pid(
	LaunchSession *self
){
	g_return_val_if_fail(LAUNCH_IS_SESSION(self), 0);
	return self->pid;
}

/**
 * launch_session_get_scope:
 * @self: a #LaunchSession
 *
 * Returns: (transfer none) (nullable): the systemd scope unit
 */
const gchar *
launch_session_get_scope(
	LaunchSession *self
){
	g_return_val_if_fail(LAUNCH_IS_SESSION(self), NULL);
	return self->scope;
}

/**
 * launch_session_get_log_path:
 * @self: a #LaunchSession
 *
 * Returns: (transfer none) (nullable): the captured output
 */
const gchar *
launch_session_get_log_path(
	LaunchSession *self
){
	g_return_val_if_fail(LAUNCH_IS_SESSION(self), NULL);
	return self->log_path;
}

/**
 * launch_session_get_started:
 * @self: a #LaunchSession
 *
 * Returns: the start, Unix seconds
 */
gint64
launch_session_get_started(
	LaunchSession *self
){
	g_return_val_if_fail(LAUNCH_IS_SESSION(self), 0);
	return self->started;
}

/**
 * launch_session_get_ended:
 * @self: a #LaunchSession
 *
 * Returns: the end, Unix seconds (0 while running)
 */
gint64
launch_session_get_ended(
	LaunchSession *self
){
	g_return_val_if_fail(LAUNCH_IS_SESSION(self), 0);
	return self->ended;
}

/**
 * launch_session_get_state:
 * @self: a #LaunchSession
 *
 * Returns: running or exited
 */
LaunchSessionState
launch_session_get_state(
	LaunchSession *self
){
	g_return_val_if_fail(LAUNCH_IS_SESSION(self), LAUNCH_SESSION_EXITED);
	return self->state;
}

/**
 * launch_session_get_exit_status:
 * @self: a #LaunchSession
 *
 * Returns: the exit status, -1 while running
 */
gint
launch_session_get_exit_status(
	LaunchSession *self
){
	g_return_val_if_fail(LAUNCH_IS_SESSION(self), -1);
	return self->exit_status;
}

/**
 * launch_session_get_elapsed:
 * @self: a #LaunchSession
 *
 * Returns: seconds since the start (to the end once exited), for a live
 *   timer
 */
gint64
launch_session_get_elapsed(
	LaunchSession *self
){
	g_return_val_if_fail(LAUNCH_IS_SESSION(self), 0);
	if (self->state == LAUNCH_SESSION_EXITED)
		return MAX(self->ended - self->started, 0);
	return (g_get_monotonic_time() - self->started_monotonic) / G_USEC_PER_SEC;
}
