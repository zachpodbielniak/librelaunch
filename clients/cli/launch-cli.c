/* launch-cli.c - the CLI frontend: dispatch and output
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * `librelaunch VERB ...` runs here.  Output is a table on a terminal and
 * tab-separated values in a pipe, unless --format says otherwise; `fzf`
 * output puts the id first so `--with-nth=2..` hides it.
 */

#include <string.h>
#include <unistd.h>
#include "clients.h"
#include "launch-cli-private.h"

/* -- the frontend -------------------------------------------------------- */

#define LAUNCH_TYPE_CLI_FRONTEND (launch_cli_frontend_get_type ())
G_DECLARE_FINAL_TYPE(LaunchCliFrontend, launch_cli_frontend, LAUNCH, CLI_FRONTEND, LaunchFrontend)

struct _LaunchCliFrontend
{
	LaunchFrontend parent_instance;
};

G_DEFINE_FINAL_TYPE(LaunchCliFrontend, launch_cli_frontend, LAUNCH_TYPE_FRONTEND)

static const gchar *
cli_get_name(
	LaunchFrontend *frontend
){
	(void)frontend;
	return "cli";
}

static const gchar *
cli_get_description(
	LaunchFrontend *frontend
){
	(void)frontend;
	return "command line: list, search, show, launch, pick (fzf), query, ...";
}

const CliVerb *
cli_find_verb(
	const gchar *name
){
	guint i;

	for (i = 0; launch_cli_verbs[i].name != NULL; i++)
	{
		if (g_strcmp0(launch_cli_verbs[i].name, name) == 0)
			return &launch_cli_verbs[i];
	}
	return NULL;
}

static gboolean
cli_handles_verb(
	LaunchFrontend *frontend,
	const gchar    *verb
){
	(void)frontend;
	return cli_find_verb(verb) != NULL || g_strcmp0(verb, "help") == 0;
}

/* `librelaunch help` / the CLI with no verb: the verb list */
static gint
print_verbs(
	const gchar *program
){
	guint i;

	g_print("Usage: %s VERB [OPTIONS] [ARGS]\n\nVerbs:\n", program);
	for (i = 0; launch_cli_verbs[i].name != NULL; i++)
		g_print("  %-12s %s\n", launch_cli_verbs[i].name, launch_cli_verbs[i].summary);
	g_print("\n`%s VERB --help` shows a verb's options and examples.\n", program);
	return CLI_OK;
}

/*
 * cli_run:
 *
 * argv[0] is the program, argv[1] the verb (or nothing, which lists the
 * verbs).  Opens the library and the service, then hands the verb its
 * own argument vector (verb first).
 */
static gint
cli_run(
	LaunchFrontend  *frontend,
	LaunchApp       *app,
	gint             argc,
	gchar          **argv
){
	g_autoptr(GError) error = NULL;
	const CliVerb *verb;
	CliContext cli;

	(void)frontend;
	if (argc < 2 || g_strcmp0(argv[1], "help") == 0)
	{
		if (argc >= 3 && cli_find_verb(argv[2]) != NULL)
		{
			gchar *help_argv[3];

			help_argv[0] = argv[2];
			help_argv[1] = (gchar *)"--help";
			help_argv[2] = NULL;
			argc = 2;
			argv = help_argv;
			verb = cli_find_verb(argv[0]);
			memset(&cli, 0, sizeof(cli));
			return verb->func(&cli, argc, argv);
		}
		return print_verbs(argv[0]);
	}
	verb = cli_find_verb(argv[1]);
	if (verb == NULL)
	{
		g_printerr("%s: unknown verb '%s' (see %s help)\n", argv[0], argv[1], argv[0]);
		return CLI_USAGE;
	}

	if (!launch_app_startup(app, &error))
		return cli_report(error);
	memset(&cli, 0, sizeof(cli));
	cli.app = app;
	cli.config = launch_app_get_config(app);
	cli.library = launch_app_get_library(app);
	cli.service = launch_app_get_service(app);
	cli.program = argv[0];
	return verb->func(&cli, argc - 1, argv + 1);
}

static void
launch_cli_frontend_class_init(
	LaunchCliFrontendClass *klass
){
	LaunchFrontendClass *frontend_class;

	frontend_class = LAUNCH_FRONTEND_CLASS(klass);
	frontend_class->get_name = cli_get_name;
	frontend_class->get_description = cli_get_description;
	frontend_class->handles_verb = cli_handles_verb;
	frontend_class->run = cli_run;
}

static void
launch_cli_frontend_init(
	LaunchCliFrontend *self
){
	(void)self;
}

LaunchFrontend *
launch_cli_frontend_new(
	void
){
	return g_object_new(LAUNCH_TYPE_CLI_FRONTEND, NULL);
}

/* -- helpers ------------------------------------------------------------------ */

