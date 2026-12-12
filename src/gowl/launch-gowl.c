/* launch-gowl.c - placing launched windows under the gowl compositor
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * gowl (standalone, or embedded in cmacs with --gowl) listens on a Unix
 * socket speaking JSON-RPC 2.0, one object per line ($GOWL_SOCKET, else
 * $XDG_RUNTIME_DIR/gowl.sock).  While anything librelaunch launched is
 * running, LaunchGowl keeps one connection subscribed to window.added:
 *
 *   1. a session starts: the tags in view are remembered (tags.get);
 *   2. a window maps: it belongs to a running session when its process is
 *      in the session's systemd scope (/proc/PID/cgroup), descends from the
 *      session's process, or has an ancestor whose command line holds the
 *      provider's tracking pattern (a Steam game under its reaper);
 *   3. its item's rule is applied: the tag and output
 *      (window.send_to_monitor or window.set_tags), full screen, floating;
 *      with gowl.follow the window is focused, which views its tag;
 *   4. the session ends: with gowl.return_on_exit the remembered tags are
 *      viewed again (only if this followed it somewhere else).
 *
 * A rule is per item (metadata gowl_tag, gowl_monitor, gowl_fullscreen,
 * gowl_floating, source "user"), else the defaults for games and ROMs
 * (gowl.games_tag, gowl.fullscreen_games).  The connection closes when no
 * session is left, and opens again at the next one.  Without gowl nothing
 * happens.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <gio/gunixsocketaddress.h>
#include <json-glib/json-glib.h>

#include "librelaunch.h"

/* how far up the process tree a window's process is followed */
#define MAX_ANCESTORS (64)

G_DEFINE_BOXED_TYPE(LaunchGowlRule, launch_gowl_rule, launch_gowl_rule_copy, launch_gowl_rule_free)

/**
 * launch_gowl_rule_copy:
 * @rule: a #LaunchGowlRule
 *
 * Returns: (transfer full): an independent copy
 */
LaunchGowlRule *
launch_gowl_rule_copy(
	const LaunchGowlRule *rule
){
	LaunchGowlRule *copy;

	g_return_val_if_fail(rule != NULL, NULL);
	copy = g_new0(LaunchGowlRule, 1);
	*copy = *rule;
	copy->monitor = g_strdup(rule->monitor);
	return copy;
}

/**
 * launch_gowl_rule_free:
 * @rule: (nullable): a #LaunchGowlRule
 */
void
launch_gowl_rule_free(
	LaunchGowlRule *rule
){
	if (rule == NULL)
		return;
	g_free(rule->monitor);
	g_free(rule);
}

/* a session being followed */
typedef struct
{
	LaunchSession *session;
	gchar         *item_id;
	gchar         *pattern;          /* the provider's tracking pattern, or NULL */
	gchar         *monitor;          /* the output the earlier tags were on */
	gint64         previous_tags;    /* what was in view at the start; 0 unknown */
	gboolean       moved;            /* a window was sent somewhere and followed */
} Followed;

static void
followed_free(
	gpointer data
){
	Followed *f = data;

	g_object_unref(f->session);
	g_free(f->item_id);
	g_free(f->pattern);
	g_free(f->monitor);
	g_free(f);
}

struct _LaunchGowl
{
	GObject             parent_instance;

	LaunchConfig       *config;
	LaunchLibrary      *library;
	LaunchService      *service;
	GSocketConnection  *connection;
	GDataInputStream   *input;
	GCancellable       *cancellable;
	GPtrArray          *followed;    /* Followed */
	GHashTable         *pending;     /* request id -> Followed (tags.get replies) */
	gint64              next_id;
};

G_DEFINE_FINAL_TYPE(LaunchGowl, launch_gowl, G_TYPE_OBJECT)

/* -- the socket ---------------------------------------------------------------- */

/**
 * launch_gowl_get_socket_path:
 * @config: the configuration
 *
 * Returns: (transfer full): `gowl.socket`, else $GOWL_SOCKET, else
 *   $XDG_RUNTIME_DIR/gowl.sock
 */
