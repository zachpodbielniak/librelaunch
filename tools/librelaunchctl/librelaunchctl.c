/* librelaunchctl.c - drive a running librelaunch instance
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Each command is one control-socket call (or a call and an event wait),
 * printed as text for people and as JSON with -j/-p for scripts.  `call`
 * reaches any method; `watch` streams events; `mcp` serves the same
 * operations to AI agents over stdio.
 */

#include <stdlib.h>
#include <string.h>

#include "launch-ctl.h"

static gchar    *opt_socket = NULL;
static gchar    *opt_instance = NULL;
static gboolean  opt_json = FALSE;
static gboolean  opt_pretty = FALSE;
static gboolean  opt_version = FALSE;
static gboolean  opt_license = FALSE;

static const gchar *license_text =
	"librelaunchctl - drive a running librelaunch instance\n"
	"Copyright (C) 2026 Zach Podbielniak\n\n"
	"This program is free software: you can redistribute it and/or modify it\n"
	"under the terms of the GNU Affero General Public License as published by\n"
	"the Free Software Foundation, either version 3 of the License, or (at your\n"
	"option) any later version.\n\n"
	"This program is distributed in the hope that it will be useful, but WITHOUT\n"
	"ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or\n"
	"FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Affero General Public License\n"
	"for more details: <https://www.gnu.org/licenses/agpl-3.0.html>.\n";

static const gchar *commands_text =
	"Commands:\n"
	"  info                     the instance: pid, version, frontend, sockets\n"
	"  methods                  every method with a description\n"
	"  call METHOD [JSON|K=V..] call any method (params as a JSON object or key=value pairs)\n"
	"  watch [TOPIC...]         stream events (item, collection, session, scan, config, ui)\n"
	"  list [K=V...]            items (kind=, provider=, tag=, favorites=true, limit=)\n"
	"  search TEXT              full-text search\n"
	"  show ITEM                an item with profiles, notes, links, metadata, sessions\n"
	"  launch ITEM [PROFILE]    launch; --wait stays until it exits and returns its status\n"
	"  stop ITEM [--force]      stop an item's running session\n"
	"  sessions [--history]     running sessions, or stored history\n"
	"  scan [PROVIDER]          scan providers and wait for the result\n"
	"  query LQL                run an LQL query over the library\n"
	"  tag ITEM TAG / untag ITEM TAG\n"
	"  note ITEM TEXT           add a note\n"
	"  fetch ITEM [--force]     fetch metadata and artwork\n"
	"  config get [KEY] / config set KEY VALUE [--confirm]\n"
	"  ui show                  raise (or, under --daemon, start) a window\n"
	"  run COMMAND [ARG]        run a GTK command (commands.list lists them)\n"
	"  quit                     stop the instance\n"
	"  mcp                      serve MCP over stdio (for AI agents)\n"
	"  completion bash          print a bash completion script\n";

static const gchar *examples_text =
	"Examples:\n"
	"  librelaunchctl info\n"
	"  librelaunchctl list tag=rpg\n"
	"  librelaunchctl launch 'Starfall Odyssey' 'gamescope 1440p HDR' --wait\n"
	"  librelaunchctl watch session\n"
	"  librelaunchctl call items.update item=Deepwell favorite=true\n"
	"  librelaunchctl query 'items | filter \"rpg\" in tags | sort playtime DESC | limit 5'\n"
	"  librelaunchctl -j sessions | yq -p json '.[].title'\n"
	"  librelaunchctl mcp            # in an MCP client's server config\n\n"
	"Exit status: 0 ok, 1 error, 2 usage or invalid parameters, 3 not found,\n"
	"4 conflict, 6 denied, 7 no running instance.\n";

static GOptionEntry entries[] = {
	{ "socket", 'S', 0, G_OPTION_ARG_FILENAME, &opt_socket, "The control socket", "PATH" },
	{ "instance", 'i', 0, G_OPTION_ARG_STRING, &opt_instance, "A named instance (control.name)", "NAME" },
	{ "json", 'j', 0, G_OPTION_ARG_NONE, &opt_json, "Print results as compact JSON", NULL },
	{ "pretty", 'p', 0, G_OPTION_ARG_NONE, &opt_pretty, "Print results as indented JSON", NULL },
	{ "version", 'V', 0, G_OPTION_ARG_NONE, &opt_version, "Print the version", NULL },
	{ "license", 0, 0, G_OPTION_ARG_NONE, &opt_license, "Print the license", NULL },
	{ NULL }
};

