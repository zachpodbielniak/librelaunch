/* launch-media-player.c - follows mpv and reports playback to the server
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * mpv was started with --input-ipc-server=PATH.  The bridge connects to
 * that socket (retrying while mpv starts), observes `playlist-pos`,
 * `time-pos`, `pause` and `duration`, and turns what it sees into reports:
 *
 * - "started" when an entry of the playlist begins;
 * - "progress" every `media.report_seconds`, and at once on pause, resume
 *   and seek;
 * - "stopped" when the playlist moves on and when the session ends;
 * - watched, once an entry passes `media.watched_percent` of its length.
 *
 * Reports go to the backend on one worker thread, in order, so the main
 * context never waits for the server.  When the session ends the bridge
 * sends its last report, then emits ::finished.
 */

#include <string.h>
#include <gio/gunixsocketaddress.h>
#include "media/launch-media-private.h"

#define CONNECT_INTERVAL_MS (200)
#define CONNECT_ATTEMPTS    (150)

struct _LaunchMediaPlayer
{
	GObject              parent_instance;

	LaunchMediaPlayback *playback;
	gint                 report_seconds;
	gint                 watched_percent;
	GMainContext        *context;
	GCancellable        *cancellable;
	GSocketClient       *client;
	GSocketConnection   *connection;
	GDataInputStream    *input;
	guint                retry_id;
	gint                 attempts;
	GThreadPool         *pool;
	gint                 current;        /* playlist index playing, -1 before the first */
	gint64               position;       /* ms */
	gint64               duration;       /* ms */
	gboolean             paused;
	gint64               last_report;    /* monotonic */
	gboolean             force_report;
	gboolean             stopped_current;
	gboolean             seek_done;
	gboolean             finishing;
	GHashTable          *marked;         /* indexes marked watched, +1 */
};

enum
{
	SIGNAL_PROGRESS,
	SIGNAL_PLAYED,
	SIGNAL_FINISHED,
	N_SIGNALS
};

static guint signals[N_SIGNALS];

G_DEFINE_FINAL_TYPE(LaunchMediaPlayer, launch_media_player, G_TYPE_OBJECT)

/* one piece of work for the report thread */
typedef struct
{
	LaunchMediaPlayback *playback;
	LaunchMediaPlayer   *player;     /* only for the final task: ::finished */
	gint                 index;
	LaunchMediaReport    report;
	gint64               position;
	gboolean             paused;
	gboolean             mark_played;
	gboolean             final;
} ReportTask;

static void connect_now(LaunchMediaPlayer *self);

/* ::finished, on the player's own context (the last ref is released there) */
static gboolean
emit_finished(
	gpointer data
){
	LaunchMediaPlayer *self = data;

	g_signal_emit(self, signals[SIGNAL_FINISHED], 0);
	g_object_unref(self);
	return G_SOURCE_REMOVE;
}

/* the report thread: one task at a time, in the order pushed */
static void
report_thread(
	gpointer data,
	gpointer user_data
){
	ReportTask *task = data;
	g_autoptr(GError) error = NULL;
	LaunchMediaPlayback *playback = task->playback;

	(void)user_data;
	if (task->final)
	{
		/* always through an idle source: emitted (and the bridge freed)
		 * on its own context, never on this thread */
		GSource *idle = g_idle_source_new();

		g_source_set_callback(idle, emit_finished, task->player, NULL);
		g_source_attach(idle, task->player->context);
		g_source_unref(idle);
	}
	else if (task->index >= 0 && (guint)task->index < playback->streams->len)
	{
		LaunchMediaStream *stream = g_ptr_array_index(playback->streams, task->index);

		if (task->mark_played)
		{
			if (!launch_media_backend_set_played(playback->backend, playback->server, playback->token, stream->ref,
			                                     TRUE, NULL, &error))
				g_message("media: cannot mark %s watched: %s", stream->title, error->message);
		}
		else if (!launch_media_backend_report(playback->backend, playback->server, playback->token, stream,
		                                      task->report, task->position, task->paused, NULL, &error))
			g_message("media: cannot report %s of %s: %s",
			          launch_enum_to_nick(LAUNCH_TYPE_MEDIA_REPORT, task->report), stream->title, error->message);
	}
	launch_media_playback_unref(playback);
	g_free(task);
}

/* queues a report of the current entry */
static void
push_report(
	LaunchMediaPlayer *self,
	LaunchMediaReport  report
){
	ReportTask *task;

	if (self->current < 0)
		return;
	task = g_new0(ReportTask, 1);
	task->playback = launch_media_playback_ref(self->playback);
	task->index = self->current;
	task->report = report;
	task->position = self->position;
	task->paused = self->paused;
	self->last_report = g_get_monotonic_time();
	self->force_report = FALSE;
	g_thread_pool_push(self->pool, task, NULL);
	g_signal_emit(self, signals[SIGNAL_PROGRESS], 0, self->current, self->position, self->duration, self->paused);
}