gchar *
launch_gowl_get_socket_path(
	LaunchConfig *config
){
	const gchar *env = g_getenv("GOWL_SOCKET");

	g_return_val_if_fail(LAUNCH_IS_CONFIG(config), NULL);
	if (config->gowl.socket != NULL && *config->gowl.socket != '\0')
		return launch_config_expand_path(config->gowl.socket);
	if (env != NULL && *env != '\0')
		return g_strdup(env);
	return g_build_filename(g_get_user_runtime_dir(), "gowl.sock", NULL);
}

/**
 * launch_gowl_is_available:
 * @config: the configuration
 *
 * Returns: whether `gowl.enabled` and gowl's socket exists
 */
gboolean
launch_gowl_is_available(
	LaunchConfig *config
){
	g_autofree gchar *path = NULL;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(config), FALSE);
	if (!config->gowl.enabled)
		return FALSE;
	path = launch_gowl_get_socket_path(config);
	return g_file_test(path, G_FILE_TEST_EXISTS);
}

/* sends one request; @id 0 makes it a notification (no reply) */
static void
send_request(
	LaunchGowl  *self,
	gint64       id,
	const gchar *method,
	JsonObject  *params
){
	g_autoptr(JsonBuilder) builder = json_builder_new();
	g_autoptr(JsonGenerator) generator = json_generator_new();
	g_autoptr(JsonNode) root = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *text = NULL;
	g_autofree gchar *line = NULL;
	GOutputStream *out;

	if (self->connection == NULL)
	{
		if (params != NULL)
			json_object_unref(params);
		return;
	}
	json_builder_begin_object(builder);
	json_builder_set_member_name(builder, "jsonrpc");
	json_builder_add_string_value(builder, "2.0");
	if (id > 0)
	{
		json_builder_set_member_name(builder, "id");
		json_builder_add_int_value(builder, id);
	}
	json_builder_set_member_name(builder, "method");
	json_builder_add_string_value(builder, method);
	json_builder_set_member_name(builder, "params");
	if (params != NULL)
	{
		JsonNode *node = json_node_new(JSON_NODE_OBJECT);

		json_node_take_object(node, params);
		json_builder_add_value(builder, node);
	}
	else
	{
		json_builder_begin_object(builder);
		json_builder_end_object(builder);
	}
	json_builder_end_object(builder);
	root = json_builder_get_root(builder);
	json_generator_set_root(generator, root);
	text = json_generator_to_data(generator, NULL);
	line = g_strconcat(text, "\n", NULL);
	out = g_io_stream_get_output_stream(G_IO_STREAM(self->connection));
	if (!g_output_stream_write_all(out, line, strlen(line), NULL, NULL, &error))
		g_debug("gowl: %s: %s", method, error->message);
}

/* a request whose answer is ignored (errors are logged by gowl's reply) */
static void
call(
	LaunchGowl  *self,
	const gchar *method,
	JsonObject  *params
){
	send_request(self, ++self->next_id, method, params);
}

static void disconnect(LaunchGowl *self);
static void read_next(LaunchGowl *self);

/* -- matching windows to sessions ---------------------------------------------- */

/* the parent pid of @pid, or 0 */
static gint
parent_of(
	gint pid
){
	g_autofree gchar *path = g_strdup_printf("/proc/%d/stat", pid);
	g_autofree gchar *text = NULL;
	const gchar *close;
	gint ppid = 0;

	if (!g_file_get_contents(path, &text, NULL, NULL))
		return 0;
	/* "PID (comm) STATE PPID ...": comm may hold spaces and parentheses */
	close = strrchr(text, ')');
	if (close == NULL || sscanf(close + 1, " %*c %d", &ppid) != 1)
		return 0;
	return ppid;
}

static gboolean
cmdline_has(
	gint         pid,
	const gchar *pattern
){
	g_autofree gchar *path = g_strdup_printf("/proc/%d/cmdline", pid);
	g_autofree gchar *text = NULL;
	gsize length;
	gsize i;

	if (pattern == NULL || !g_file_get_contents(path, &text, &length, NULL) || length == 0)
		return FALSE;
	for (i = 0; i + 1 < length; i++)
	{
		if (text[i] == '\0')
			text[i] = ' ';
	}
	return strstr(text, pattern) != NULL;
}