/* prints @error and maps its code to an exit status */
gint
cli_report(
	GError *error
){
	g_printerr("librelaunch: %s\n", error->message);
	if (error->domain == LAUNCH_ERROR)
	{
		switch (error->code)
		{
		case LAUNCH_ERROR_NOT_FOUND: return CLI_NOT_FOUND;
		case LAUNCH_ERROR_CONFLICT:  return CLI_CONFLICT;
		case LAUNCH_ERROR_INVALID:   return CLI_USAGE;
		default:                     break;
		}
	}
	return CLI_ERROR;
}

/*
 * cli_parse:
 *
 * A verb's own options: GOptionContext with the verb's summary and
 * examples in --help.  Returns FALSE (after printing why) on bad usage.
 */
gboolean
cli_parse(
	const CliVerb  *verb,
	GOptionEntry   *entries,
	const gchar    *description,
	gint           *argc,
	gchar        ***argv
){
	g_autoptr(GOptionContext) context = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *usage = NULL;

	usage = g_strdup_printf("%s %s", verb->name, verb->args);
	context = g_option_context_new(usage);
	g_option_context_set_summary(context, verb->summary);
	if (description != NULL)
		g_option_context_set_description(context, description);
	if (entries != NULL)
		g_option_context_add_main_entries(context, entries, NULL);
	if (!g_option_context_parse(context, argc, argv, &error))
	{
		g_printerr("librelaunch %s: %s\n", verb->name, error->message);
		return FALSE;
	}
	return TRUE;
}

/* --format: table, tsv, csv, json, yaml (and fzf for item lists) */
gboolean
cli_parse_format(
	const gchar *text,
	CliFormat   *format,
	gboolean     allow_fzf
){
	if (text == NULL)
	{
		*format = isatty(STDOUT_FILENO) ? CLI_FORMAT_TABLE : CLI_FORMAT_TSV;
		return TRUE;
	}
	if (g_strcmp0(text, "table") == 0)
		*format = CLI_FORMAT_TABLE;
	else if (g_strcmp0(text, "tsv") == 0)
		*format = CLI_FORMAT_TSV;
	else if (g_strcmp0(text, "csv") == 0)
		*format = CLI_FORMAT_CSV;
	else if (g_strcmp0(text, "json") == 0)
		*format = CLI_FORMAT_JSON;
	else if (g_strcmp0(text, "yaml") == 0)
		*format = CLI_FORMAT_YAML;
	else if (allow_fzf && g_strcmp0(text, "fzf") == 0)
		*format = CLI_FORMAT_FZF;
	else
	{
		g_printerr("librelaunch: unknown format '%s' (table, tsv, csv, json, yaml%s)\n", text,
		           allow_fzf ? ", fzf" : "");
		return FALSE;
	}
	return TRUE;
}

/* resolves an item argument, printing the problem; NULL with @status set */
LaunchItem *
cli_lookup(
	CliContext  *cli,
	const gchar *what,
	gint        *status
){
	g_autoptr(GError) error = NULL;
	LaunchItem *item;

	item = launch_library_lookup(cli->library, what, &error);
	if (item == NULL)
		*status = cli_report(error);
	return item;
}

gchar *
cli_format_duration(
	gint64 seconds
){
	if (seconds <= 0)
		return g_strdup("-");
	if (seconds < 60)
		return g_strdup_printf("%" G_GINT64_FORMAT "s", seconds);
	if (seconds < 3600)
		return g_strdup_printf("%" G_GINT64_FORMAT "m", seconds / 60);
	return g_strdup_printf("%" G_GINT64_FORMAT "h%02" G_GINT64_FORMAT "m", seconds / 3600, (seconds % 3600) / 60);
}

gchar *
cli_format_time(
	gint64 seconds
){
	g_autoptr(GDateTime) when = NULL;

	if (seconds <= 0)
		return g_strdup("never");
	when = g_date_time_new_from_unix_local(seconds);
	return g_date_time_format(when, "%Y-%m-%d %H:%M");
}