/* marks the current entry watched once it is far enough in */
static void
check_watched(
	LaunchMediaPlayer *self
){
	ReportTask *task;

	if (self->current < 0 || self->duration <= 0 ||
	    g_hash_table_contains(self->marked, GINT_TO_POINTER(self->current + 1)) ||
	    self->position * 100 < self->duration * self->watched_percent)
		return;
	g_hash_table_add(self->marked, GINT_TO_POINTER(self->current + 1));
	task = g_new0(ReportTask, 1);
	task->playback = launch_media_playback_ref(self->playback);
	task->index = self->current;
	task->mark_played = TRUE;
	g_thread_pool_push(self->pool, task, NULL);
	g_signal_emit(self, signals[SIGNAL_PLAYED], 0, self->current);
}

/* the current entry ended (the playlist moved on, or playback stopped) */
static void
stop_current(
	LaunchMediaPlayer *self
){
	if (self->current < 0 || self->stopped_current)
		return;
	check_watched(self);
	push_report(self, LAUNCH_MEDIA_REPORT_STOPPED);
	self->stopped_current = TRUE;
}

/* sends one command line to mpv */
static void
send_command(
	LaunchMediaPlayer *self,
	JsonNode          *command
){
	g_autoptr(JsonGenerator) generator = json_generator_new();
	g_autofree gchar *text = NULL;
	g_autofree gchar *line = NULL;
	GOutputStream *output;

	if (self->connection == NULL)
		return;
	json_generator_set_root(generator, command);
	text = json_generator_to_data(generator, NULL);
	line = g_strconcat(text, "\n", NULL);
	output = g_io_stream_get_output_stream(G_IO_STREAM(self->connection));
	g_output_stream_write_all(output, line, strlen(line), NULL, NULL, NULL);
}

/* {"command": [name, args...]} from a builder already holding the args */
static JsonNode *
command_node(
	JsonBuilder *args
){
	g_autoptr(JsonBuilder) builder = json_builder_new();

	json_builder_begin_object(builder);
	json_builder_set_member_name(builder, "command");
	json_builder_add_value(builder, json_builder_get_root(args));
	json_builder_end_object(builder);
	return json_builder_get_root(builder);
}

static void
observe(
	LaunchMediaPlayer *self,
	gint               id,
	const gchar       *property
){
	g_autoptr(JsonBuilder) args = json_builder_new();
	g_autoptr(JsonNode) node = NULL;

	json_builder_begin_array(args);
	json_builder_add_string_value(args, "observe_property");
	json_builder_add_int_value(args, id);
	json_builder_add_string_value(args, property);
	json_builder_end_array(args);
	node = command_node(args);
	send_command(self, node);
}

/* seeks the first entry to its resume point (a playlist has no --start) */
static void
seek_to(
	LaunchMediaPlayer *self,
	gint64             ms
){
	g_autoptr(JsonBuilder) args = json_builder_new();
	g_autoptr(JsonNode) node = NULL;

	json_builder_begin_array(args);
	json_builder_add_string_value(args, "seek");
	json_builder_add_double_value(args, (gdouble)ms / 1000.0);
	json_builder_add_string_value(args, "absolute");
	json_builder_end_array(args);
	node = command_node(args);
	send_command(self, node);
}

/* names the playing entry in mpv's window */
static void
set_title(
	LaunchMediaPlayer *self,
	const gchar       *title
){
	g_autoptr(JsonBuilder) args = json_builder_new();
	g_autoptr(JsonNode) node = NULL;

	json_builder_begin_array(args);
	json_builder_add_string_value(args, "set_property");
	json_builder_add_string_value(args, "force-media-title");
	json_builder_add_string_value(args, title);
	json_builder_end_array(args);
	node = command_node(args);
	send_command(self, node);
}

/* a playlist entry began */
static void
entry_started(
	LaunchMediaPlayer *self,
	gint               index
){
	LaunchMediaStream *stream;

	if (index < 0 || (guint)index >= self->playback->streams->len || index == self->current)
		return;
	stop_current(self);
	stream = g_ptr_array_index(self->playback->streams, index);
	self->current = index;
	self->stopped_current = FALSE;
	self->position = index == 0 && self->playback->seek_first > 0 ? self->playback->seek_first : 0;
	self->duration = stream->duration;
	if (self->playback->streams->len > 1)
		set_title(self, stream->title);
	if (index == 0 && self->playback->seek_first > 0 && !self->seek_done)
	{
		self->seek_done = TRUE;
		seek_to(self, self->playback->seek_first);
	}
	push_report(self, LAUNCH_MEDIA_REPORT_STARTED);
}