/* -- output ----------------------------------------------------------------- */

static void
print_json(
	JsonNode *node
){
	g_autofree gchar *text = json_to_string(node, opt_pretty || !opt_json);

	g_print("%s\n", text);
}

static gint
report(
	const GError *error
){
	g_printerr("librelaunchctl: %s\n", error->message);
	return error->domain == CTL_ERROR ? error->code : CTL_EXIT_ERROR;
}

/* "1h 05m" from seconds */
static gchar *
format_duration(
	gint64 seconds
){
	if (seconds >= 3600)
		return g_strdup_printf("%" G_GINT64_FORMAT "h %02" G_GINT64_FORMAT "m", seconds / 3600, (seconds % 3600) / 60);
	return g_strdup_printf("%" G_GINT64_FORMAT "m", seconds / 60);
}

/* items as "id<TAB>title<TAB>provider<TAB>tags", fzf-friendly */
static void
print_items(
	JsonNode *node
){
	JsonArray *array;
	guint i;

	if (!JSON_NODE_HOLDS_ARRAY(node))
	{
		print_json(node);
		return;
	}
	array = json_node_get_array(node);
	for (i = 0; i < json_array_get_length(array); i++)
	{
		JsonObject *item = json_array_get_object_element(array, i);
		JsonArray *tags = json_object_get_array_member(item, "tags");
		g_autoptr(GString) line = g_string_new(NULL);
		guint j;

		g_string_append_printf(line, "%s\t%s\t%s\t", json_object_get_string_member(item, "id"),
		                       json_object_get_string_member(item, "title"),
		                       json_object_get_string_member_with_default(item, "provider", ""));
		for (j = 0; tags != NULL && j < json_array_get_length(tags); j++)
			g_string_append_printf(line, "%s%s", j > 0 ? " " : "", json_array_get_string_element(tags, j));
		g_print("%s\n", line->str);
	}
}

static void
print_sessions(
	JsonNode *node
){
	JsonArray *array;
	guint i;

	if (!JSON_NODE_HOLDS_ARRAY(node))
	{
		print_json(node);
		return;
	}
	array = json_node_get_array(node);
	for (i = 0; i < json_array_get_length(array); i++)
	{
		JsonObject *s = json_array_get_object_element(array, i);
		g_autofree gchar *elapsed = format_duration(json_object_get_int_member_with_default(s, "elapsed", 0));

		g_print("%" G_GINT64_FORMAT "\t%s\t%s\tpid %" G_GINT64_FORMAT "\t%s\n",
		        json_object_get_int_member_with_default(s, "id", 0),
		        json_object_get_string_member_with_default(s, "title", json_object_get_string_member_with_default(s, "item_id", "")),
		        json_object_get_string_member_with_default(s, "state", "exited"),
		        json_object_get_int_member_with_default(s, "pid", 0), elapsed);
	}
}

/* text output unless -j/-p asked for JSON */
static void
print_result(
	const gchar *command,
	JsonNode    *node
){
	if (opt_json || opt_pretty)
	{
		print_json(node);
		return;
	}
	if (g_strcmp0(command, "list") == 0 || g_strcmp0(command, "search") == 0)
		print_items(node);
	else if (g_strcmp0(command, "sessions") == 0)
		print_sessions(node);
	else if (JSON_NODE_HOLDS_VALUE(node) && json_node_get_value_type(node) == G_TYPE_STRING)
		g_print("%s\n", json_node_get_string(node));
	else if (JSON_NODE_HOLDS_VALUE(node) && json_node_get_value_type(node) == G_TYPE_BOOLEAN)
		;   /* plain success */
	else
		print_json(node);
}

/* -- parameters -------------------------------------------------------------- */