static gboolean
in_scope(
	gint         pid,
	const gchar *scope
){
	g_autofree gchar *path = g_strdup_printf("/proc/%d/cgroup", pid);
	g_autofree gchar *text = NULL;
	g_autofree gchar *needle = NULL;

	if (scope == NULL || *scope == '\0' || !g_file_get_contents(path, &text, NULL, NULL))
		return FALSE;
	needle = g_strdup_printf("/%s", scope);
	return strstr(text, needle) != NULL;
}

/* the running session a window's process belongs to, or NULL */
static Followed *
session_of_pid(
	LaunchGowl *self,
	gint        pid
){
	guint i;

	for (i = 0; i < self->followed->len; i++)
	{
		Followed *f = g_ptr_array_index(self->followed, i);
		gint session_pid = launch_session_get_pid(f->session);
		gint p = pid;
		guint depth;

		if (in_scope(pid, launch_session_get_scope(f->session)))
			return f;
		for (depth = 0; p > 1 && depth < MAX_ANCESTORS; depth++)
		{
			if ((session_pid > 0 && p == session_pid) || cmdline_has(p, f->pattern))
				return f;
			p = parent_of(p);
		}
	}
	return NULL;
}

/* -- rules ------------------------------------------------------------------------- */

static gboolean
truthy(
	const gchar *text
){
	return g_strcmp0(text, "true") == 0 || g_strcmp0(text, "yes") == 0 || g_strcmp0(text, "1") == 0;
}

/**
 * launch_gowl_get_rule:
 * @self: a #LaunchGowl
 * @item: an item
 *
 * Returns: (transfer full): the item's own rule (empty when it has none)
 */
LaunchGowlRule *
launch_gowl_get_rule(
	LaunchGowl *self,
	LaunchItem *item
){
	const gchar *id = launch_item_get_id(item);
	g_autofree gchar *tag = NULL;
	g_autofree gchar *fullscreen = NULL;
	g_autofree gchar *floating = NULL;
	LaunchGowlRule *rule = g_new0(LaunchGowlRule, 1);

	g_return_val_if_fail(LAUNCH_IS_GOWL(self), rule);
	tag = launch_library_get_metadata(self->library, id, "gowl_tag");
	fullscreen = launch_library_get_metadata(self->library, id, "gowl_fullscreen");
	floating = launch_library_get_metadata(self->library, id, "gowl_floating");
	rule->tag = tag != NULL ? (gint)g_ascii_strtoll(tag, NULL, 10) : 0;
	rule->monitor = launch_library_get_metadata(self->library, id, "gowl_monitor");
	rule->set_fullscreen = fullscreen != NULL;
	rule->fullscreen = truthy(fullscreen);
	rule->set_floating = floating != NULL;
	rule->floating = truthy(floating);
	return rule;
}

/**
 * launch_gowl_get_effective_rule:
 * @self: a #LaunchGowl
 * @item: an item
 *
 * The item's rule with the defaults for games and ROMs filled in
 * (`gowl.games_tag`, `gowl.fullscreen_games`).
 *
 * Returns: (transfer full): the rule applied to its windows
 */
LaunchGowlRule *
launch_gowl_get_effective_rule(
	LaunchGowl *self,
	LaunchItem *item
){
	LaunchGowlRule *rule = launch_gowl_get_rule(self, item);
	gboolean game = launch_item_get_kind(item) == LAUNCH_ITEM_KIND_GAME || launch_item_get_kind(item) == LAUNCH_ITEM_KIND_ROM;

	if (game && rule->tag == 0)
		rule->tag = self->config->gowl.games_tag;
	if (game && !rule->set_fullscreen && self->config->gowl.fullscreen_games)
	{
		rule->fullscreen = TRUE;
		rule->set_fullscreen = TRUE;
	}
	return rule;
}

/**
 * launch_gowl_set_rule:
 * @self: a #LaunchGowl
 * @item: an item
 * @rule: its rule (tag 0, no monitor and nothing set clears it)
 * @error: return location for a #GError
 *
 * Returns: %TRUE when saved
 */