/* milliseconds from mpv's seconds (a number, or null while idle) */
static gboolean
node_ms(
	JsonNode *data,
	gint64   *ms
){
	if (data == NULL || !JSON_NODE_HOLDS_VALUE(data))
		return FALSE;
	if (json_node_get_value_type(data) == G_TYPE_DOUBLE)
		*ms = (gint64)(json_node_get_double(data) * 1000.0);
	else if (json_node_get_value_type(data) == G_TYPE_INT64)
		*ms = json_node_get_int(data) * 1000;
	else
		return FALSE;
	return TRUE;
}

/* one line from mpv: a property change or an event */
static void
handle_line(
	LaunchMediaPlayer *self,
	const gchar       *line
){
	g_autoptr(JsonParser) parser = json_parser_new();
	JsonObject *object;
	JsonNode *data;
	const gchar *event;
	const gchar *name;
	gint64 ms;

	if (!json_parser_load_from_data(parser, line, -1, NULL) || !JSON_NODE_HOLDS_OBJECT(json_parser_get_root(parser)))
		return;
	object = json_node_get_object(json_parser_get_root(parser));
	event = launch_media_json_string(object, "event");
	if (event == NULL)
		return; /* a command's reply */
	if (g_strcmp0(event, "seek") == 0)
	{
		self->force_report = TRUE;
		return;
	}
	if (g_strcmp0(event, "property-change") != 0)
		return;
	name = launch_media_json_string(object, "name");
	data = json_object_has_member(object, "data") ? json_object_get_member(object, "data") : NULL;

	if (g_strcmp0(name, "playlist-pos") == 0)
	{
		if (data != NULL && JSON_NODE_HOLDS_VALUE(data) && json_node_get_value_type(data) == G_TYPE_INT64)
			entry_started(self, (gint)json_node_get_int(data));
	}
	else if (g_strcmp0(name, "time-pos") == 0)
	{
		if (!node_ms(data, &ms))
			return;
		/* a player that never told its playlist position plays entry 0 */
		if (self->current < 0)
			entry_started(self, 0);
		self->position = ms;
		check_watched(self);
		if (self->force_report ||
		    g_get_monotonic_time() - self->last_report >= (gint64)self->report_seconds * G_USEC_PER_SEC)
			push_report(self, LAUNCH_MEDIA_REPORT_PROGRESS);
	}
	else if (g_strcmp0(name, "pause") == 0)
	{
		if (data == NULL || !JSON_NODE_HOLDS_VALUE(data) || json_node_get_value_type(data) != G_TYPE_BOOLEAN ||
		    json_node_get_boolean(data) == self->paused)
			return;
		self->paused = json_node_get_boolean(data);
		push_report(self, LAUNCH_MEDIA_REPORT_PROGRESS);
	}
	else if (g_strcmp0(name, "duration") == 0)
	{
		if (node_ms(data, &ms) && ms > 0)
			self->duration = ms;
	}
}

static void
read_next(
	LaunchMediaPlayer *self
);

static void
on_line(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	LaunchMediaPlayer *self = user_data;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *line = NULL;

	line = g_data_input_stream_read_line_finish_utf8(G_DATA_INPUT_STREAM(source), result, NULL, &error);
	if (line == NULL)
	{
		/* mpv went away (or we closed): the session end reports the stop */
		if (error != NULL && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
			g_debug("media: mpv IPC: %s", error->message);
		g_object_unref(self);
		return;
	}
	handle_line(self, line);
	read_next(self);
	g_object_unref(self);
}

static void
read_next(
	LaunchMediaPlayer *self
){
	if (self->input == NULL || self->finishing)
		return;
	g_data_input_stream_read_line_async(self->input, G_PRIORITY_DEFAULT, self->cancellable, on_line,
	                                    g_object_ref(self));
}

static gboolean
on_retry(
	gpointer user_data
){
	LaunchMediaPlayer *self = user_data;

	self->retry_id = 0;
	connect_now(self);
	return G_SOURCE_REMOVE;
}

static void
on_connected(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	LaunchMediaPlayer *self = user_data;
	g_autoptr(GError) error = NULL;
	GSocketConnection *connection;

	connection = g_socket_client_connect_finish(G_SOCKET_CLIENT(source), result, &error);
	if (connection == NULL)
	{
		/* mpv is starting (no socket yet): try again for a while */
		if (!self->finishing && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED) &&
		    ++self->attempts < CONNECT_ATTEMPTS)
			self->retry_id = g_timeout_add(CONNECT_INTERVAL_MS, on_retry, self);
		else if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
			g_message("media: no mpv IPC at %s (%s): playback is not reported", self->playback->ipc_path,
			          error->message);
		g_object_unref(self);
		return;
	}
	self->connection = connection;
	self->input = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection)));
	g_data_input_stream_set_newline_type(self->input, G_DATA_STREAM_NEWLINE_TYPE_LF);
	observe(self, 1, "playlist-pos");
	observe(self, 2, "duration");
	observe(self, 3, "pause");
	observe(self, 4, "time-pos");
	read_next(self);
	g_object_unref(self);
}