/* "true"/"false"/numbers become JSON scalars; anything else a string */
static void
set_typed_member(
	JsonObject  *object,
	const gchar *key,
	const gchar *value
){
	gchar *end;
	gint64 number;

	if (g_strcmp0(value, "true") == 0 || g_strcmp0(value, "false") == 0)
	{
		json_object_set_boolean_member(object, key, g_strcmp0(value, "true") == 0);
		return;
	}
	number = g_ascii_strtoll(value, &end, 10);
	if (*value != '\0' && *end == '\0')
	{
		json_object_set_int_member(object, key, number);
		return;
	}
	json_object_set_string_member(object, key, value);
}

/* params from argv: one JSON object, or KEY=VALUE pairs */
static JsonObject *
parse_params(
	gint          argc,
	gchar       **argv,
	GError      **error
){
	JsonObject *params;
	gint i;

	if (argc == 1 && argv[0][0] == '{')
	{
		g_autoptr(JsonParser) parser = json_parser_new();
		JsonNode *root;

		if (!json_parser_load_from_data(parser, argv[0], -1, error))
			return NULL;
		root = json_parser_get_root(parser);
		if (!JSON_NODE_HOLDS_OBJECT(root))
		{
			g_set_error_literal(error, CTL_ERROR, CTL_EXIT_USAGE, "params must be a JSON object");
			return NULL;
		}
		return json_object_ref(json_node_get_object(root));
	}
	params = json_object_new();
	for (i = 0; i < argc; i++)
	{
		g_auto(GStrv) pair = g_strsplit(argv[i], "=", 2);

		if (pair[0] == NULL || pair[1] == NULL || *pair[0] == '\0')
		{
			g_set_error(error, CTL_ERROR, CTL_EXIT_USAGE, "'%s' is not KEY=VALUE", argv[i]);
			json_object_unref(params);
			return NULL;
		}
		set_typed_member(params, pair[0], pair[1]);
	}
	return params;
}

/* removes "--flag" from argv, returning whether it was there */
static gboolean
take_flag(
	gint         *argc,
	gchar       **argv,
	const gchar  *flag
){
	gint i;
	gint j;
	gboolean found;

	found = FALSE;
	for (i = 0, j = 0; i < *argc; i++)
	{
		if (g_strcmp0(argv[i], flag) == 0)
			found = TRUE;
		else
			argv[j++] = argv[i];
	}
	*argc = j;
	argv[j] = NULL;
	return found;
}

/* -- commands ---------------------------------------------------------------- */

static gint
call_and_print(
	CtlClient   *client,
	const gchar *command,
	const gchar *method,
	JsonObject  *params
){
	g_autoptr(GError) error = NULL;
	g_autoptr(JsonNode) result = NULL;

	result = ctl_client_call(client, method, params, &error);
	if (result == NULL)
		return report(error);
	print_result(command, result);
	return CTL_EXIT_OK;
}

static gint
usage(
	const gchar *message
){
	g_printerr("librelaunchctl: %s (see librelaunchctl --help)\n", message);
	return CTL_EXIT_USAGE;
}

/* watch [TOPIC...]: one event per line until the instance goes away */
static gint
cmd_watch(
	CtlClient  *client,
	gint        argc,
	gchar     **argv
){
	g_autoptr(GError) error = NULL;
	g_autoptr(JsonObject) params = json_object_new();
	g_autoptr(JsonNode) result = NULL;
	JsonArray *topics = json_array_new();
	gint i;

	for (i = 0; i < argc; i++)
		json_array_add_string_element(topics, argv[i]);
	json_object_set_array_member(params, "topics", topics);
	result = ctl_client_call(client, "events.subscribe", params, &error);
	if (result == NULL)
		return report(error);
	for (;;)
	{
		g_autoptr(JsonObject) event = ctl_client_next_event(client, &error);
		g_autoptr(JsonNode) node = NULL;
		g_autofree gchar *text = NULL;

		if (event == NULL)
			return report(error);
		node = json_node_init_object(json_node_alloc(), event);
		text = json_to_string(node, opt_pretty);
		g_print("%s\n", text);
	}
}