gboolean
launch_gowl_set_rule(
	LaunchGowl            *self,
	LaunchItem            *item,
	const LaunchGowlRule  *rule,
	GError               **error
){
	const gchar *id = launch_item_get_id(item);
	g_autofree gchar *tag = rule->tag > 0 ? g_strdup_printf("%d", rule->tag) : NULL;

	g_return_val_if_fail(LAUNCH_IS_GOWL(self), FALSE);
	if (rule->tag < 0 || rule->tag > 31)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "gowl tags are 1 to 31 (0 for none), not %d", rule->tag);
		return FALSE;
	}
	return launch_library_set_metadata(self->library, id, "gowl_tag", tag, "user", error) &&
	       launch_library_set_metadata(self->library, id, "gowl_monitor",
	                                   rule->monitor != NULL && *rule->monitor != '\0' ? rule->monitor : NULL, "user",
	                                   error) &&
	       launch_library_set_metadata(self->library, id, "gowl_fullscreen",
	                                   rule->set_fullscreen ? (rule->fullscreen ? "true" : "false") : NULL, "user", error) &&
	       launch_library_set_metadata(self->library, id, "gowl_floating",
	                                   rule->set_floating ? (rule->floating ? "true" : "false") : NULL, "user", error);
}

/* a window of @f's item mapped: put it where its rule says */
static void
place_window(
	LaunchGowl *self,
	Followed   *f,
	gint64      window
){
	LaunchItem *item = launch_library_get_item_by_id(self->library, f->item_id);
	g_autoptr(LaunchGowlRule) rule = NULL;
	JsonObject *params;

	if (item == NULL)
		return;
	rule = launch_gowl_get_effective_rule(self, item);
	g_debug("gowl: window %" G_GINT64_FORMAT " is %s", window, launch_item_get_title(item));
	if (rule->monitor != NULL && *rule->monitor != '\0')
	{
		params = json_object_new();
		json_object_set_int_member(params, "id", window);
		json_object_set_string_member(params, "monitor", rule->monitor);
		if (rule->tag > 0)
			json_object_set_int_member(params, "tag", rule->tag);
		call(self, "window.send_to_monitor", params);
	}
	else if (rule->tag > 0)
	{
		params = json_object_new();
		json_object_set_int_member(params, "id", window);
		json_object_set_int_member(params, "tag", rule->tag);
		call(self, "window.set_tags", params);
	}
	if (rule->set_floating)
	{
		params = json_object_new();
		json_object_set_int_member(params, "id", window);
		json_object_set_boolean_member(params, "value", rule->floating);
		call(self, "window.set_floating", params);
	}
	if (rule->set_fullscreen)
	{
		params = json_object_new();
		json_object_set_int_member(params, "id", window);
		json_object_set_boolean_member(params, "value", rule->fullscreen);
		call(self, "window.set_fullscreen", params);
	}
	/* following it views its tag (and output) */
	if (self->config->gowl.follow && (rule->tag > 0 || rule->monitor != NULL))
	{
		params = json_object_new();
		json_object_set_int_member(params, "id", window);
		call(self, "window.focus", params);
		f->moved = TRUE;
	}
}

/* -- reading ------------------------------------------------------------------------ */