/* one item as a JSON object */
JsonNode *
cli_item_to_json(
	CliContext *cli,
	LaunchItem *item
){
	g_autoptr(JsonBuilder) builder = NULL;
	const gchar * const *tags;
	guint i;

	(void)cli;
	builder = json_builder_new();
	json_builder_begin_object(builder);
#define STR(key, value) json_builder_set_member_name(builder, key); json_builder_add_string_value(builder, value);
#define INT(key, value) json_builder_set_member_name(builder, key); json_builder_add_int_value(builder, value);
#define BOOL(key, value) json_builder_set_member_name(builder, key); json_builder_add_boolean_value(builder, value);
	STR("id", launch_item_get_id(item))
	STR("title", launch_item_get_title(item))
	STR("kind", launch_enum_to_nick(LAUNCH_TYPE_ITEM_KIND, launch_item_get_kind(item)))
	STR("provider", launch_item_get_provider(item))
	STR("provider_ref", launch_item_get_provider_ref(item))
	STR("icon", launch_item_get_icon(item))
	STR("description", launch_item_get_description(item))
	BOOL("favorite", launch_item_get_favorite(item))
	BOOL("hidden", launch_item_get_hidden(item))
	INT("rating", launch_item_get_rating(item))
	STR("status", launch_enum_to_nick(LAUNCH_TYPE_ITEM_STATUS, launch_item_get_status(item)))
	INT("added", launch_item_get_added(item))
	INT("last_played", launch_item_get_last_played(item))
	INT("playtime", launch_item_get_playtime(item))
	INT("launch_count", launch_item_get_launch_count(item))
#undef STR
#undef INT
#undef BOOL
	json_builder_set_member_name(builder, "tags");
	json_builder_begin_array(builder);
	tags = launch_item_get_tags(item);
	for (i = 0; tags[i] != NULL; i++)
		json_builder_add_string_value(builder, tags[i]);
	json_builder_end_array(builder);
	json_builder_end_object(builder);
	return json_builder_get_root(builder);
}

void
cli_print_json(
	JsonNode *node
){
	g_autofree gchar *text = NULL;

	text = json_to_string(node, TRUE);
	g_print("%s\n", text);
}

/* a scalar for YAML: plain when safe, else JSON-quoted (valid YAML) */
static void
cli_yaml_scalar(
	GString  *out,
	JsonNode *node
){
	g_autofree gchar *json = NULL;
	const gchar *text;
	const gchar *p;
	gboolean plain;

	if (JSON_NODE_HOLDS_NULL(node))
	{
		g_string_append(out, "null");
		return;
	}
	if (json_node_get_value_type(node) != G_TYPE_STRING)
	{
		json = json_to_string(node, FALSE);
		g_string_append(out, json);
		return;
	}
	text = json_node_get_string(node);
	plain = *text != '\0' && !g_ascii_isspace(*text) && strchr("-?:,[]{}#&*!|>'\"%@`~", *text) == NULL &&
	        g_strcmp0(text, "true") != 0 && g_strcmp0(text, "false") != 0 && g_strcmp0(text, "null") != 0 &&
	        !g_ascii_isdigit(*text);
	for (p = text; *p != '\0' && plain; p++)
		plain = *p != '\n' && *p != '#' && !(*p == ':' && (p[1] == ' ' || p[1] == '\0')) &&
		        !(*p == ' ' && p[1] == '\0');
	if (plain)
	{
		g_string_append(out, text);
		return;
	}
	json = json_to_string(node, FALSE);
	g_string_append(out, json);
}

/* renders @node as block YAML at @indent */
static void
cli_yaml_node(
	GString  *out,
	JsonNode *node,
	guint     indent,
	gboolean  in_list
){
	g_autofree gchar *pad = g_strnfill(indent, ' ');

	if (JSON_NODE_HOLDS_OBJECT(node))
	{
		JsonObject *object = json_node_get_object(node);
		g_autoptr(GList) members = json_object_get_members(object);
		GList *l;
		gboolean first = TRUE;

		if (members == NULL)
		{
			g_string_append(out, "{}\n");
			return;
		}
		for (l = members; l != NULL; l = l->next)
		{
			JsonNode *child = json_object_get_member(object, l->data);

			if (!(in_list && first))
				g_string_append(out, pad);
			first = FALSE;
			g_string_append_printf(out, "%s:", (const gchar *)l->data);
			if ((JSON_NODE_HOLDS_OBJECT(child) && json_object_get_size(json_node_get_object(child)) > 0) ||
			    (JSON_NODE_HOLDS_ARRAY(child) && json_array_get_length(json_node_get_array(child)) > 0))
			{
				g_string_append_c(out, '\n');
				cli_yaml_node(out, child, indent + 2, FALSE);
			}
			else if (JSON_NODE_HOLDS_ARRAY(child))
				g_string_append(out, " []\n");
			else if (JSON_NODE_HOLDS_OBJECT(child))
				g_string_append(out, " {}\n");
			else
			{
				g_string_append_c(out, ' ');
				cli_yaml_scalar(out, child);
				g_string_append_c(out, '\n');
			}
		}
		return;
	}
	if (JSON_NODE_HOLDS_ARRAY(node))
	{
		JsonArray *array = json_node_get_array(node);
		guint i;

		if (json_array_get_length(array) == 0)
		{
			g_string_append(out, "[]\n");
			return;
		}
		for (i = 0; i < json_array_get_length(array); i++)
		{
			JsonNode *child = json_array_get_element(array, i);

			g_string_append_printf(out, "%s- ", pad);
			if (JSON_NODE_HOLDS_OBJECT(child) || JSON_NODE_HOLDS_ARRAY(child))
				cli_yaml_node(out, child, indent + 2, TRUE);
			else
			{
				cli_yaml_scalar(out, child);
				g_string_append_c(out, '\n');
			}
		}
		return;
	}
	g_string_append(out, pad);
	cli_yaml_scalar(out, node);
	g_string_append_c(out, '\n');
}