/* launch ITEM [PROFILE] [--wait] */
static gint
cmd_launch(
	CtlClient  *client,
	gint        argc,
	gchar     **argv
){
	g_autoptr(GError) error = NULL;
	g_autoptr(JsonObject) params = json_object_new();
	g_autoptr(JsonNode) session = NULL;
	gboolean wait;
	gint64 session_id;

	wait = take_flag(&argc, argv, "--wait");
	if (argc < 1 || argc > 2)
		return usage("launch ITEM [PROFILE] [--wait]");
	json_object_set_string_member(params, "item", argv[0]);
	if (argc == 2)
		json_object_set_string_member(params, "profile", argv[1]);
	if (wait)
	{
		g_autoptr(JsonObject) sub = json_object_new();
		g_autoptr(JsonNode) ok = NULL;
		JsonArray *topics = json_array_new();

		/* subscribe first so a quick exit cannot be missed */
		json_array_add_string_element(topics, "session");
		json_object_set_array_member(sub, "topics", topics);
		ok = ctl_client_call(client, "events.subscribe", sub, &error);
		if (ok == NULL)
			return report(error);
	}
	session = ctl_client_call(client, "launch", params, &error);
	if (session == NULL)
		return report(error);
	session_id = json_object_get_int_member_with_default(json_node_get_object(session), "id", -1);
	if (opt_json || opt_pretty)
		print_json(session);
	else
		g_print("session %" G_GINT64_FORMAT " (pid %" G_GINT64_FORMAT ")\n", session_id,
		        json_object_get_int_member_with_default(json_node_get_object(session), "pid", 0));
	if (!wait)
		return CTL_EXIT_OK;
	for (;;)
	{
		g_autoptr(JsonObject) event = ctl_client_next_event(client, &error);
		JsonObject *data;

		if (event == NULL)
			return report(error);
		if (g_strcmp0(json_object_get_string_member_with_default(event, "type", ""), "exited") != 0 ||
		    !JSON_NODE_HOLDS_OBJECT(json_object_get_member(event, "data")))
			continue;
		data = json_object_get_object_member(event, "data");
		if (json_object_get_int_member_with_default(data, "id", -2) == session_id)
		{
			gint64 status = json_object_get_int_member_with_default(data, "exit_status", 0);

			return status >= 0 && status < 256 ? (gint)status : CTL_EXIT_ERROR;
		}
	}
}

/* completion bash: commands and global options */
static gint
cmd_completion(
	gint    argc,
	gchar **argv
){
	if (argc != 1 || g_strcmp0(argv[0], "bash") != 0)
		return usage("completion bash");
	g_print("# librelaunchctl bash completion: eval \"$(librelaunchctl completion bash)\"\n"
	        "_librelaunchctl() {\n"
	        "\tlocal cur=\"${COMP_WORDS[COMP_CWORD]}\"\n"
	        "\tlocal commands='info methods call watch list search show launch stop sessions scan query tag untag note config ui run quit mcp completion'\n"
	        "\tif [[ ${COMP_CWORD} -eq 1 || ${COMP_WORDS[COMP_CWORD-1]} == -* ]]; then\n"
	        "\t\tmapfile -t COMPREPLY < <(compgen -W \"${commands} -S -i -j -p --version --license --help\" -- \"${cur}\")\n"
	        "\telif [[ ${COMP_WORDS[1]} == watch ]]; then\n"
	        "\t\tmapfile -t COMPREPLY < <(compgen -W 'item collection session scan config ui' -- \"${cur}\")\n"
	        "\telif [[ ${COMP_WORDS[1]} == call && ${COMP_CWORD} -eq 2 ]]; then\n"
	        "\t\tmapfile -t COMPREPLY < <(compgen -W \"$(librelaunchctl -j methods 2>/dev/null | grep -o '\\\"name\\\":\\\"[^\\\"]*' | cut -d'\\\"' -f4)\" -- \"${cur}\")\n"
	        "\tfi\n"
	        "}\n"
	        "complete -F _librelaunchctl librelaunchctl\n");
	return CTL_EXIT_OK;
}