static void
handle_line(
	LaunchGowl  *self,
	const gchar *line
){
	g_autoptr(JsonParser) parser = json_parser_new();
	JsonObject *message;

	if (!json_parser_load_from_data(parser, line, -1, NULL) || !JSON_NODE_HOLDS_OBJECT(json_parser_get_root(parser)))
		return;
	message = json_node_get_object(json_parser_get_root(parser));

	/* an event */
	if (g_strcmp0(json_object_get_string_member_with_default(message, "method", ""), "event") == 0)
	{
		JsonObject *params = json_object_get_object_member(message, "params");
		JsonObject *data = params != NULL && json_object_has_member(params, "data")
		                   ? json_object_get_object_member(params, "data") : NULL;
		JsonObject *window = data != NULL && json_object_has_member(data, "window")
		                     ? json_object_get_object_member(data, "window") : NULL;
		Followed *f;

		if (params == NULL || window == NULL ||
		    g_strcmp0(json_object_get_string_member_with_default(params, "event", ""), "window.added") != 0)
			return;
		f = session_of_pid(self, (gint)json_object_get_int_member_with_default(window, "pid", 0));
		if (f != NULL)
			place_window(self, f, json_object_get_int_member_with_default(data, "id",
			                                                             json_object_get_int_member_with_default(window, "id", 0)));
		return;
	}

	/* a reply: tags.get for a session we follow */
	if (json_object_has_member(message, "id") && json_object_has_member(message, "result"))
	{
		gint64 id = json_object_get_int_member(message, "id");
		Followed *f = g_hash_table_lookup(self->pending, &id);
		JsonNode *result = json_object_get_member(message, "result");

		if (f != NULL && JSON_NODE_HOLDS_OBJECT(result))
		{
			JsonObject *tags = json_node_get_object(result);

			f->previous_tags = json_object_get_int_member_with_default(tags, "active", 0);
			g_free(f->monitor);
			f->monitor = g_strdup(json_object_get_string_member_with_default(tags, "monitor", NULL));
		}
		g_hash_table_remove(self->pending, &id);
	}
	else if (json_object_has_member(message, "error"))
	{
		JsonObject *error = json_object_get_object_member(message, "error");

		g_debug("gowl: %s", error != NULL ? json_object_get_string_member_with_default(error, "message", "") : "error");
	}
}

static void
on_line(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	LaunchGowl *self = user_data;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *line = g_data_input_stream_read_line_finish_utf8(G_DATA_INPUT_STREAM(source), result, NULL, &error);

	if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		return;
	if (line == NULL)
	{
		/* gowl went away (or restarted): open again at the next launch */
		g_debug("gowl: connection closed%s%s", error != NULL ? ": " : "", error != NULL ? error->message : "");
		disconnect(self);
		return;
	}
	handle_line(self, line);
	read_next(self);
}

static void
read_next(
	LaunchGowl *self
){
	if (self->input != NULL)
		g_data_input_stream_read_line_async(self->input, G_PRIORITY_DEFAULT, self->cancellable, on_line, self);
}

static void
disconnect(
	LaunchGowl *self
){
	if (self->cancellable != NULL)
		g_cancellable_cancel(self->cancellable);
	g_clear_object(&self->cancellable);
	g_clear_object(&self->input);
	if (self->connection != NULL)
		g_io_stream_close(G_IO_STREAM(self->connection), NULL, NULL);
	g_clear_object(&self->connection);
	g_hash_table_remove_all(self->pending);
}

/* opens the socket and subscribes; FALSE without gowl */
static gboolean
ensure_connected(
	LaunchGowl *self
){
	g_autoptr(GSocketClient) client = NULL;
	g_autoptr(GSocketAddress) address = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *path = NULL;
	JsonObject *params;
	JsonArray *events;

	if (self->connection != NULL)
		return TRUE;
	if (!launch_gowl_is_available(self->config))
		return FALSE;
	path = launch_gowl_get_socket_path(self->config);
	address = g_unix_socket_address_new(path);
	client = g_socket_client_new();
	self->connection = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, &error);
	if (self->connection == NULL)
	{
		g_debug("gowl: cannot connect to %s: %s", path, error->message);
		return FALSE;
	}
	self->input = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(self->connection)));
	g_data_input_stream_set_newline_type(self->input, G_DATA_STREAM_NEWLINE_TYPE_LF);
	self->cancellable = g_cancellable_new();
	params = json_object_new();
	events = json_array_new();
	json_array_add_string_element(events, "window.added");
	json_object_set_array_member(params, "events", events);
	call(self, "events.subscribe", params);
	read_next(self);
	return TRUE;
}

/* -- sessions ---------------------------------------------------------------------- */

static void
on_session_started(
	LaunchService *service,
	LaunchSession *session,
	gpointer       user_data
){
	LaunchGowl *self = user_data;
	LaunchItem *item = launch_session_get_item(session);
	LaunchProvider *provider;
	Followed *f;
	gint64 *id;

	(void)service;
	if (item == NULL || !ensure_connected(self))
		return;
	f = g_new0(Followed, 1);
	f->session = g_object_ref(session);
	f->item_id = g_strdup(launch_item_get_id(item));
	provider = launch_provider_registry_lookup(launch_service_get_providers(self->service), launch_item_get_provider(item));
	if (provider != NULL)
		f->pattern = launch_provider_get_external_match(provider, item);
	g_ptr_array_add(self->followed, f);

	/* what is in view now, to come back to */
	id = g_new(gint64, 1);
	*id = ++self->next_id;
	g_hash_table_insert(self->pending, id, f);
	send_request(self, *id, "tags.get", NULL);
}