void
cli_print_yaml(
	JsonNode *node
){
	GString *out;

	out = g_string_new(NULL);
	cli_yaml_node(out, node, 0, FALSE);
	g_print("%s", out->str);
	g_string_free(out, TRUE);
}

/* a cell padded to @width characters (UTF-8 aware), cut with an ellipsis */
static void
pad_cell(
	GString     *out,
	const gchar *text,
	guint        width
){
	glong len;

	len = g_utf8_strlen(text, -1);
	if ((guint)len > width)
	{
		const gchar *end = g_utf8_offset_to_pointer(text, width - 1);

		g_string_append_len(out, text, end - text);
		g_string_append(out, "…");
		return;
	}
	g_string_append(out, text);
	for (; (guint)len < width; len++)
		g_string_append_c(out, ' ');
}

/* items in the requested format */
void
cli_print_items(
	CliContext *cli,
	GListModel *items,
	CliFormat   format
){
	guint n;
	guint i;

	n = g_list_model_get_n_items(items);
	if (format == CLI_FORMAT_JSON || format == CLI_FORMAT_YAML)
	{
		g_autoptr(JsonNode) root = json_node_new(JSON_NODE_ARRAY);
		JsonArray *array = json_array_new();

		for (i = 0; i < n; i++)
		{
			g_autoptr(LaunchItem) item = g_list_model_get_item(items, i);

			json_array_add_element(array, cli_item_to_json(cli, item));
		}
		json_node_take_array(root, array);
		if (format == CLI_FORMAT_JSON)
			cli_print_json(root);
		else
			cli_print_yaml(root);
		return;
	}

	if (format == CLI_FORMAT_TABLE && n > 0)
	{
		GString *line = g_string_new(NULL);

		pad_cell(line, "TITLE", 36);
		g_string_append_c(line, ' ');
		pad_cell(line, "KIND", 5);
		g_string_append_c(line, ' ');
		pad_cell(line, "PROVIDER", 9);
		g_string_append_c(line, ' ');
		pad_cell(line, "PLAYED", 7);
		g_string_append_c(line, ' ');
		pad_cell(line, "TAGS", 24);
		g_string_append(line, " ID");
		g_print("%s\n", line->str);
		g_string_free(line, TRUE);
	}
	for (i = 0; i < n; i++)
	{
		g_autoptr(LaunchItem) item = g_list_model_get_item(items, i);
		g_autofree gchar *tags = g_strjoinv(format == CLI_FORMAT_FZF ? " #" : ",",
		                                    (gchar **)launch_item_get_tags(item));
		const gchar *kind = launch_enum_to_nick(LAUNCH_TYPE_ITEM_KIND, launch_item_get_kind(item));

		switch (format)
		{
		case CLI_FORMAT_FZF:
			/* id first: fzf --delimiter='\t' --with-nth=2.. hides it */
			g_print("%s\t%s\t[%s]\t%s%s\n", launch_item_get_id(item), launch_item_get_title(item),
			        launch_item_get_provider(item), *tags != '\0' ? "#" : "", tags);
			break;
		case CLI_FORMAT_CSV:
			{
				g_autofree gchar *title = g_strescape(launch_item_get_title(item), NULL);

				if (i == 0)
					g_print("id,title,kind,provider,tags\n");
				g_print("%s,\"%s\",%s,%s,\"%s\"\n", launch_item_get_id(item), title, kind,
				        launch_item_get_provider(item), tags);
			}
			break;
		case CLI_FORMAT_TABLE:
			{
				GString *line = g_string_new(NULL);
				g_autofree gchar *played = cli_format_duration(launch_item_get_playtime(item));
				g_autofree gchar *short_id = g_strndup(launch_item_get_id(item), 8);

				pad_cell(line, launch_item_get_title(item), 36);
				g_string_append_c(line, ' ');
				pad_cell(line, kind, 5);
				g_string_append_c(line, ' ');
				pad_cell(line, launch_item_get_provider(item), 9);
				g_string_append_c(line, ' ');
				pad_cell(line, played, 7);
				g_string_append_c(line, ' ');
				pad_cell(line, tags, 24);
				g_string_append_printf(line, " %s", short_id);
				g_print("%s\n", line->str);
				g_string_free(line, TRUE);
			}
			break;
		default:
			g_print("%s\t%s\t%s\t%s\t%s\n", launch_item_get_id(item), launch_item_get_title(item), kind,
			        launch_item_get_provider(item), tags);
			break;
		}
	}
}