/* dispatches COMMAND ARGS on a connected client */
static gint
run_command(
	CtlClient   *client,
	const gchar *command,
	gint         argc,
	gchar      **argv
){
	g_autoptr(JsonObject) params = json_object_new();
	g_autoptr(GError) error = NULL;

	if (g_strcmp0(command, "info") == 0)
		return call_and_print(client, command, "instance.info", NULL);
	if (g_strcmp0(command, "methods") == 0)
	{
		g_autoptr(JsonNode) result = ctl_client_call(client, "methods.list", NULL, &error);
		JsonArray *array;
		guint i;

		if (result == NULL)
			return report(error);
		if (opt_json || opt_pretty || !JSON_NODE_HOLDS_ARRAY(result))
		{
			print_json(result);
			return CTL_EXIT_OK;
		}
		array = json_node_get_array(result);
		for (i = 0; i < json_array_get_length(array); i++)
		{
			JsonObject *m = json_array_get_object_element(array, i);

			g_print("%-24s %s\n", json_object_get_string_member(m, "name"),
			        json_object_get_string_member_with_default(m, "description", ""));
		}
		return CTL_EXIT_OK;
	}
	if (g_strcmp0(command, "call") == 0)
	{
		g_autoptr(JsonObject) call_params = NULL;

		if (argc < 1)
			return usage("call METHOD [JSON | KEY=VALUE...]");
		call_params = parse_params(argc - 1, argv + 1, &error);
		if (call_params == NULL)
			return report(error);
		return call_and_print(client, command, argv[0], call_params);
	}
	if (g_strcmp0(command, "watch") == 0)
		return cmd_watch(client, argc, argv);
	if (g_strcmp0(command, "list") == 0)
	{
		g_autoptr(JsonObject) list_params = parse_params(argc, argv, &error);

		if (list_params == NULL)
			return report(error);
		return call_and_print(client, command, "items.list", list_params);
	}
	if (g_strcmp0(command, "search") == 0)
	{
		g_autofree gchar *text = NULL;

		if (argc < 1)
			return usage("search TEXT");
		text = g_strjoinv(" ", argv);
		json_object_set_string_member(params, "text", text);
		return call_and_print(client, command, "items.search", params);
	}
	if (g_strcmp0(command, "show") == 0)
	{
		if (argc != 1)
			return usage("show ITEM");
		json_object_set_string_member(params, "item", argv[0]);
		opt_pretty = opt_pretty || !opt_json;
		return call_and_print(client, command, "items.get", params);
	}
	if (g_strcmp0(command, "launch") == 0)
		return cmd_launch(client, argc, argv);
	if (g_strcmp0(command, "stop") == 0)
	{
		json_object_set_boolean_member(params, "force", take_flag(&argc, argv, "--force"));
		if (argc != 1)
			return usage("stop ITEM [--force]");
		json_object_set_string_member(params, "item", argv[0]);
		return call_and_print(client, command, "sessions.stop", params);
	}
	if (g_strcmp0(command, "sessions") == 0)
	{
		json_object_set_boolean_member(params, "history", take_flag(&argc, argv, "--history"));
		return call_and_print(client, command, "sessions.list", params);
	}
	if (g_strcmp0(command, "scan") == 0)
	{
		if (argc > 1)
			return usage("scan [PROVIDER]");
		if (argc == 1)
			json_object_set_string_member(params, "provider", argv[0]);
		return call_and_print(client, command, "scan", params);
	}
	if (g_strcmp0(command, "query") == 0)
	{
		g_autofree gchar *text = NULL;

		if (argc < 1)
			return usage("query LQL");
		text = g_strjoinv(" ", argv);
		json_object_set_string_member(params, "query", text);
		opt_pretty = opt_pretty || !opt_json;
		return call_and_print(client, command, "query", params);
	}
	if (g_strcmp0(command, "tag") == 0 || g_strcmp0(command, "untag") == 0)
	{
		if (argc != 2)
			return usage("tag ITEM TAG");
		json_object_set_string_member(params, "item", argv[0]);
		json_object_set_string_member(params, "tag", argv[1]);
		return call_and_print(client, command, g_strcmp0(command, "tag") == 0 ? "tags.add" : "tags.remove", params);
	}
	if (g_strcmp0(command, "fetch") == 0)
	{
		json_object_set_boolean_member(params, "force", take_flag(&argc, argv, "--force"));
		if (argc != 1)
			return usage("fetch ITEM [--force]");
		json_object_set_string_member(params, "item", argv[0]);
		return call_and_print(client, command, "metadata.fetch", params);
	}
	if (g_strcmp0(command, "note") == 0)
	{
		g_autofree gchar *text = NULL;

		if (argc < 2)
			return usage("note ITEM TEXT");
		text = g_strjoinv(" ", argv + 1);
		json_object_set_string_member(params, "item", argv[0]);
		json_object_set_string_member(params, "text", text);
		return call_and_print(client, command, "notes.add", params);
	}
	if (g_strcmp0(command, "config") == 0)
	{
		gboolean confirm = take_flag(&argc, argv, "--confirm");

		if (argc >= 1 && g_strcmp0(argv[0], "get") == 0 && argc <= 2)
		{
			if (argc == 2)
				json_object_set_string_member(params, "key", argv[1]);
			return call_and_print(client, command, "config.get", params);
		}
		if (argc == 3 && g_strcmp0(argv[0], "set") == 0)
		{
			json_object_set_string_member(params, "key", argv[1]);
			json_object_set_string_member(params, "value", argv[2]);
			json_object_set_boolean_member(params, "confirm", confirm);
			return call_and_print(client, command, "config.set", params);
		}
		return usage("config get [KEY] | config set KEY VALUE [--confirm]");
	}
	if (g_strcmp0(command, "ui") == 0)
	{
		if (argc < 1)
			return usage("ui show | ui METHOD [KEY=VALUE...]");
		{
			g_autofree gchar *method = g_strdup_printf("ui.%s", argv[0]);
			g_autoptr(JsonObject) ui_params = parse_params(argc - 1, argv + 1, &error);

			if (ui_params == NULL)
				return report(error);
			return call_and_print(client, command, method, ui_params);
		}
	}
	if (g_strcmp0(command, "run") == 0)
	{
		if (argc < 1 || argc > 2)
			return usage("run COMMAND [ARGUMENT]");
		json_object_set_string_member(params, "command", argv[0]);
		if (argc == 2)
			json_object_set_string_member(params, "argument", argv[1]);
		return call_and_print(client, command, "commands.run", params);
	}
	if (g_strcmp0(command, "quit") == 0)
		return call_and_print(client, command, "instance.quit", NULL);
	return usage("unknown command");
}