static void
on_session_ended(
	LaunchService *service,
	LaunchSession *session,
	gpointer       user_data
){
	LaunchGowl *self = user_data;
	guint i;

	(void)service;
	for (i = 0; i < self->followed->len; i++)
	{
		Followed *f = g_ptr_array_index(self->followed, i);
		GHashTableIter iter;
		gpointer key;
		gpointer value;

		if (f->session != session)
			continue;
		if (self->config->gowl.return_on_exit && f->moved && f->previous_tags > 0)
		{
			JsonObject *params = json_object_new();

			if (f->monitor != NULL)
				json_object_set_string_member(params, "monitor", f->monitor);
			json_object_set_int_member(params, "tags", f->previous_tags);
			call(self, "tags.view", params);
		}
		/* forget a reply still on its way */
		g_hash_table_iter_init(&iter, self->pending);
		while (g_hash_table_iter_next(&iter, &key, &value))
		{
			if (value == f)
				g_hash_table_iter_remove(&iter);
		}
		g_ptr_array_remove_index(self->followed, i);
		break;
	}
	if (self->followed->len == 0)
		disconnect(self);
}

/**
 * launch_gowl_get_connected:
 * @self: a #LaunchGowl
 *
 * Returns: whether the connection to gowl is open (while sessions run)
 */
gboolean
launch_gowl_get_connected(
	LaunchGowl *self
){
	g_return_val_if_fail(LAUNCH_IS_GOWL(self), FALSE);
	return self->connection != NULL;
}

/* -- the picker -------------------------------------------------------------------- */

/* one request on its own connection, waiting for the reply; worker or main thread */
static JsonNode *
request_sync(
	const gchar  *path,
	const gchar  *method,
	JsonObject   *params,
	GError      **error
){
	g_autoptr(GSocketClient) client = g_socket_client_new();
	g_autoptr(GSocketAddress) address = g_unix_socket_address_new(path);
	g_autoptr(GSocketConnection) connection = NULL;
	g_autoptr(GDataInputStream) input = NULL;
	g_autoptr(JsonGenerator) generator = json_generator_new();
	g_autoptr(JsonNode) request = json_node_new(JSON_NODE_OBJECT);
	JsonObject *object = json_object_new();
	g_autofree gchar *text = NULL;
	g_autofree gchar *line = NULL;
	guint guard;

	connection = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, error);
	if (connection == NULL)
	{
		json_object_unref(params);
		json_object_unref(object);
		return NULL;
	}
	json_object_set_string_member(object, "jsonrpc", "2.0");
	json_object_set_int_member(object, "id", 1);
	json_object_set_string_member(object, "method", method);
	json_object_set_object_member(object, "params", params);
	json_node_take_object(request, object);
	json_generator_set_root(generator, request);
	text = json_generator_to_data(generator, NULL);
	line = g_strconcat(text, "\n", NULL);
	if (!g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(connection)), line, strlen(line), NULL,
	                               NULL, error))
		return NULL;
	input = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection)));
	/* skip anything but the reply to id 1 */
	for (guard = 0; guard < 64; guard++)
	{
		g_autofree gchar *reply = g_data_input_stream_read_line_utf8(input, NULL, NULL, error);
		g_autoptr(JsonParser) parser = json_parser_new();
		JsonObject *message;

		if (reply == NULL)
			break;
		if (!json_parser_load_from_data(parser, reply, -1, NULL) || !JSON_NODE_HOLDS_OBJECT(json_parser_get_root(parser)))
			continue;
		message = json_node_get_object(json_parser_get_root(parser));
		if (json_object_get_int_member_with_default(message, "id", 0) != 1)
			continue;
		if (json_object_has_member(message, "error"))
		{
			JsonObject *e = json_object_get_object_member(message, "error");

			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_FAILED, "gowl: %s",
			            e != NULL ? json_object_get_string_member_with_default(e, "message", "error") : "error");
			return NULL;
		}
		return json_node_copy(json_object_get_member(message, "result"));
	}
	if (error != NULL && *error == NULL)
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_FAILED, "gowl did not answer");
	return NULL;
}