static void
connect_now(
	LaunchMediaPlayer *self
){
	g_autoptr(GSocketAddress) address = NULL;

	if (self->finishing)
		return;
	address = g_unix_socket_address_new(self->playback->ipc_path);
	g_socket_client_connect_async(self->client, G_SOCKET_CONNECTABLE(address), self->cancellable, on_connected,
	                              g_object_ref(self));
}

/* -- GObject ------------------------------------------------------------------ */

static void
launch_media_player_dispose(
	GObject *object
){
	LaunchMediaPlayer *self = LAUNCH_MEDIA_PLAYER(object);

	g_clear_handle_id(&self->retry_id, g_source_remove);
	if (self->cancellable != NULL)
		g_cancellable_cancel(self->cancellable);
	/* every queued report is sent before the bridge goes */
	if (self->pool != NULL)
	{
		g_thread_pool_free(self->pool, FALSE, TRUE);
		self->pool = NULL;
	}
	g_clear_object(&self->input);
	if (self->connection != NULL)
		g_io_stream_close(G_IO_STREAM(self->connection), NULL, NULL);
	g_clear_object(&self->connection);
	g_clear_object(&self->client);
	g_clear_object(&self->cancellable);
	G_OBJECT_CLASS(launch_media_player_parent_class)->dispose(object);
}

static void
launch_media_player_finalize(
	GObject *object
){
	LaunchMediaPlayer *self = LAUNCH_MEDIA_PLAYER(object);

	launch_media_playback_unref(self->playback);
	g_hash_table_unref(self->marked);
	g_main_context_unref(self->context);
	G_OBJECT_CLASS(launch_media_player_parent_class)->finalize(object);
}

static void
launch_media_player_class_init(
	LaunchMediaPlayerClass *klass
){
	GObjectClass *object_class = G_OBJECT_CLASS(klass);

	object_class->dispose = launch_media_player_dispose;
	object_class->finalize = launch_media_player_finalize;

	/* (index, position ms, duration ms, paused): a report was queued */
	signals[SIGNAL_PROGRESS] = g_signal_new("progress", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL,
	                                        NULL, G_TYPE_NONE, 4, G_TYPE_INT, G_TYPE_INT64, G_TYPE_INT64,
	                                        G_TYPE_BOOLEAN);
	/* (index): an entry passed the watched threshold */
	signals[SIGNAL_PLAYED] = g_signal_new("played", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
	                                      G_TYPE_NONE, 1, G_TYPE_INT);
	/* the last report after the session ended was sent */
	signals[SIGNAL_FINISHED] = g_signal_new("finished", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL,
	                                        NULL, G_TYPE_NONE, 0);
}

static void
launch_media_player_init(
	LaunchMediaPlayer *self
){
	self->current = -1;
	self->marked = g_hash_table_new(g_direct_hash, g_direct_equal);
	self->cancellable = g_cancellable_new();
	self->client = g_socket_client_new();
}

/* starts following the mpv of @playback */
LaunchMediaPlayer *
launch_media_player_new(
	LaunchMediaPlayback *playback,
	gint                 report_seconds,
	gint                 watched_percent
){
	LaunchMediaPlayer *self;

	g_return_val_if_fail(playback != NULL, NULL);
	g_return_val_if_fail(playback->ipc_path != NULL, NULL);

	self = g_object_new(LAUNCH_TYPE_MEDIA_PLAYER, NULL);
	self->playback = launch_media_playback_ref(playback);
	self->report_seconds = MAX(report_seconds, 1);
	self->watched_percent = CLAMP(watched_percent, 1, 100);
	self->context = g_main_context_ref_thread_default();
	self->pool = g_thread_pool_new(report_thread, NULL, 1, FALSE, NULL);
	connect_now(self);
	return self;
}

/* the session ended: the final stop, then ::finished */
void
launch_media_player_finish(
	LaunchMediaPlayer *self
){
	ReportTask *task;

	g_return_if_fail(LAUNCH_IS_MEDIA_PLAYER(self));
	if (self->finishing)
		return;
	self->finishing = TRUE;
	g_clear_handle_id(&self->retry_id, g_source_remove);
	g_cancellable_cancel(self->cancellable);
	stop_current(self);

	/* the bridge stays alive until the report thread reached this task */
	task = g_new0(ReportTask, 1);
	task->playback = launch_media_playback_ref(self->playback);
	task->player = g_object_ref(self);
	task->final = TRUE;
	g_thread_pool_push(self->pool, task, NULL);
}