int
main(
	int    argc,
	char **argv
){
	g_autoptr(GOptionContext) context = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(CtlClient) client = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *description = NULL;
	const gchar *command;

	context = g_option_context_new("COMMAND [ARGS...] - drive a running librelaunch instance");
	g_option_context_add_main_entries(context, entries, NULL);
	g_option_context_set_strict_posix(context, TRUE);
	description = g_strdup_printf("%s\n%s", commands_text, examples_text);
	g_option_context_set_description(context, description);
	if (!g_option_context_parse(context, &argc, &argv, &error))
	{
		g_printerr("librelaunchctl: %s\n", error->message);
		return CTL_EXIT_USAGE;
	}
	if (opt_version)
	{
		g_print("librelaunchctl %s\n", LAUNCH_CTL_VERSION);
		return CTL_EXIT_OK;
	}
	if (opt_license)
	{
		g_print("%s", license_text);
		return CTL_EXIT_OK;
	}
	if (argc < 2)
	{
		g_autofree gchar *help = g_option_context_get_help(context, TRUE, NULL);

		g_printerr("%s", help);
		return CTL_EXIT_USAGE;
	}
	command = argv[1];
	path = ctl_socket_path(opt_socket, opt_instance);

	/* commands that need no connection */
	if (g_strcmp0(command, "completion") == 0)
		return cmd_completion(argc - 2, argv + 2);
	if (g_strcmp0(command, "mcp") == 0)
		return ctl_mcp_run(path);

	client = ctl_client_connect(path, &error);
	if (client == NULL)
		return report(error);
	return run_command(client, command, argc - 2, argv + 2);
}