/**
 * launch_gowl_float_own_windows:
 * @config: the configuration
 * @width: the width to give them
 * @height: the height
 * @error: return location for a #GError
 *
 * Floats and centres this process's windows (windows.list mine=true,
 * window.center): the quick-launch picker shows as a dialog, not a tile.
 * Does nothing without gowl or with `gowl.float_picker` off.
 *
 * Returns: %FALSE (with @error) when gowl refused or failed
 */
gboolean
launch_gowl_float_own_windows(
	LaunchConfig  *config,
	gint           width,
	gint           height,
	GError       **error
){
	g_autofree gchar *path = NULL;
	g_autoptr(JsonNode) windows = NULL;
	JsonObject *params;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(config), FALSE);
	if (!config->gowl.float_picker || !launch_gowl_is_available(config))
		return TRUE;
	path = launch_gowl_get_socket_path(config);
	params = json_object_new();
	json_object_set_boolean_member(params, "mine", TRUE);
	windows = request_sync(path, "windows.list", params, error);
	if (windows == NULL)
		return FALSE;
	for (i = 0; JSON_NODE_HOLDS_ARRAY(windows) && i < json_array_get_length(json_node_get_array(windows)); i++)
	{
		JsonObject *window = json_array_get_object_element(json_node_get_array(windows), i);
		g_autoptr(JsonNode) placed = NULL;

		params = json_object_new();
		json_object_set_int_member(params, "id", json_object_get_int_member_with_default(window, "id", 0));
		json_object_set_int_member(params, "width", width);
		json_object_set_int_member(params, "height", height);
		placed = request_sync(path, "window.center", params, error);
		if (placed == NULL)
			return FALSE;
	}
	return TRUE;
}

/* -- GObject ---------------------------------------------------------------------- */

static void
launch_gowl_dispose(
	GObject *object
){
	LaunchGowl *self = LAUNCH_GOWL(object);

	disconnect(self);
	if (self->service != NULL)
		g_signal_handlers_disconnect_by_data(self->service, self);
	if (self->followed != NULL)
		g_ptr_array_set_size(self->followed, 0);
	g_clear_object(&self->service);
	g_clear_object(&self->library);
	g_clear_object(&self->config);
	G_OBJECT_CLASS(launch_gowl_parent_class)->dispose(object);
}

static void
launch_gowl_finalize(
	GObject *object
){
	LaunchGowl *self = LAUNCH_GOWL(object);

	g_ptr_array_unref(self->followed);
	g_hash_table_unref(self->pending);
	G_OBJECT_CLASS(launch_gowl_parent_class)->finalize(object);
}

static void
launch_gowl_class_init(
	LaunchGowlClass *klass
){
	GObjectClass *object_class = G_OBJECT_CLASS(klass);

	object_class->dispose = launch_gowl_dispose;
	object_class->finalize = launch_gowl_finalize;
}

static void
launch_gowl_init(
	LaunchGowl *self
){
	self->followed = g_ptr_array_new_with_free_func(followed_free);
	self->pending = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, NULL);
}

/**
 * launch_gowl_new:
 * @config: the configuration (`gowl.*`)
 * @library: the library (rules are item metadata)
 * @service: the service whose sessions are followed
 *
 * Returns: (transfer full): the gowl integration; it connects only while
 *   something it launched runs, and only when gowl is there
 */
LaunchGowl *
launch_gowl_new(
	LaunchConfig  *config,
	LaunchLibrary *library,
	LaunchService *service
){
	LaunchGowl *self;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(config), NULL);
	self = g_object_new(LAUNCH_TYPE_GOWL, NULL);
	self->config = g_object_ref(config);
	self->library = g_object_ref(library);
	self->service = g_object_ref(service);
	g_signal_connect(service, "session-started", G_CALLBACK(on_session_started), self);
	g_signal_connect(service, "session-ended", G_CALLBACK(on_session_ended), self);
	return self;
}
