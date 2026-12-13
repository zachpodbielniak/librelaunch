/* launch-cli-verbs.c - the CLI's verbs
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Each verb parses its own options and calls the library or the service.
 * Item arguments accept an id, an 8+ character id prefix, or a title.
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <gio/gunixinputstream.h>
#include "launch-cli-private.h"

/* forward: the table at the bottom names every verb */
extern const CliVerb launch_cli_verbs[];

static const CliVerb *
verb(
	const gchar *name
){
	return cli_find_verb(name);
}

/* -- list / search ------------------------------------------------------------ */

/* descending orders; ties keep the title order (g_list_store_sort is stable) */
#define DESC(a, b) ((a) < (b) ? 1 : ((a) > (b) ? -1 : 0))

static gint
compare_last_played(
	gconstpointer a,
	gconstpointer b,
	gpointer      data
){
	(void)data;
	return DESC(launch_item_get_last_played((LaunchItem *)a), launch_item_get_last_played((LaunchItem *)b));
}

static gint
compare_added(
	gconstpointer a,
	gconstpointer b,
	gpointer      data
){
	(void)data;
	return DESC(launch_item_get_added((LaunchItem *)a), launch_item_get_added((LaunchItem *)b));
}

static gint
compare_playtime(
	gconstpointer a,
	gconstpointer b,
	gpointer      data
){
	(void)data;
	return DESC(launch_item_get_playtime((LaunchItem *)a), launch_item_get_playtime((LaunchItem *)b));
}

static gint
compare_rating(
	gconstpointer a,
	gconstpointer b,
	gpointer      data
){
	(void)data;
	return DESC(launch_item_get_rating((LaunchItem *)a), launch_item_get_rating((LaunchItem *)b));
}

static gint
verb_list(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autofree gchar *format_text = NULL;
	g_autofree gchar *kind = NULL;
	g_autofree gchar *provider = NULL;
	g_autofree gchar *tag = NULL;
	g_autofree gchar *collection = NULL;
	g_autofree gchar *sort = NULL;
	g_autoptr(GListStore) out = NULL;
	g_autoptr(GListModel) source = NULL;
	gboolean favorites = FALSE;
	gboolean hidden = FALSE;
	CliFormat format;
	gint kind_value = -1;
	guint i;
	GOptionEntry entries[] = {
		{ "format", 'f', 0, G_OPTION_ARG_STRING, &format_text, "table, tsv, csv, json, yaml or fzf", "FORMAT" },
		{ "kind", 'k', 0, G_OPTION_ARG_STRING, &kind, "Only this kind (app, game, rom, tool, link, movie, show, album)", "KIND" },
		{ "provider", 'P', 0, G_OPTION_ARG_STRING, &provider, "Only this provider", "ID" },
		{ "tag", 't', 0, G_OPTION_ARG_STRING, &tag, "Only items with this tag", "TAG" },
		{ "collection", 'c', 0, G_OPTION_ARG_STRING, &collection, "Only this collection's items", "NAME" },
		{ "favorites", 'F', 0, G_OPTION_ARG_NONE, &favorites, "Only favourites", NULL },
		{ "hidden", 'H', 0, G_OPTION_ARG_NONE, &hidden, "Include hidden items", NULL },
		{ "sort", 's', 0, G_OPTION_ARG_STRING, &sort, "title, last-played, added, playtime or rating", "KEY" },
		{ NULL }
	};

	if (!cli_parse(verb("list"), entries,
	               "Examples:\n"
	               "  librelaunch list\n"
	               "  librelaunch list --kind game --tag rpg --sort last-played\n"
	               "  librelaunch list --format=fzf | fzf --delimiter='\\t' --with-nth=2.. | cut -f1",
	               &argc, &argv) ||
	    !cli_parse_format(format_text, &format, TRUE))
		return CLI_USAGE;
	if (kind != NULL && !launch_enum_from_nick(LAUNCH_TYPE_ITEM_KIND, kind, &kind_value))
	{
		g_printerr("librelaunch list: unknown kind '%s'\n", kind);
		return CLI_USAGE;
	}

	if (collection != NULL)
	{
		g_autoptr(GError) error = NULL;
		LaunchCollection *found = launch_library_get_collection(cli->library, collection);

		if (found == NULL)
		{
			g_printerr("librelaunch: no collection '%s'\n", collection);
			return CLI_NOT_FOUND;
		}
		source = launch_library_list_collection_items(cli->library, launch_collection_get_id(found), &error);
		if (source == NULL)
			return cli_report(error);
	}
	else
		source = g_object_ref(G_LIST_MODEL(cli->library));

	/* filter */
	out = g_list_store_new(LAUNCH_TYPE_ITEM);
	for (i = 0; i < g_list_model_get_n_items(source); i++)
	{
		g_autoptr(LaunchItem) item = g_list_model_get_item(source, i);

		if (!hidden && !cli->config->ui.show_hidden && launch_item_get_hidden(item))
			continue;
		if (kind_value >= 0 && (gint)launch_item_get_kind(item) != kind_value)
			continue;
		if (provider != NULL && g_strcmp0(launch_item_get_provider(item), provider) != 0)
			continue;
		if (tag != NULL && !launch_item_has_tag(item, tag))
			continue;
		if (favorites && !launch_item_get_favorite(item))
			continue;
		g_list_store_append(out, item);
	}

	/* sort (the library is already by title); the rest newest/most first */
	if (sort == NULL && cli->config->ui.sort != NULL)
		sort = g_strdup(cli->config->ui.sort);
	if (sort != NULL && g_strcmp0(sort, "title") != 0)
	{
		GCompareDataFunc compare = NULL;

		if (g_strcmp0(sort, "last-played") == 0)
			compare = compare_last_played;
		else if (g_strcmp0(sort, "added") == 0)
			compare = compare_added;
		else if (g_strcmp0(sort, "playtime") == 0)
			compare = compare_playtime;
		else if (g_strcmp0(sort, "rating") == 0)
			compare = compare_rating;
		if (compare == NULL)
		{
			g_printerr("librelaunch list: unknown sort '%s'\n", sort);
			return CLI_USAGE;
		}
		g_list_store_sort(out, compare, NULL);
	}
	cli_print_items(cli, G_LIST_MODEL(out), format);
	return CLI_OK;
}

static gint
verb_search(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autofree gchar *format_text = NULL;
	g_autofree gchar *text = NULL;
	g_autoptr(GListModel) hits = NULL;
	g_autoptr(GError) error = NULL;
	CliFormat format;
	GOptionEntry entries[] = {
		{ "format", 'f', 0, G_OPTION_ARG_STRING, &format_text, "table, tsv, csv, json, yaml or fzf", "FORMAT" },
		{ NULL }
	};

	if (!cli_parse(verb("search"), entries,
	               "Searches titles, descriptions, tags and notes; every word matches as a prefix.\n\n"
	               "Examples:\n  librelaunch search half lif\n  librelaunch search roguelike --format=json",
	               &argc, &argv) ||
	    !cli_parse_format(format_text, &format, TRUE))
		return CLI_USAGE;
	text = g_strjoinv(" ", argv + 1);
	hits = launch_library_search(cli->library, text, &error);
	if (hits == NULL)
		return cli_report(error);
	cli_print_items(cli, hits, format);
	return g_list_model_get_n_items(hits) > 0 ? CLI_OK : CLI_NOT_FOUND;
}

/* -- show ------------------------------------------------------------------------ */

static JsonNode *
profile_to_json(
	LaunchProfile *profile
){
	g_autoptr(JsonBuilder) b = json_builder_new();
	const gchar * const *lists[3];
	const gchar *list_names[3] = { "args", "env", "wrappers" };
	guint i;
	guint j;

	json_builder_begin_object(b);
#define STR(key, value) json_builder_set_member_name(b, key); json_builder_add_string_value(b, value);
	STR("id", launch_profile_get_id(profile))
	STR("name", launch_profile_get_name(profile))
	json_builder_set_member_name(b, "default");
	json_builder_add_boolean_value(b, launch_profile_get_is_default(profile));
	STR("command", launch_profile_get_command(profile))
	STR("working_dir", launch_profile_get_working_dir(profile))
	STR("runner", launch_profile_get_runner(profile))
	STR("sandbox", launch_profile_get_sandbox(profile))
	STR("gpu", launch_profile_get_gpu(profile))
	STR("pre_launch", launch_profile_get_pre_launch(profile))
	STR("post_exit", launch_profile_get_post_exit(profile))
	STR("via_item", launch_profile_get_via_item(profile))
#undef STR
	lists[0] = launch_profile_get_args(profile);
	lists[1] = launch_profile_get_env(profile);
	lists[2] = launch_profile_get_wrappers(profile);
	for (i = 0; i < 3; i++)
	{
		json_builder_set_member_name(b, list_names[i]);
		json_builder_begin_array(b);
		for (j = 0; lists[i][j] != NULL; j++)
			json_builder_add_string_value(b, lists[i][j]);
		json_builder_end_array(b);
	}
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

static gint
verb_show(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autofree gchar *format_text = NULL;
	g_autofree gchar *profile_name = NULL;
	g_autoptr(GListModel) profiles = NULL;
	g_autoptr(GPtrArray) notes = NULL;
	g_autoptr(GPtrArray) links = NULL;
	g_autoptr(GPtrArray) meta = NULL;
	g_autoptr(GPtrArray) sessions = NULL;
	gboolean show_command = FALSE;
	CliFormat format;
	LaunchItem *item;
	gint status;
	guint i;
	GOptionEntry entries[] = {
		{ "format", 'f', 0, G_OPTION_ARG_STRING, &format_text, "table (text), json or yaml", "FORMAT" },
		{ "command", 'C', 0, G_OPTION_ARG_NONE, &show_command, "Print only the command that would run", NULL },
		{ "profile", 'p', 0, G_OPTION_ARG_STRING, &profile_name, "With --command: this profile", "NAME" },
		{ NULL }
	};

	if (!cli_parse(verb("show"), entries,
	               "Examples:\n  librelaunch show 'Half-Life 2'\n  librelaunch show hl2 --command -p gamescope\n"
	               "  librelaunch show 3f2a9c1e --format=json",
	               &argc, &argv) ||
	    !cli_parse_format(format_text, &format, FALSE))
		return CLI_USAGE;
	if (argc != 2)
	{
		g_printerr("librelaunch show: name one item\n");
		return CLI_USAGE;
	}
	status = CLI_OK;
	item = cli_lookup(cli, argv[1], &status);
	if (item == NULL)
		return status;

	if (show_command)
	{
		g_autoptr(LaunchProfile) profile = NULL;
		g_autoptr(LaunchCommand) command = NULL;
		g_autoptr(GError) error = NULL;
		g_autofree gchar *line = NULL;

		profile = launch_library_find_profile(cli->library, launch_item_get_id(item), profile_name, &error);
		if (profile == NULL)
			return cli_report(error);
		command = launch_service_build_command(cli->service, item, profile, &error);
		if (command == NULL)
			return cli_report(error);
		line = launch_command_to_string(command);
		g_print("%s\n", line);
		return CLI_OK;
	}

	profiles = launch_library_list_profiles(cli->library, launch_item_get_id(item));
	notes = launch_library_list_notes(cli->library, launch_item_get_id(item));
	links = launch_library_list_links(cli->library, launch_item_get_id(item));
	meta = launch_library_list_metadata(cli->library, launch_item_get_id(item));
	sessions = launch_library_list_sessions(cli->library, launch_item_get_id(item), 5);

	if (format == CLI_FORMAT_JSON || format == CLI_FORMAT_YAML)
	{
		g_autoptr(JsonNode) root = cli_item_to_json(cli, item);
		JsonObject *object = json_node_get_object(root);
		JsonArray *array;
		JsonObject *meta_object;

		array = json_array_new();
		for (i = 0; i < g_list_model_get_n_items(profiles); i++)
		{
			g_autoptr(LaunchProfile) profile = g_list_model_get_item(profiles, i);

			json_array_add_element(array, profile_to_json(profile));
		}
		json_object_set_array_member(object, "profiles", array);
		array = json_array_new();
		for (i = 0; i < notes->len; i++)
			json_array_add_string_element(array, ((LaunchNote *)g_ptr_array_index(notes, i))->text);
		json_object_set_array_member(object, "notes", array);
		array = json_array_new();
		for (i = 0; i < links->len; i++)
		{
			LaunchLink *link = g_ptr_array_index(links, i);
			JsonObject *entry = json_object_new();

			json_object_set_string_member(entry, "url", link->url);
			json_object_set_string_member(entry, "label", link->label);
			json_object_set_string_member(entry, "kind", link->kind);
			json_array_add_object_element(array, entry);
		}
		json_object_set_array_member(object, "links", array);
		meta_object = json_object_new();
		for (i = 0; i < meta->len; i++)
		{
			LaunchMetadataEntry *entry = g_ptr_array_index(meta, i);

			json_object_set_string_member(meta_object, entry->key, entry->value);
		}
		json_object_set_object_member(object, "metadata", meta_object);
		if (format == CLI_FORMAT_JSON)
			cli_print_json(root);
		else
			cli_print_yaml(root);
		return CLI_OK;
	}

	/* text: a compact card, good in an fzf preview window */
	{
		g_autofree gchar *played = cli_format_duration(launch_item_get_playtime(item));
		g_autofree gchar *last = cli_format_time(launch_item_get_last_played(item));
		g_autofree gchar *tags = g_strjoinv(", ", (gchar **)launch_item_get_tags(item));

		g_print("%s\n", launch_item_get_title(item));
		g_print("  %s via %s%s%s\n", launch_enum_to_nick(LAUNCH_TYPE_ITEM_KIND, launch_item_get_kind(item)),
		        launch_item_get_provider(item), *launch_item_get_provider_ref(item) != '\0' ? ": " : "",
		        launch_item_get_provider_ref(item));
		if (*launch_item_get_description(item) != '\0')
			g_print("  %s\n", launch_item_get_description(item));
		g_print("  played %s in %u sessions, last %s\n", played, launch_item_get_launch_count(item), last);
		if (launch_item_get_rating(item) > 0 || launch_item_get_favorite(item) ||
		    launch_item_get_status(item) != LAUNCH_ITEM_STATUS_NONE)
			g_print("  %s%srating %u/10, %s\n", launch_item_get_favorite(item) ? "★ favourite, " : "", "",
			        launch_item_get_rating(item),
			        launch_enum_to_nick(LAUNCH_TYPE_ITEM_STATUS, launch_item_get_status(item)));
		if (*tags != '\0')
			g_print("  tags: %s\n", tags);
		g_print("  id: %s\n", launch_item_get_id(item));
	}
	g_print("\nProfiles:\n");
	for (i = 0; i < g_list_model_get_n_items(profiles); i++)
	{
		g_autoptr(LaunchProfile) profile = g_list_model_get_item(profiles, i);
		g_autoptr(LaunchCommand) command = launch_service_build_command(cli->service, item, profile, NULL);
		g_autofree gchar *line = command != NULL ? launch_command_to_string(command) : g_strdup("(cannot build)");

		g_print("  %s %s\n    %s\n", launch_profile_get_is_default(profile) ? "*" : " ",
		        launch_profile_get_name(profile), line);
	}
	if (notes->len > 0)
	{
		g_print("\nNotes:\n");
		for (i = 0; i < notes->len; i++)
		{
			LaunchNote *note = g_ptr_array_index(notes, i);
			g_autofree gchar *when = cli_format_time(note->created);

			g_print("  [%" G_GINT64_FORMAT ", %s] %s\n", note->id, when, note->text);
		}
	}
	if (links->len > 0)
	{
		g_print("\nLinks:\n");
		for (i = 0; i < links->len; i++)
		{
			LaunchLink *link = g_ptr_array_index(links, i);

			g_print("  [%" G_GINT64_FORMAT "] %s %s%s\n", link->id, link->url, link->label,
			        *link->kind != '\0' ? "" : "");
		}
	}
	if (meta->len > 0)
	{
		g_print("\nMetadata:\n");
		for (i = 0; i < meta->len; i++)
		{
			LaunchMetadataEntry *entry = g_ptr_array_index(meta, i);

			g_print("  %s: %s (%s)\n", entry->key, entry->value, entry->source);
		}
	}
	if (sessions->len > 0)
	{
		g_print("\nRecent sessions:\n");
		for (i = 0; i < sessions->len; i++)
		{
			LaunchSessionRecord *record = g_ptr_array_index(sessions, i);
			g_autofree gchar *when = cli_format_time(record->started);
			g_autofree gchar *duration = cli_format_duration(record->ended > 0 ? record->ended - record->started : 0);

			g_print("  %s  %s  exit %d\n", when, duration, record->exit_status);
		}
	}
	return CLI_OK;
}

/* -- launch / pick ------------------------------------------------------------------ */

typedef struct
{
	GMainLoop *loop;
	gint       status;
} WaitState;

static void
on_session_exited(
	LaunchSession *session,
	gpointer       user_data
){
	WaitState *state = user_data;

	state->status = launch_session_get_exit_status(session);
	g_main_loop_quit(state->loop);
}

/* launches and, unless detached, stays until the session ends */
static gint
launch_and_wait(
	CliContext  *cli,
	LaunchItem  *item,
	const gchar *profile,
	gboolean     detach,
	gboolean     quiet
){
	g_autoptr(GError) error = NULL;
	g_autoptr(JsonObject) forwarded = NULL;
	LaunchSession *session;
	WaitState state;
	gint status;

	/* a running instance (GTK or --daemon) owns session tracking: hand it over */
	status = -1;
	if (launch_control_forward_launch(launch_item_get_id(item), profile, !detach, &forwarded, &status, &error))
	{
		if (!quiet)
		{
			g_printerr("librelaunch: launched %s through the running instance (pid %" G_GINT64_FORMAT ")\n",
			           launch_item_get_title(item), json_object_get_int_member_with_default(forwarded, "pid", 0));
			if (!detach)
				g_printerr("librelaunch: %s exited with status %d\n", launch_item_get_title(item), status);
		}
		return CLI_OK;
	}
	if (!g_error_matches(error, LAUNCH_ERROR, LAUNCH_ERROR_NO_INSTANCE))
		return cli_report(error);
	g_clear_error(&error);

	session = launch_service_launch(cli->service, item, profile, &error);
	if (session == NULL)
		return cli_report(error);
	if (!quiet)
		g_printerr("librelaunch: launched %s (pid %d%s%s)\n", launch_item_get_title(item),
		           launch_session_get_pid(session), launch_session_get_scope(session) != NULL ? ", " : "",
		           launch_session_get_scope(session) != NULL ? launch_session_get_scope(session) : "");
	if (detach)
		return CLI_OK;

	/* stay to record the end and the playtime */
	state.loop = g_main_loop_new(NULL, FALSE);
	state.status = -1;
	g_signal_connect(session, "exited", G_CALLBACK(on_session_exited), &state);
	if (launch_session_get_state(session) == LAUNCH_SESSION_RUNNING)
		g_main_loop_run(state.loop);
	else
		state.status = launch_session_get_exit_status(session);
	g_main_loop_unref(state.loop);
	if (!quiet)
		g_printerr("librelaunch: %s exited with status %d\n", launch_item_get_title(item), state.status);
	return CLI_OK;
}

static gint
verb_launch(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autofree gchar *profile = NULL;
	gboolean detach = FALSE;
	gboolean dry_run = FALSE;
	gboolean quiet = FALSE;
	LaunchItem *item;
	gint status;
	GOptionEntry entries[] = {
		{ "profile", 'p', 0, G_OPTION_ARG_STRING, &profile, "Launch with this profile (name or id)", "NAME" },
		{ "detach", 'd', 0, G_OPTION_ARG_NONE, &detach, "Return at once (the session's end is not recorded)", NULL },
		{ "dry-run", 'n', 0, G_OPTION_ARG_NONE, &dry_run, "Print the command instead of running it", NULL },
		{ "quiet", 'q', 0, G_OPTION_ARG_NONE, &quiet, "No status messages", NULL },
		{ NULL }
	};

	if (!cli_parse(verb("launch"), entries,
	               "Runs the item and stays until it exits, so the session and playtime are recorded.\n\n"
	               "Examples:\n  librelaunch launch 'Half-Life 2'\n  librelaunch launch hl2 -p 'gamescope 1440p'\n"
	               "  librelaunch launch Krita --detach\n  librelaunch launch hl2 --dry-run",
	               &argc, &argv))
		return CLI_USAGE;
	if (argc != 2)
	{
		g_printerr("librelaunch launch: name one item\n");
		return CLI_USAGE;
	}
	status = CLI_OK;
	item = cli_lookup(cli, argv[1], &status);
	if (item == NULL)
		return status;
	if (dry_run)
	{
		g_autoptr(LaunchProfile) chosen = NULL;
		g_autoptr(LaunchCommand) command = NULL;
		g_autoptr(GError) error = NULL;
		g_autofree gchar *line = NULL;

		chosen = launch_library_find_profile(cli->library, launch_item_get_id(item), profile, &error);
		if (chosen == NULL)
			return cli_report(error);
		command = launch_service_build_command(cli->service, item, chosen, &error);
		if (command == NULL)
			return cli_report(error);
		line = launch_command_to_string(command);
		g_print("%s\n", line);
		return CLI_OK;
	}
	return launch_and_wait(cli, item, profile, detach, quiet);
}

/*
 * verb_stop:
 *
 * Running sessions live in the primary instance (GTK or --daemon), so
 * stopping one is a request to it.
 */
static gint
verb_stop(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autoptr(LaunchControlClient) client = NULL;
	g_autoptr(JsonObject) params = NULL;
	g_autoptr(JsonNode) result = NULL;
	g_autoptr(GError) error = NULL;
	gboolean force = FALSE;
	LaunchItem *item;
	gint status;
	GOptionEntry entries[] = {
		{ "force", 'f', 0, G_OPTION_ARG_NONE, &force, "Kill at once instead of asking it to quit", NULL },
		{ NULL }
	};

	if (!cli_parse(verb("stop"), entries,
	               "Stops an item's running session in the running instance (librelaunch or --daemon).\n\n"
	               "Examples:\n  librelaunch stop 'Half-Life 2'\n  librelaunch stop hl2 --force",
	               &argc, &argv))
		return CLI_USAGE;
	if (argc != 2)
	{
		g_printerr("librelaunch stop: name one item\n");
		return CLI_USAGE;
	}
	status = CLI_OK;
	item = cli_lookup(cli, argv[1], &status);
	if (item == NULL)
		return status;
	client = launch_control_client_connect(NULL, &error);
	if (client == NULL)
		return cli_report(error);
	params = json_object_new();
	json_object_set_string_member(params, "item", launch_item_get_id(item));
	json_object_set_boolean_member(params, "force", force);
	result = launch_control_client_call(client, "sessions.stop", params, &error);
	if (result == NULL)
		return cli_report(error);
	return CLI_OK;
}

/*
 * verb_pick:
 *
 * Lists items in fzf format into fzf (with `librelaunch show` as the
 * preview) and launches what was picked.
 */
static gint
verb_pick(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autofree gchar *profile = NULL;
	g_autofree gchar *fzf = NULL;
	g_autofree gchar *preview = NULL;
	g_autofree gchar *query = NULL;
	g_autofree gchar *picked = NULL;
	g_autoptr(GSubprocess) process = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(GListModel) items = NULL;
	gboolean print_only = FALSE;
	gboolean detach = FALSE;
	GString *input;
	LaunchItem *item;
	guint i;
	GOptionEntry entries[] = {
		{ "profile", 'p', 0, G_OPTION_ARG_STRING, &profile, "Launch with this profile", "NAME" },
		{ "print", 0, 0, G_OPTION_ARG_NONE, &print_only, "Print the picked id instead of launching", NULL },
		{ "detach", 'd', 0, G_OPTION_ARG_NONE, &detach, "Return as soon as it started", NULL },
		{ "query", 'q', 0, G_OPTION_ARG_STRING, &query, "Pick from an LQL query's items", "LQL" },
		{ NULL }
	};

	if (!cli_parse(verb("pick"), entries,
	               "Needs fzf.\n\nExamples:\n  librelaunch pick\n  librelaunch pick --detach\n"
	               "  librelaunch pick --query 'items | filter kind == \"game\" | sort last_played DESC'\n"
	               "  librelaunch launch \"$(librelaunch pick --print)\" -p safe",
	               &argc, &argv))
		return CLI_USAGE;
	fzf = g_find_program_in_path("fzf");
	if (fzf == NULL)
	{
		g_printerr("librelaunch pick: fzf is not installed; the same without it:\n"
		           "  %s list --format=fzf | your-picker | cut -f1 | xargs %s launch\n", cli->program, cli->program);
		return CLI_ERROR;
	}

	if (query != NULL)
	{
		items = launch_query_items(cli->library, query, &error);
		if (items == NULL)
			return cli_report(error);
	}
	else
		items = g_object_ref(G_LIST_MODEL(cli->library));

	/* the same lines `list --format=fzf` prints */
	input = g_string_new(NULL);
	for (i = 0; i < g_list_model_get_n_items(items); i++)
	{
		g_autoptr(LaunchItem) candidate = g_list_model_get_item(items, i);
		g_autofree gchar *tags = g_strjoinv(" #", (gchar **)launch_item_get_tags(candidate));

		if (launch_item_get_hidden(candidate) && !cli->config->ui.show_hidden)
			continue;
		g_string_append_printf(input, "%s\t%s\t[%s]\t%s%s\n", launch_item_get_id(candidate),
		                       launch_item_get_title(candidate), launch_item_get_provider(candidate),
		                       *tags != '\0' ? "#" : "", tags);
	}

	preview = g_strdup_printf("%s show {1}", cli->program);
	process = g_subprocess_new(G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE, &error, fzf,
	                           "--delimiter=\t", "--with-nth=2..", "--prompt=launch> ", "--preview", preview,
	                           "--preview-window=right,50%,wrap", NULL);
	if (process == NULL)
	{
		g_string_free(input, TRUE);
		return cli_report(error);
	}
	if (!g_subprocess_communicate_utf8(process, input->str, NULL, &picked, NULL, &error))
	{
		g_string_free(input, TRUE);
		return cli_report(error);
	}
	g_string_free(input, TRUE);
	if (picked == NULL || *picked == '\0')
		return CLI_NOT_FOUND; /* cancelled */
	*strchr(picked, '\t') = '\0';

	if (print_only)
	{
		g_print("%s\n", picked);
		return CLI_OK;
	}
	item = launch_library_get_item_by_id(cli->library, picked);
	if (item == NULL)
		return CLI_NOT_FOUND;
	return launch_and_wait(cli, item, profile, detach, FALSE);
}

/* -- scan ------------------------------------------------------------------------- */

typedef struct
{
	GMainLoop *loop;
	guint      added;
	guint      updated;
	GError    *error;
} ScanState;

static void
on_scan(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	ScanState *state = user_data;

	launch_service_scan_finish(LAUNCH_SERVICE(source), result, &state->added, &state->updated, &state->error);
	g_main_loop_quit(state->loop);
}

static gint
verb_scan(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	ScanState state;
	gint status;

	if (!cli_parse(verb("scan"), NULL,
	               "Scans every enabled provider, or the one named (even when disabled).\n\n"
	               "Examples:\n  librelaunch scan\n  librelaunch scan appimage",
	               &argc, &argv))
		return CLI_USAGE;
	memset(&state, 0, sizeof(state));
	state.loop = g_main_loop_new(NULL, FALSE);
	launch_service_scan_async(cli->service, argc > 1 ? argv[1] : NULL, NULL, on_scan, &state);
	g_main_loop_run(state.loop);
	g_main_loop_unref(state.loop);
	if (state.error != NULL)
	{
		status = cli_report(state.error);
		g_error_free(state.error);
		return status;
	}
	g_print("%u added, %u updated\n", state.added, state.updated);
	return CLI_OK;
}

/* -- random ------------------------------------------------------------------------- */

/*
 * random: one item to play, the backlog and the never-played first
 * (launch_library_pick_random()); --any picks from everything, --launch
 * runs it as `launch` would
 */
static gint
verb_random(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autofree gchar *format_text = NULL;
	g_autofree gchar *kind = NULL;
	g_autofree gchar *tag = NULL;
	g_autoptr(GListStore) from = NULL;
	g_autoptr(GListStore) out = NULL;
	g_autoptr(LaunchItem) picked = NULL;
	gboolean any = FALSE;
	gboolean launch = FALSE;
	gint kind_value = -1;
	CliFormat format;
	guint i;
	GOptionEntry entries[] = {
		{ "kind", 'k', 0, G_OPTION_ARG_STRING, &kind, "Only this kind (app, game, rom, tool, link, ...)", "KIND" },
		{ "tag", 't', 0, G_OPTION_ARG_STRING, &tag, "Only items with this tag", "TAG" },
		{ "any", 'a', 0, G_OPTION_ARG_NONE, &any, "Pick from everything, not the never played first", NULL },
		{ "launch", 'l', 0, G_OPTION_ARG_NONE, &launch, "Launch it (as `launch` does)", NULL },
		{ "format", 'f', 0, G_OPTION_ARG_STRING, &format_text, "table, tsv, csv, json, yaml or fzf", "FORMAT" },
		{ NULL }
	};

	if (!cli_parse(verb("random"), entries,
	               "Picks one item at random: from the backlog first (status backlog, never launched), then from\n"
	               "what was never launched, then from everything. Hidden items are never picked.\n\n"
	               "Examples:\n  librelaunch random --kind game\n  librelaunch random --tag co-op --launch\n"
	               "  librelaunch random --any --format json",
	               &argc, &argv) ||
	    !cli_parse_format(format_text, &format, TRUE))
		return CLI_USAGE;
	if (argc != 1)
	{
		g_printerr("librelaunch random: takes no arguments (see --help)\n");
		return CLI_USAGE;
	}
	if (kind != NULL && !launch_enum_from_nick(LAUNCH_TYPE_ITEM_KIND, kind, &kind_value))
	{
		g_printerr("librelaunch random: unknown kind '%s'\n", kind);
		return CLI_USAGE;
	}

	/* what may be picked */
	from = g_list_store_new(LAUNCH_TYPE_ITEM);
	for (i = 0; i < g_list_model_get_n_items(G_LIST_MODEL(cli->library)); i++)
	{
		g_autoptr(LaunchItem) item = g_list_model_get_item(G_LIST_MODEL(cli->library), i);

		if (kind_value >= 0 && (gint)launch_item_get_kind(item) != kind_value)
			continue;
		if (tag != NULL && !launch_item_has_tag(item, tag))
			continue;
		g_list_store_append(from, item);
	}
	picked = launch_library_pick_random(cli->library, G_LIST_MODEL(from), !any);
	if (picked == NULL)
	{
		g_printerr("librelaunch random: nothing to pick from\n");
		return CLI_NOT_FOUND;
	}
	if (launch)
	{
		gchar *launch_argv[3];

		launch_argv[0] = (gchar *)"launch";
		launch_argv[1] = (gchar *)launch_item_get_id(picked);
		launch_argv[2] = NULL;
		return verb_launch(cli, 2, launch_argv);
	}
	out = g_list_store_new(LAUNCH_TYPE_ITEM);
	g_list_store_append(out, picked);
	cli_print_items(cli, G_LIST_MODEL(out), format);
	return CLI_OK;
}

/* -- art ---------------------------------------------------------------------------- */

typedef struct
{
	GMainLoop  *loop;
	GPtrArray  *choices;
	gchar     **warnings;
	gchar      *path;
	GError     *error;
} ArtWait;

static void
on_art_choices(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	ArtWait *wait = user_data;

	wait->choices = launch_metadata_fetcher_list_artwork_finish(LAUNCH_METADATA_FETCHER(source), result, &wait->warnings,
	                                                            &wait->error);
	g_main_loop_quit(wait->loop);
}

static void
on_art_downloaded(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	ArtWait *wait = user_data;

	wait->path = launch_metadata_fetcher_download_finish(LAUNCH_METADATA_FETCHER(source), result, &wait->error);
	g_main_loop_quit(wait->loop);
}

/*
 * art: the images the sources offer for an item, numbered; --set N (or
 * a URL, or a local file) makes one the item's own
 */
static gint
verb_art(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autofree gchar *kind_text = NULL;
	g_autofree gchar *search = NULL;
	g_autofree gchar *set = NULL;
	g_autofree gchar *format_text = NULL;
	g_autofree gchar *url = NULL;
	g_autofree gchar *path = NULL;
	LaunchMetadataFetcher *fetcher = launch_service_get_metadata(cli->service);
	CliFormat format;
	ArtWait wait;
	LaunchItem *item;
	gint kind = LAUNCH_ARTWORK_COVER;
	gint status;
	guint i;
	GOptionEntry entries[] = {
		{ "kind", 'k', 0, G_OPTION_ARG_STRING, &kind_text, "cover (default), hero, logo or icon", "KIND" },
		{ "search", 's', 0, G_OPTION_ARG_STRING, &search, "Look up another title", "TITLE" },
		{ "set", 0, 0, G_OPTION_ARG_STRING, &set, "Use choice N, an image URL or a local file", "N|URL|FILE" },
		{ "format", 'f', 0, G_OPTION_ARG_STRING, &format_text, "table, tsv, json or yaml", "FORMAT" },
		{ NULL }
	};

	if (!cli_parse(verb("art"), entries,
	               "Lists the images the metadata sources offer for an item (SteamGridDB for any game, with a key;\n"
	               "Steam's library art for Steam games), numbered; --set makes one the item's own, which no fetch\n"
	               "replaces. --set also takes an image URL or a local file.\n\n"
	               "Examples:\n  librelaunch art 'Half-Life 2'\n  librelaunch art 'Half-Life 2' --set 3\n"
	               "  librelaunch art Quake --search 'Quake (1996)' --kind hero\n"
	               "  librelaunch art 'My Game' --set ~/Pictures/my-game-cover.png",
	               &argc, &argv) ||
	    !cli_parse_format(format_text, &format, FALSE))
		return CLI_USAGE;
	if (argc != 2)
	{
		g_printerr("librelaunch art: name one item\n");
		return CLI_USAGE;
	}
	if (kind_text != NULL && !launch_enum_from_nick(LAUNCH_TYPE_ARTWORK_KIND, kind_text, &kind))
	{
		g_printerr("librelaunch art: unknown kind '%s' (cover, hero, logo, icon)\n", kind_text);
		return CLI_USAGE;
	}
	status = CLI_OK;
	item = cli_lookup(cli, argv[1], &status);
	if (item == NULL)
		return status;
	memset(&wait, 0, sizeof(wait));
	wait.loop = g_main_loop_new(NULL, FALSE);

	/* --set FILE / URL: no listing needed */
	if (set != NULL && !g_ascii_isdigit(set[0]))
	{
		g_autofree gchar *expanded = launch_config_expand_path(set);

		if (expanded != NULL && g_file_test(expanded, G_FILE_TEST_IS_REGULAR))
			path = g_steal_pointer(&expanded);
		else if (g_uri_peek_scheme(set) != NULL)
			url = g_strdup(set);
		else
		{
			g_main_loop_unref(wait.loop);
			g_printerr("librelaunch art: %s is neither a choice number, a URL nor a file\n", set);
			return CLI_USAGE;
		}
	}
	else
	{
		launch_metadata_fetcher_list_artwork_async(fetcher, item, (LaunchArtworkKind)kind, search, NULL, on_art_choices,
		                                           &wait);
		g_main_loop_run(wait.loop);
		for (i = 0; wait.warnings != NULL && wait.warnings[i] != NULL; i++)
			g_printerr("librelaunch art: %s\n", wait.warnings[i]);
		g_strfreev(wait.warnings);
		if (wait.choices == NULL)
		{
			g_main_loop_unref(wait.loop);
			return cli_report(wait.error);
		}
		if (set == NULL)
		{
			JsonArray *array = json_array_new();

			for (i = 0; i < wait.choices->len; i++)
			{
				LaunchArtworkChoice *choice = g_ptr_array_index(wait.choices, i);

				if (format == CLI_FORMAT_JSON || format == CLI_FORMAT_YAML)
				{
					JsonObject *object = json_object_new();

					json_object_set_int_member(object, "n", i + 1);
					json_object_set_string_member(object, "source", choice->source);
					json_object_set_string_member(object, "url", choice->url);
					if (choice->thumb != NULL)
						json_object_set_string_member(object, "thumb", choice->thumb);
					json_object_set_int_member(object, "width", choice->width);
					json_object_set_int_member(object, "height", choice->height);
					if (choice->label != NULL)
						json_object_set_string_member(object, "label", choice->label);
					json_array_add_object_element(array, object);
				}
				else if (format == CLI_FORMAT_TSV)
					g_print("%u\t%s\t%d\t%d\t%s\n", i + 1, choice->source, choice->width, choice->height, choice->url);
				else
					g_print("%3u  %-12s %5dx%-5d %s%s%s\n", i + 1, choice->source, choice->width, choice->height,
					        choice->url, choice->label != NULL ? "  " : "", choice->label != NULL ? choice->label : "");
			}
			if (format == CLI_FORMAT_JSON || format == CLI_FORMAT_YAML)
			{
				g_autoptr(JsonNode) node = json_node_alloc();

				json_node_init_array(node, array);
				if (format == CLI_FORMAT_JSON)
					cli_print_json(node);
				else
					cli_print_yaml(node);
			}
			json_array_unref(array);
			status = wait.choices->len > 0 ? CLI_OK : CLI_NOT_FOUND;
			g_ptr_array_unref(wait.choices);
			g_main_loop_unref(wait.loop);
			return status;
		}
		/* --set N */
		{
			guint64 n = g_ascii_strtoull(set, NULL, 10);

			if (n < 1 || n > wait.choices->len)
			{
				g_printerr("librelaunch art: there is no choice %s (1 to %u)\n", set, wait.choices->len);
				g_ptr_array_unref(wait.choices);
				g_main_loop_unref(wait.loop);
				return CLI_NOT_FOUND;
			}
			url = g_strdup(((LaunchArtworkChoice *)g_ptr_array_index(wait.choices, n - 1))->url);
			g_ptr_array_unref(wait.choices);
		}
	}

	/* a URL into the cache, then the item's own */
	if (url != NULL)
	{
		launch_metadata_fetcher_download_async(fetcher, url, NULL, on_art_downloaded, &wait);
		g_main_loop_run(wait.loop);
		if (wait.path == NULL)
		{
			g_main_loop_unref(wait.loop);
			return cli_report(wait.error);
		}
		path = wait.path;
	}
	g_main_loop_unref(wait.loop);
	{
		g_autoptr(GError) error = NULL;

		if (!launch_library_set_artwork(cli->library, launch_item_get_id(item), (LaunchArtworkKind)kind, path, url,
		                                "user", &error))
			return cli_report(error);
	}
	g_print("%s\n", path);
	return CLI_OK;
}

/* -- stats -------------------------------------------------------------------------- */

/* "6h 52m" */
static gchar *
hours_minutes(
	gint64 seconds
){
	return g_strdup_printf("%" G_GINT64_FORMAT "h %02" G_GINT64_FORMAT "m", seconds / 3600, (seconds % 3600) / 60);
}

/*
 * stats: playtime over the last weeks (launch_library_get_stats()); the
 * table has a summary, the top items and a bar per week; org is a section
 * for notes (append it to a file with >>)
 */
static gint
verb_stats(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autofree gchar *format_text = NULL;
	g_autoptr(LaunchStats) stats = NULL;
	gint weeks = 12;
	gint top = 10;
	gint64 most = 1;
	CliFormat format = CLI_FORMAT_TABLE;
	gboolean org;
	guint i;
	GOptionEntry entries[] = {
		{ "weeks", 'w', 0, G_OPTION_ARG_INT, &weeks, "How many weeks back, this one included (default 12)", "N" },
		{ "top", 'n', 0, G_OPTION_ARG_INT, &top, "How many items to list (default 10, 0 for all)", "N" },
		{ "format", 'f', 0, G_OPTION_ARG_STRING, &format_text, "table, json, yaml or org", "FORMAT" },
		{ NULL }
	};

	if (!cli_parse(verb("stats"), entries,
	               "Playtime of the last weeks (Monday to Sunday, local time): the total, sessions, days played,\n"
	               "the most played items and time per week. Only ended sessions count.\n\n"
	               "Examples:\n  librelaunch stats\n  librelaunch stats --weeks 52 --top 25\n"
	               "  librelaunch stats --format org >> ~/Documents/notes/02_areas/personal/playtime.org",
	               &argc, &argv))
		return CLI_USAGE;
	org = g_strcmp0(format_text, "org") == 0;
	if (!org && !cli_parse_format(format_text, &format, FALSE))
		return CLI_USAGE;
	if (argc != 1 || weeks < 1 || weeks > 520 || top < 0)
	{
		g_printerr("librelaunch stats: --weeks is 1 to 520, --top 0 or more, and no arguments (see --help)\n");
		return CLI_USAGE;
	}
	stats = launch_library_get_stats(cli->library, (guint)weeks);

	if (org)
	{
		g_autofree gchar *text = launch_stats_to_org(stats, cli->library, (guint)top);

		g_print("%s", text);
		return CLI_OK;
	}
	if (format == CLI_FORMAT_JSON || format == CLI_FORMAT_YAML)
	{
		g_autoptr(JsonNode) node = launch_stats_to_json(stats, cli->library, (guint)top);

		if (format == CLI_FORMAT_JSON)
			cli_print_json(node);
		else
			cli_print_yaml(node);
		return CLI_OK;
	}

	/* the table: summary, top items, a bar per week */
	{
		g_autofree gchar *total = hours_minutes(stats->seconds);

		g_print("%s over %u session%s on %u day%s in the last %d week%s\n\n", total, stats->sessions,
		        stats->sessions == 1 ? "" : "s", stats->days, stats->days == 1 ? "" : "s", weeks, weeks == 1 ? "" : "s");
	}
	for (i = 0; i < stats->items->len && (top == 0 || i < (guint)top); i++)
	{
		LaunchStatsEntry *entry = g_ptr_array_index(stats->items, i);
		LaunchItem *item = launch_library_get_item_by_id(cli->library, entry->key);
		g_autofree gchar *time = hours_minutes(entry->seconds);

		g_print("%9s  %4u×  %s\n", time, entry->sessions, item != NULL ? launch_item_get_title(item) : entry->key);
	}
	if (stats->items->len > 0)
		g_print("\n");
	for (i = 0; i < stats->weeks->len; i++)
		most = MAX(most, ((LaunchStatsEntry *)g_ptr_array_index(stats->weeks, i))->seconds);
	for (i = 0; i < stats->weeks->len; i++)
	{
		LaunchStatsEntry *entry = g_ptr_array_index(stats->weeks, i);
		g_autofree gchar *time = hours_minutes(entry->seconds);
		GString *bar = g_string_new(NULL);
		gint64 cells = entry->seconds * 40 / most;
		gint64 c;

		for (c = 0; c < cells; c++)
			g_string_append(bar, "█");
		g_print("%s  %9s  %s\n", entry->key, time, bar->str);
		g_string_free(bar, TRUE);
	}
	return CLI_OK;
}

/* -- health ------------------------------------------------------------------------- */

/*
 * health: what is wrong (launch_service_check_health()), one issue per
 * line: KIND, TITLE, MESSAGE; json and yaml give every field; --kind
 * keeps one kind
 */
static gint
verb_health(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autofree gchar *format_text = NULL;
	g_autofree gchar *kind = NULL;
	g_autoptr(GPtrArray) issues = NULL;
	JsonArray *array;
	CliFormat format;
	gint kind_value = -1;
	guint shown = 0;
	guint i;
	GOptionEntry entries[] = {
		{ "kind", 'k', 0, G_OPTION_ARG_STRING, &kind, "Only cannot-launch, no-cover or duplicate", "KIND" },
		{ "format", 'f', 0, G_OPTION_ARG_STRING, &format_text, "table, tsv, csv, json or yaml", "FORMAT" },
		{ NULL }
	};

	if (!cli_parse(verb("health"), entries,
	               "Lists what is wrong in the library: items that cannot launch now (and why), games and ROMs\n"
	               "without cover art, and items with the same title as another. Hidden items and media-server\n"
	               "items are not checked; hide an item to say it is fine.\n\n"
	               "Examples:\n  librelaunch health\n  librelaunch health --kind no-cover --format tsv | cut -f2\n"
	               "  librelaunch fetch --missing    # covers for the no-cover ones",
	               &argc, &argv) ||
	    !cli_parse_format(format_text, &format, FALSE))
		return CLI_USAGE;
	if (argc != 1)
	{
		g_printerr("librelaunch health: takes no arguments (see --help)\n");
		return CLI_USAGE;
	}
	if (kind != NULL && !launch_enum_from_nick(LAUNCH_TYPE_HEALTH_KIND, kind, &kind_value))
	{
		g_printerr("librelaunch health: unknown kind '%s' (cannot-launch, no-cover, duplicate)\n", kind);
		return CLI_USAGE;
	}
	issues = launch_service_check_health(cli->service);
	array = json_array_new();
	for (i = 0; i < issues->len; i++)
	{
		LaunchHealthIssue *issue = g_ptr_array_index(issues, i);
		LaunchItem *item = launch_library_get_item_by_id(cli->library, issue->item_id);
		const gchar *nick = launch_enum_to_nick(LAUNCH_TYPE_HEALTH_KIND, issue->kind);
		const gchar *title = item != NULL ? launch_item_get_title(item) : issue->item_id;

		if (kind_value >= 0 && (gint)issue->kind != kind_value)
			continue;
		shown++;
		switch (format)
		{
		case CLI_FORMAT_JSON:
		case CLI_FORMAT_YAML:
		{
			JsonObject *object = json_object_new();

			json_object_set_string_member(object, "item", issue->item_id);
			json_object_set_string_member(object, "title", title);
			json_object_set_string_member(object, "kind", nick);
			json_object_set_string_member(object, "message", issue->message);
			if (issue->other_id != NULL)
				json_object_set_string_member(object, "other", issue->other_id);
			json_array_add_object_element(array, object);
			break;
		}
		case CLI_FORMAT_TSV:
			g_print("%s\t%s\t%s\t%s\n", nick, issue->item_id, title, issue->message);
			break;
		case CLI_FORMAT_CSV:
		{
			g_autofree gchar *a = g_strescape(title, NULL);
			g_autofree gchar *b = g_strescape(issue->message, NULL);

			if (shown == 1)
				g_print("kind,id,title,message\n");
			g_print("%s,%s,\"%s\",\"%s\"\n", nick, issue->item_id, a, b);
			break;
		}
		default:
			g_print("%-14s %-32s %s\n", nick, title, issue->message);
			break;
		}
	}
	if (format == CLI_FORMAT_JSON || format == CLI_FORMAT_YAML)
	{
		g_autoptr(JsonNode) node = json_node_alloc();

		json_node_init_array(node, array);
		if (format == CLI_FORMAT_JSON)
			cli_print_json(node);
		else
			cli_print_yaml(node);
	}
	json_array_unref(array);
	/* on stderr, so a pipe reads nothing when nothing is wrong */
	if (shown == 0 && format != CLI_FORMAT_JSON && format != CLI_FORMAT_YAML)
		g_printerr("No problems found.\n");
	return CLI_OK;
}

/* -- add / edit / remove ----------------------------------------------------------- */

static gint
verb_add(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autofree gchar *title = NULL;
	g_autofree gchar *kind = NULL;
	g_autofree gchar *provider = NULL;
	g_autofree gchar *ref = NULL;
	g_autoptr(LaunchItem) item = NULL;
	g_autoptr(GError) error = NULL;
	gint kind_value = LAUNCH_ITEM_KIND_GAME;
	GOptionEntry entries[] = {
		{ "title", 't', 0, G_OPTION_ARG_STRING, &title, "The title (default: the file name)", "TITLE" },
		{ "kind", 'k', 0, G_OPTION_ARG_STRING, &kind, "app, game, rom, tool, link, movie, show or album (default game)", "KIND" },
		{ "provider", 'P', 0, G_OPTION_ARG_STRING, &provider, "Provider id (default path)", "ID" },
		{ NULL }
	};

	if (!cli_parse(verb("add"), entries,
	               "Adds an item for PROGRAM (a path, ~/path or a name in $PATH; for other providers their reference).\n\n"
	               "Examples:\n  librelaunch add ~/games/quake/quake.sh --title Quake\n"
	               "  librelaunch add /usr/bin/retroarch --title RetroArch --kind tool\n"
	               "  librelaunch add user:org.libretro.RetroArch --provider flatpak --title RetroArch\n"
	               "  librelaunch add https://example.org/wiki --provider link --kind link --title Wiki",
	               &argc, &argv))
		return CLI_USAGE;
	if (argc != 2)
	{
		g_printerr("librelaunch add: give the program (or provider reference)\n");
		return CLI_USAGE;
	}
	if (kind != NULL && !launch_enum_from_nick(LAUNCH_TYPE_ITEM_KIND, kind, &kind_value))
	{
		g_printerr("librelaunch add: unknown kind '%s'\n", kind);
		return CLI_USAGE;
	}
	ref = g_strdup(argv[1]);
	if (title == NULL)
		title = g_path_get_basename(ref);
	item = launch_item_new(title, kind_value, provider != NULL ? provider : LAUNCH_PROVIDER_PATH, ref);
	if (!launch_service_add_item(cli->service, item, &error))
		return cli_report(error);
	g_print("%s\n", launch_item_get_id(item));
	return CLI_OK;
}

static gint
verb_edit(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autofree gchar *title = NULL;
	g_autofree gchar *sort_title = NULL;
	g_autofree gchar *kind = NULL;
	g_autofree gchar *icon = NULL;
	g_autofree gchar *description = NULL;
	g_autofree gchar *status_text = NULL;
	g_autoptr(GError) error = NULL;
	gboolean favorite = FALSE;
	gboolean no_favorite = FALSE;
	gboolean hidden = FALSE;
	gboolean no_hidden = FALSE;
	gint rating = -1;
	gint value;
	LaunchItem *item;
	gint status;
	GOptionEntry entries[] = {
		{ "title", 't', 0, G_OPTION_ARG_STRING, &title, "Rename", "TITLE" },
		{ "sort-title", 0, 0, G_OPTION_ARG_STRING, &sort_title, "Sort as (\"\" derives it again)", "TEXT" },
		{ "kind", 'k', 0, G_OPTION_ARG_STRING, &kind, "app, game, rom, tool, link, movie, show or album", "KIND" },
		{ "icon", 'i', 0, G_OPTION_ARG_STRING, &icon, "Icon name or image path", "ICON" },
		{ "description", 'D', 0, G_OPTION_ARG_STRING, &description, "Description", "TEXT" },
		{ "favorite", 0, 0, G_OPTION_ARG_NONE, &favorite, "Mark as favourite", NULL },
		{ "no-favorite", 0, 0, G_OPTION_ARG_NONE, &no_favorite, "Unmark favourite", NULL },
		{ "hide", 0, 0, G_OPTION_ARG_NONE, &hidden, "Hide from the library", NULL },
		{ "unhide", 0, 0, G_OPTION_ARG_NONE, &no_hidden, "Show in the library again", NULL },
		{ "rating", 'r', 0, G_OPTION_ARG_INT, &rating, "0 to 10", "N" },
		{ "status", 's', 0, G_OPTION_ARG_STRING, &status_text, "none, backlog, playing, completed, abandoned, wishlist",
		  "STATUS" },
		{ NULL }
	};

	if (!cli_parse(verb("edit"), entries,
	               "Examples:\n  librelaunch edit hl2 --favorite --rating 9 --status completed\n"
	               "  librelaunch edit 'The Witcher 3' --sort-title 'witcher 3'",
	               &argc, &argv))
		return CLI_USAGE;
	if (argc != 2)
	{
		g_printerr("librelaunch edit: name one item\n");
		return CLI_USAGE;
	}
	status = CLI_OK;
	item = cli_lookup(cli, argv[1], &status);
	if (item == NULL)
		return status;
	if (title != NULL)
		launch_item_set_title(item, title);
	if (sort_title != NULL)
		launch_item_set_sort_title(item, sort_title);
	if (kind != NULL)
	{
		if (!launch_enum_from_nick(LAUNCH_TYPE_ITEM_KIND, kind, &value))
		{
			g_printerr("librelaunch edit: unknown kind '%s'\n", kind);
			return CLI_USAGE;
		}
		launch_item_set_kind(item, value);
	}
	if (icon != NULL)
		launch_item_set_icon(item, icon);
	if (description != NULL)
		launch_item_set_description(item, description);
	if (favorite || no_favorite)
		launch_item_set_favorite(item, favorite);
	if (hidden || no_hidden)
		launch_item_set_hidden(item, hidden);
	if (rating >= 0)
		launch_item_set_rating(item, (guint)rating);
	if (status_text != NULL)
	{
		if (!launch_enum_from_nick(LAUNCH_TYPE_ITEM_STATUS, status_text, &value))
		{
			g_printerr("librelaunch edit: unknown status '%s'\n", status_text);
			return CLI_USAGE;
		}
		launch_item_set_status(item, value);
	}
	if (!launch_library_save_item(cli->library, item, &error))
		return cli_report(error);
	return CLI_OK;
}

static gint
verb_remove(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *id = NULL;
	gboolean yes = FALSE;
	LaunchItem *item;
	gint status;
	GOptionEntry entries[] = {
		{ "yes", 'y', 0, G_OPTION_ARG_NONE, &yes, "Do not ask", NULL },
		{ NULL }
	};

	if (!cli_parse(verb("remove"), entries,
	               "Removes the item with its profiles, notes, links, metadata and history (cannot be undone).\n\n"
	               "Example:\n  librelaunch remove 'Old Game' --yes",
	               &argc, &argv))
		return CLI_USAGE;
	if (argc != 2)
	{
		g_printerr("librelaunch remove: name one item\n");
		return CLI_USAGE;
	}
	status = CLI_OK;
	item = cli_lookup(cli, argv[1], &status);
	if (item == NULL)
		return status;
	if (!yes)
	{
		gchar answer[8];

		if (!isatty(STDIN_FILENO))
		{
			g_printerr("librelaunch remove: pass --yes to remove without a terminal to confirm on\n");
			return CLI_USAGE;
		}
		g_printerr("Remove \"%s\" and everything recorded about it? [y/N] ", launch_item_get_title(item));
		if (fgets(answer, sizeof(answer), stdin) == NULL || (answer[0] != 'y' && answer[0] != 'Y'))
			return CLI_ERROR;
	}
	id = g_strdup(launch_item_get_id(item));
	if (!launch_library_remove_item(cli->library, id, &error))
		return cli_report(error);
	return CLI_OK;
}

/* -- tags --------------------------------------------------------------------------- */

static gint
tag_verb(
	CliContext  *cli,
	const gchar *name,
	gint         argc,
	gchar      **argv,
	gboolean     add
){
	g_autoptr(GError) error = NULL;
	LaunchItem *item;
	gint status;
	gint i;

	if (!cli_parse(verb(name), NULL, add ? "Example:\n  librelaunch tag hl2 fps valve" :
	                                       "Example:\n  librelaunch untag hl2 valve", &argc, &argv))
		return CLI_USAGE;
	if (argc < 3)
	{
		g_printerr("librelaunch %s: name an item and at least one tag\n", name);
		return CLI_USAGE;
	}
	status = CLI_OK;
	item = cli_lookup(cli, argv[1], &status);
	if (item == NULL)
		return status;
	for (i = 2; i < argc; i++)
	{
		gboolean ok = add ? launch_library_add_tag(cli->library, launch_item_get_id(item), argv[i], &error)
		                  : launch_library_remove_tag(cli->library, launch_item_get_id(item), argv[i], &error);

		if (!ok)
			return cli_report(error);
	}
	return CLI_OK;
}

static gint
verb_tag(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	return tag_verb(cli, "tag", argc, argv, TRUE);
}

static gint
verb_untag(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	return tag_verb(cli, "untag", argc, argv, FALSE);
}

/* -- notes and links ----------------------------------------------------------------- */

static gint
verb_note(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *text = NULL;
	gint64 remove_id = 0;
	LaunchItem *item;
	gint status;
	GOptionEntry entries[] = {
		{ "remove", 'r', 0, G_OPTION_ARG_INT64, &remove_id, "Remove the note with this id", "ID" },
		{ NULL }
	};

	if (!cli_parse(verb("note"), entries,
	               "Adds a note (org-mode text); reads it from stdin when TEXT is '-'.\n\n"
	               "Examples:\n  librelaunch note hl2 'beat it on hard'\n  librelaunch note hl2 - < notes.org\n"
	               "  librelaunch note --remove 12",
	               &argc, &argv))
		return CLI_USAGE;
	if (remove_id > 0)
		return launch_library_remove_note(cli->library, remove_id, &error) ? CLI_OK : cli_report(error);
	if (argc < 3)
	{
		g_printerr("librelaunch note: name an item and the text\n");
		return CLI_USAGE;
	}
	status = CLI_OK;
	item = cli_lookup(cli, argv[1], &status);
	if (item == NULL)
		return status;
	if (g_strcmp0(argv[2], "-") == 0)
	{
		g_autoptr(GInputStream) in = g_unix_input_stream_new(STDIN_FILENO, FALSE);
		g_autoptr(GOutputStream) buffer = g_memory_output_stream_new_resizable();

		if (g_output_stream_splice(buffer, in, G_OUTPUT_STREAM_SPLICE_CLOSE_TARGET, NULL, &error) < 0)
			return cli_report(error);
		text = g_strndup(g_memory_output_stream_get_data(G_MEMORY_OUTPUT_STREAM(buffer)),
		                 g_memory_output_stream_get_data_size(G_MEMORY_OUTPUT_STREAM(buffer)));
	}
	else
		text = g_strjoinv(" ", argv + 2);
	{
		g_autoptr(LaunchNote) note = launch_library_add_note(cli->library, launch_item_get_id(item), text, &error);

		if (note == NULL)
			return cli_report(error);
		g_print("%" G_GINT64_FORMAT "\n", note->id);
	}
	return CLI_OK;
}

static gint
verb_link(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *label = NULL;
	g_autofree gchar *kind = NULL;
	gint64 remove_id = 0;
	LaunchItem *item;
	gint status;
	GOptionEntry entries[] = {
		{ "label", 'l', 0, G_OPTION_ARG_STRING, &label, "A label", "TEXT" },
		{ "kind", 'k', 0, G_OPTION_ARG_STRING, &kind, "store, wiki, guide, video, ...", "KIND" },
		{ "remove", 'r', 0, G_OPTION_ARG_INT64, &remove_id, "Remove the link with this id", "ID" },
		{ NULL }
	};

	if (!cli_parse(verb("link"), entries,
	               "Examples:\n  librelaunch link hl2 https://www.pcgamingwiki.com/wiki/Half-Life_2 --kind wiki\n"
	               "  librelaunch link --remove 4",
	               &argc, &argv))
		return CLI_USAGE;
	if (remove_id > 0)
		return launch_library_remove_link(cli->library, remove_id, &error) ? CLI_OK : cli_report(error);
	if (argc != 3)
	{
		g_printerr("librelaunch link: name an item and a URL\n");
		return CLI_USAGE;
	}
	status = CLI_OK;
	item = cli_lookup(cli, argv[1], &status);
	if (item == NULL)
		return status;
	{
		g_autoptr(LaunchLink) link = launch_library_add_link(cli->library, launch_item_get_id(item), argv[2], label,
		                                                     kind, &error);

		if (link == NULL)
			return cli_report(error);
		g_print("%" G_GINT64_FORMAT "\n", link->id);
	}
	return CLI_OK;
}

static gint
verb_meta(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autoptr(GError) error = NULL;
	LaunchItem *item;
	gint status;

	if (!cli_parse(verb("meta"), NULL,
	               "Lists, reads, sets or (with an empty value) removes metadata fields.\n\n"
	               "Examples:\n  librelaunch meta hl2\n  librelaunch meta hl2 developer Valve\n"
	               "  librelaunch meta hl2 developer ''",
	               &argc, &argv))
		return CLI_USAGE;
	if (argc < 2 || argc > 4)
	{
		g_printerr("librelaunch meta: ITEM [KEY [VALUE]]\n");
		return CLI_USAGE;
	}
	status = CLI_OK;
	item = cli_lookup(cli, argv[1], &status);
	if (item == NULL)
		return status;
	if (argc == 4)
		return launch_library_set_metadata(cli->library, launch_item_get_id(item), argv[2], argv[3], "user", &error)
		       ? CLI_OK : cli_report(error);
	if (argc == 3)
	{
		g_autofree gchar *value = launch_library_get_metadata(cli->library, launch_item_get_id(item), argv[2]);

		if (value == NULL)
			return CLI_NOT_FOUND;
		g_print("%s\n", value);
		return CLI_OK;
	}
	{
		g_autoptr(GPtrArray) entries = launch_library_list_metadata(cli->library, launch_item_get_id(item));
		guint i;

		for (i = 0; i < entries->len; i++)
		{
			LaunchMetadataEntry *entry = g_ptr_array_index(entries, i);

			g_print("%s\t%s\t%s\n", entry->key, entry->value, entry->source);
		}
	}
	return CLI_OK;
}

/* -- profiles ---------------------------------------------------------------------------- */

static gint
verb_profile(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchProfile) profile = NULL;
	g_autofree gchar *command = NULL;
	g_autofree gchar *cwd = NULL;
	g_autofree gchar *sandbox = NULL;
	g_autofree gchar *gpu = NULL;
	g_autofree gchar *runner = NULL;
	g_autofree gchar *provider_data = NULL;
	g_autofree gchar *via = NULL;
	g_autofree gchar *pre = NULL;
	g_autofree gchar *post = NULL;
	g_auto(GStrv) args = NULL;
	g_auto(GStrv) env = NULL;
	g_auto(GStrv) wrappers = NULL;
	gboolean clear_args = FALSE;
	gboolean clear_env = FALSE;
	gboolean clear_wrappers = FALSE;
	const gchar *action;
	LaunchItem *item;
	gint status;
	guint i;
	GOptionEntry entries[] = {
		{ "command", 'c', 0, G_OPTION_ARG_STRING, &command, "Command line replacing the provider's", "CMD" },
		{ "arg", 'a', 0, G_OPTION_ARG_STRING_ARRAY, &args, "Extra argument (repeat; replaces the list)", "ARG" },
		{ "env", 'e', 0, G_OPTION_ARG_STRING_ARRAY, &env, "KEY=VALUE (repeat; replaces the list)", "KV" },
		{ "wrapper", 'w', 0, G_OPTION_ARG_STRING_ARRAY, &wrappers, "Wrapper (repeat, outermost first)", "W" },
		{ "clear-args", 0, 0, G_OPTION_ARG_NONE, &clear_args, "Remove the extra arguments", NULL },
		{ "clear-env", 0, 0, G_OPTION_ARG_NONE, &clear_env, "Remove the environment entries", NULL },
		{ "clear-wrappers", 0, 0, G_OPTION_ARG_NONE, &clear_wrappers, "Remove the wrappers", NULL },
		{ "cwd", 0, 0, G_OPTION_ARG_STRING, &cwd, "Working directory", "DIR" },
		{ "sandbox", 0, 0, G_OPTION_ARG_STRING, &sandbox, "nonet, firejail, bwrap:ARGS, ...", "S" },
		{ "gpu", 0, 0, G_OPTION_ARG_STRING, &gpu, "dgpu or ''", "GPU" },
		{ "runner", 0, 0, G_OPTION_ARG_STRING, &runner, "wine, wine:NAME, proton[:NAME], umu[:PROTON] (see runners)", "R" },
		{ "provider-data", 0, 0, G_OPTION_ARG_STRING, &provider_data,
		  "Provider options; source builds: \"recipe=meson binary=app options='-Dx=1'\"", "DATA" },
		{ "via", 0, 0, G_OPTION_ARG_STRING, &via, "Launch through this item (an emulator)", "ITEM" },
		{ "pre", 0, 0, G_OPTION_ARG_STRING, &pre, "Shell command before launching", "SH" },
		{ "post", 0, 0, G_OPTION_ARG_STRING, &post, "Shell command after it exits", "SH" },
		{ NULL }
	};

	if (!cli_parse(verb("profile"), entries,
	               "ACTION is list, add, set, default or remove.\n\n"
	               "Examples:\n  librelaunch profile list hl2\n"
	               "  librelaunch profile add hl2 gamescope -w gamemode -w 'gamescope -W 2560 -H 1440 -f'\n"
	               "  librelaunch profile set hl2 gamescope -e DXVK_HUD=fps --sandbox nonet\n"
	               "  librelaunch profile default hl2 gamescope\n"
	               "  librelaunch profile add 'Super Metroid' snes --via RetroArch",
	               &argc, &argv))
		return CLI_USAGE;
	if (argc < 3)
	{
		g_printerr("librelaunch profile: ACTION ITEM [NAME]\n");
		return CLI_USAGE;
	}
	action = argv[1];
	status = CLI_OK;
	item = cli_lookup(cli, argv[2], &status);
	if (item == NULL)
		return status;

	if (g_strcmp0(action, "list") == 0)
	{
		g_autoptr(GListModel) profiles = launch_library_list_profiles(cli->library, launch_item_get_id(item));

		for (i = 0; i < g_list_model_get_n_items(profiles); i++)
		{
			g_autoptr(LaunchProfile) p = g_list_model_get_item(profiles, i);

			g_print("%s%s\t%s\n", launch_profile_get_is_default(p) ? "*" : " ", launch_profile_get_name(p),
			        launch_profile_get_id(p));
		}
		return CLI_OK;
	}
	if (argc != 4)
	{
		g_printerr("librelaunch profile %s: name the profile\n", action);
		return CLI_USAGE;
	}
	if (g_strcmp0(action, "add") == 0)
		profile = launch_profile_new(argv[3]);
	else
	{
		profile = launch_library_find_profile(cli->library, launch_item_get_id(item), argv[3], &error);
		if (profile == NULL)
			return cli_report(error);
	}
	if (g_strcmp0(action, "default") == 0)
		return launch_library_set_default_profile(cli->library, launch_profile_get_id(profile), &error)
		       ? CLI_OK : cli_report(error);
	if (g_strcmp0(action, "remove") == 0)
		return launch_library_remove_profile(cli->library, launch_profile_get_id(profile), &error)
		       ? CLI_OK : cli_report(error);
	if (g_strcmp0(action, "add") != 0 && g_strcmp0(action, "set") != 0)
	{
		g_printerr("librelaunch profile: unknown action '%s'\n", action);
		return CLI_USAGE;
	}

	/* add / set: apply what was given */
	if (command != NULL)
		launch_profile_set_command(profile, command);
	if (args != NULL || clear_args)
		launch_profile_set_args(profile, (const gchar * const *)args);
	if (env != NULL || clear_env)
		launch_profile_set_env(profile, (const gchar * const *)env);
	if (wrappers != NULL || clear_wrappers)
		launch_profile_set_wrappers(profile, (const gchar * const *)wrappers);
	if (cwd != NULL)
		launch_profile_set_working_dir(profile, cwd);
	if (sandbox != NULL)
		launch_profile_set_sandbox(profile, sandbox);
	if (gpu != NULL)
		launch_profile_set_gpu(profile, gpu);
	if (runner != NULL)
		launch_profile_set_runner(profile, runner);
	if (provider_data != NULL)
		launch_profile_set_provider_data(profile, provider_data);
	if (pre != NULL)
		launch_profile_set_pre_launch(profile, pre);
	if (post != NULL)
		launch_profile_set_post_exit(profile, post);
	if (via != NULL)
	{
		LaunchItem *via_item = *via != '\0' ? cli_lookup(cli, via, &status) : NULL;

		if (*via != '\0' && via_item == NULL)
			return status;
		launch_profile_set_via_item(profile, via_item != NULL ? launch_item_get_id(via_item) : "");
	}
	if (!launch_library_save_profile(cli->library, launch_item_get_id(item), profile, &error))
		return cli_report(error);
	return CLI_OK;
}

/* -- sessions / query ----------------------------------------------------------------- */

static gint
verb_sessions(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autoptr(GPtrArray) sessions = NULL;
	LaunchItem *item = NULL;
	gint limit = 20;
	gint status;
	guint i;
	GOptionEntry entries[] = {
		{ "limit", 'l', 0, G_OPTION_ARG_INT, &limit, "How many (default 20, 0 for all)", "N" },
		{ NULL }
	};

	if (!cli_parse(verb("sessions"), entries, "Examples:\n  librelaunch sessions\n  librelaunch sessions hl2 -l 0",
	               &argc, &argv))
		return CLI_USAGE;
	if (argc > 1)
	{
		status = CLI_OK;
		item = cli_lookup(cli, argv[1], &status);
		if (item == NULL)
			return status;
	}
	sessions = launch_library_list_sessions(cli->library, item != NULL ? launch_item_get_id(item) : NULL,
	                                        (guint)MAX(limit, 0));
	for (i = 0; i < sessions->len; i++)
	{
		LaunchSessionRecord *record = g_ptr_array_index(sessions, i);
		LaunchItem *owner = launch_library_get_item_by_id(cli->library, record->item_id);
		g_autofree gchar *when = cli_format_time(record->started);
		g_autofree gchar *duration = cli_format_duration(record->ended > 0 ? record->ended - record->started : 0);

		g_autofree gchar *state = record->ended > 0 ? g_strdup_printf("exit %d", record->exit_status)
		                                            : g_strdup("running");

		g_print("%s\t%s\t%s\t%s\n", when, duration, state,
		        owner != NULL ? launch_item_get_title(owner) : record->item_id);
	}
	return CLI_OK;
}

static gint
verb_query(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autoptr(LaunchQueryResult) result = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *format_text = NULL;
	g_autofree gchar *text = NULL;
	g_autofree gchar *out = NULL;
	CliFormat format;
	guint r;
	guint c;
	GOptionEntry entries[] = {
		{ "format", 'f', 0, G_OPTION_ARG_STRING, &format_text, "table, tsv, csv, json or yaml", "FORMAT" },
		{ NULL }
	};

	if (!cli_parse(verb("query"), entries,
	               "Runs LQL over the library.  Sources: items, sessions, tags, collections.\n\n"
	               "Examples:\n"
	               "  librelaunch query 'items | filter favorite | sort last_played DESC | limit 10'\n"
	               "  librelaunch query 'items | filter \"rpg\" in tags and playtime_h < 1 | fields title'\n"
	               "  librelaunch query 'sessions | summarize hours = sum(duration) / 3600, by: title'\n"
	               "  librelaunch query 'tags | sort items DESC' --format=json",
	               &argc, &argv) ||
	    !cli_parse_format(format_text, &format, FALSE))
		return CLI_USAGE;
	if (argc < 2)
	{
		g_printerr("librelaunch query: give an LQL query\n");
		return CLI_USAGE;
	}
	text = g_strjoinv(" ", argv + 1);
	result = launch_query_run(cli->library, text, &error);
	if (result == NULL)
		return cli_report(error);
	switch (format)
	{
	case CLI_FORMAT_TABLE:
		out = launch_query_result_to_text(result);
		g_print("%s", out);
		break;
	case CLI_FORMAT_CSV:
		out = launch_query_result_to_csv(result);
		g_print("%s", out);
		break;
	case CLI_FORMAT_JSON:
		out = launch_query_result_to_json(result);
		g_print("%s\n", out);
		break;
	case CLI_FORMAT_YAML:
		{
			g_autoptr(JsonParser) parser = json_parser_new();

			out = launch_query_result_to_json(result);
			if (json_parser_load_from_data(parser, out, -1, NULL))
				cli_print_yaml(json_parser_get_root(parser));
		}
		break;
	default:
		for (r = 0; r < launch_query_result_get_n_rows(result); r++)
		{
			for (c = 0; c < launch_query_result_get_n_columns(result); c++)
			{
				g_autofree gchar *cell = launch_query_result_get_text(result, r, c);

				g_print("%s%s", c > 0 ? "\t" : "", cell);
			}
			g_print("\n");
		}
		break;
	}
	return CLI_OK;
}

/* -- collections ------------------------------------------------------------------------ */

static gint
verb_collection(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *query = NULL;
	g_autofree gchar *description = NULL;
	LaunchCollection *collection;
	const gchar *action;
	GListModel *all;
	guint i;
	GOptionEntry entries[] = {
		{ "query", 'q', 0, G_OPTION_ARG_STRING, &query, "Make it a smart collection with this LQL query", "LQL" },
		{ "description", 'D', 0, G_OPTION_ARG_STRING, &description, "A description", "TEXT" },
		{ NULL }
	};

	if (!cli_parse(verb("collection"), entries,
	               "ACTION is list, create, items, add, drop or delete.\n\n"
	               "Examples:\n  librelaunch collection list\n  librelaunch collection create 'Couch co-op'\n"
	               "  librelaunch collection add 'Couch co-op' 'Overcooked 2'\n"
	               "  librelaunch collection create Unplayed --query 'items | filter launch_count == 0'\n"
	               "  librelaunch collection items Unplayed",
	               &argc, &argv))
		return CLI_USAGE;
	action = argc > 1 ? argv[1] : "list";
	all = launch_library_get_collections(cli->library);

	if (g_strcmp0(action, "list") == 0)
	{
		for (i = 0; i < g_list_model_get_n_items(all); i++)
		{
			g_autoptr(LaunchCollection) c = g_list_model_get_item(all, i);

			g_print("%s\t%s\t%s\n", launch_collection_get_name(c), launch_collection_is_smart(c) ? "smart" : "manual",
			        launch_collection_get_query(c));
		}
		return CLI_OK;
	}
	if (argc < 3)
	{
		g_printerr("librelaunch collection %s: name the collection\n", action);
		return CLI_USAGE;
	}
	if (g_strcmp0(action, "create") == 0)
	{
		g_autoptr(LaunchCollection) fresh = launch_collection_new(argv[2], query);

		if (description != NULL)
			launch_collection_set_description(fresh, description);
		return launch_library_save_collection(cli->library, fresh, &error) ? CLI_OK : cli_report(error);
	}
	collection = launch_library_get_collection(cli->library, argv[2]);
	if (collection == NULL)
	{
		g_printerr("librelaunch: no collection '%s'\n", argv[2]);
		return CLI_NOT_FOUND;
	}
	if (g_strcmp0(action, "items") == 0)
	{
		g_autoptr(GListModel) items = launch_library_list_collection_items(cli->library,
		                                                                   launch_collection_get_id(collection), &error);
		CliFormat format;

		if (items == NULL)
			return cli_report(error);
		cli_parse_format(NULL, &format, TRUE);
		cli_print_items(cli, items, format);
		return CLI_OK;
	}
	if (g_strcmp0(action, "delete") == 0)
		return launch_library_remove_collection(cli->library, launch_collection_get_id(collection), &error)
		       ? CLI_OK : cli_report(error);
	if (g_strcmp0(action, "add") == 0 || g_strcmp0(action, "drop") == 0)
	{
		gint status = CLI_OK;
		gint a;

		for (a = 3; a < argc; a++)
		{
			LaunchItem *item = cli_lookup(cli, argv[a], &status);
			gboolean ok;

			if (item == NULL)
				return status;
			ok = g_strcmp0(action, "add") == 0
			     ? launch_library_add_to_collection(cli->library, launch_collection_get_id(collection),
			                                        launch_item_get_id(item), &error)
			     : launch_library_remove_from_collection(cli->library, launch_collection_get_id(collection),
			                                             launch_item_get_id(item), &error);
			if (!ok)
				return cli_report(error);
		}
		return CLI_OK;
	}
	g_printerr("librelaunch collection: unknown action '%s'\n", action);
	return CLI_USAGE;
}

/* -- export / import / providers ------------------------------------------------------- */

static gint
verb_export(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *text = NULL;

	if (!cli_parse(verb("export"), NULL,
	               "Writes the library as YAML to FILE, or stdout.\n\nExample:\n"
	               "  librelaunch export ~/backups/librelaunch-$(date +%F).yaml",
	               &argc, &argv))
		return CLI_USAGE;
	text = launch_library_export(cli->library, &error);
	if (text == NULL)
		return cli_report(error);
	if (argc > 1)
		return g_file_set_contents(argv[1], text, -1, &error) ? CLI_OK : cli_report(error);
	g_print("%s", text);
	return CLI_OK;
}

static gint
verb_import(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *text = NULL;
	guint added;
	guint updated;

	if (!cli_parse(verb("import"), NULL,
	               "Merges an export into the library; nothing is deleted.\n\nExample:\n"
	               "  librelaunch import ~/backups/librelaunch-2026-12-11.yaml",
	               &argc, &argv))
		return CLI_USAGE;
	if (argc != 2)
	{
		g_printerr("librelaunch import: give the file\n");
		return CLI_USAGE;
	}
	if (!g_file_get_contents(argv[1], &text, NULL, &error) ||
	    !launch_library_import(cli->library, text, &added, &updated, &error))
		return cli_report(error);
	g_print("%u added, %u updated\n", added, updated);
	return CLI_OK;
}

static gint
verb_providers(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	GListModel *providers;
	guint i;

	if (!cli_parse(verb("providers"), NULL, NULL, &argc, &argv))
		return CLI_USAGE;
	providers = launch_provider_registry_list(launch_service_get_providers(cli->service));
	for (i = 0; i < g_list_model_get_n_items(providers); i++)
	{
		g_autoptr(LaunchProvider) provider = g_list_model_get_item(providers, i);
		g_autoptr(GError) why = NULL;
		gboolean available = launch_provider_is_available(provider, &why);

		g_print("%-10s %-24s %-8s %s%s\n", launch_provider_get_id(provider), launch_provider_get_name(provider),
		        launch_service_is_provider_enabled(cli->service, launch_provider_get_id(provider)) ? "enabled" : "disabled",
		        available ? "available" : "unavailable: ", available ? "" : why->message);
	}
	return CLI_OK;
}

/* runners: Wine, Proton and umu builds found on this machine */
static gint
verb_runners(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autoptr(GPtrArray) runners = NULL;
	guint i;

	if (!cli_parse(verb("runners"), NULL,
	               "Lists what a profile's --runner can name.\n\n"
	               "Examples:\n  librelaunch runners\n"
	               "  librelaunch profile set Game.exe default --runner proton:GE-Proton9-20",
	               &argc, &argv))
		return CLI_USAGE;
	runners = launch_runner_list(cli->config);
	for (i = 0; i < runners->len; i++)
	{
		LaunchRunner *runner = g_ptr_array_index(runners, i);

		g_print("%-36s %-7s %s\n", runner->id, launch_enum_to_nick(LAUNCH_TYPE_RUNNER_KIND, runner->kind), runner->path);
	}
	if (runners->len == 0)
		g_printerr("librelaunch: no Wine, Proton or umu-launcher found (see providers.wine.runner_dirs)\n");
	return CLI_OK;
}

/* systems: the emulator provider's systems */
static gint
verb_systems(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_auto(GStrv) systems = NULL;
	guint i;

	if (!cli_parse(verb("systems"), NULL,
	               "Lists the emulator systems: a folder of that name in emulation.rom_dirs is scanned.\n\n"
	               "Examples:\n  librelaunch systems\n  librelaunch scan emulator",
	               &argc, &argv))
		return CLI_USAGE;
	systems = launch_emulator_list_systems(cli->config);
	for (i = 0; systems[i] != NULL; i++)
		g_print("%s\n", systems[i]);
	return CLI_OK;
}

typedef struct
{
	GMainLoop *loop;
	gboolean   ok;
	gchar     *log_path;
	GError    *error;
} BuildWait;

static void
on_built(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	BuildWait *wait = user_data;

	(void)source;
	wait->ok = launch_source_build_finish(result, &wait->log_path, &wait->error);
	g_main_loop_quit(wait->loop);
}

/* build ITEM: clone or update and build a source item */
static gint
verb_build(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autofree gchar *profile_name = NULL;
	g_autoptr(LaunchProfile) profile = NULL;
	g_autoptr(GError) error = NULL;
	gboolean update = FALSE;
	LaunchItem *item;
	BuildWait wait;
	gint status;
	GOptionEntry entries[] = {
		{ "profile", 'p', 0, G_OPTION_ARG_STRING, &profile_name, "Build with this profile's options", "NAME" },
		{ "update", 'u', 0, G_OPTION_ARG_NONE, &update, "Pull the latest source first", NULL },
		{ NULL }
	};

	if (!cli_parse(verb("build"), entries,
	               "Builds an item of the source provider (git URL or local directory); the log is in its work "
	               "directory.\n\n"
	               "Examples:\n  librelaunch add https://example.org/game.git --provider source --title Game\n"
	               "  librelaunch profile set Game default --provider-data 'recipe=meson binary=game'\n"
	               "  librelaunch build Game\n  librelaunch build Game --update -p debug",
	               &argc, &argv))
		return CLI_USAGE;
	if (argc != 2)
	{
		g_printerr("librelaunch build: name one item\n");
		return CLI_USAGE;
	}
	status = CLI_OK;
	item = cli_lookup(cli, argv[1], &status);
	if (item == NULL)
		return status;
	profile = launch_library_find_profile(cli->library, launch_item_get_id(item), profile_name, &error);
	if (profile == NULL)
		return cli_report(error);
	memset(&wait, 0, sizeof(wait));
	wait.loop = g_main_loop_new(NULL, FALSE);
	launch_source_build_async(cli->config, item, profile, update, NULL, on_built, &wait);
	g_main_loop_run(wait.loop);
	g_main_loop_unref(wait.loop);
	if (!wait.ok)
	{
		status = cli_report(wait.error);
		g_clear_error(&wait.error);
	}
	else
		g_printerr("librelaunch: built %s (log: %s)\n", launch_item_get_title(item), wait.log_path);
	g_free(wait.log_path);
	return status;
}

/* fetch: metadata for items, one after another */
typedef struct
{
	GMainLoop *loop;
	guint      changes;
	gchar    **warnings;
	GError    *error;
} FetchWait;

static void
on_fetched(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	FetchWait *wait = user_data;

	launch_service_fetch_metadata_finish(LAUNCH_SERVICE(source), result, &wait->changes, &wait->warnings, &wait->error);
	g_main_loop_quit(wait->loop);
}

/* whether @item lacks a description or a cover: --missing */
static gboolean
lacks_metadata(
	CliContext *cli,
	LaunchItem *item
){
	g_autoptr(LaunchArtwork) cover = launch_library_get_artwork(cli->library, launch_item_get_id(item),
	                                                            LAUNCH_ARTWORK_COVER);

	return *launch_item_get_description(item) == '\0' || cover == NULL || *cover->path == '\0';
}

static gint
verb_fetch(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autoptr(GPtrArray) items = g_ptr_array_new_with_free_func(g_object_unref);
	g_auto(GStrv) sources = NULL;
	gboolean all = FALSE;
	gboolean missing = FALSE;
	gboolean force = FALSE;
	gboolean quiet = FALSE;
	gint status;
	gint failures;
	guint i;
	GOptionEntry entries[] = {
		{ "all", 'a', 0, G_OPTION_ARG_NONE, &all, "Every item", NULL },
		{ "missing", 'm', 0, G_OPTION_ARG_NONE, &missing, "Only items without a description or cover", NULL },
		{ "force", 'f', 0, G_OPTION_ARG_NONE, &force, "Replace what sources set before (never your own edits)", NULL },
		{ "source", 's', 0, G_OPTION_ARG_STRING_ARRAY, &sources, "Ask only this source (repeat; in order)", "ID" },
		{ "quiet", 'q', 0, G_OPTION_ARG_NONE, &quiet, "No progress messages", NULL },
		{ NULL }
	};

	if (!cli_parse(verb("fetch"), entries,
	               "Fetches descriptions, facts, artwork and links from the metadata sources (librelaunch sources).\n\n"
	               "Examples:\n  librelaunch fetch 'Half-Life 2'\n  librelaunch fetch --all --missing\n"
	               "  librelaunch fetch Deepwell --source steamgriddb --force",
	               &argc, &argv))
		return CLI_USAGE;
	if (all || (missing && argc == 1))
	{
		GListModel *model = G_LIST_MODEL(cli->library);

		for (i = 0; i < g_list_model_get_n_items(model); i++)
			g_ptr_array_add(items, g_list_model_get_item(model, i));
	}
	else if (argc < 2)
	{
		g_printerr("librelaunch fetch: name items, or --all / --missing\n");
		return CLI_USAGE;
	}
	for (i = 1; i < (guint)argc; i++)
	{
		LaunchItem *item;

		status = CLI_OK;
		item = cli_lookup(cli, argv[i], &status);
		if (item == NULL)
			return status;
		g_ptr_array_add(items, g_object_ref(item));
	}

	failures = 0;
	for (i = 0; i < items->len; i++)
	{
		LaunchItem *item = g_ptr_array_index(items, i);
		FetchWait wait;
		guint j;

		if (missing && !force && !lacks_metadata(cli, item))
			continue;
		memset(&wait, 0, sizeof(wait));
		wait.loop = g_main_loop_new(NULL, FALSE);
		launch_service_fetch_metadata_async(cli->service, item, (const gchar * const *)sources, force, NULL, on_fetched,
		                                    &wait);
		g_main_loop_run(wait.loop);
		g_main_loop_unref(wait.loop);
		for (j = 0; wait.warnings != NULL && wait.warnings[j] != NULL; j++)
			g_printerr("librelaunch: %s: %s\n", launch_item_get_title(item), wait.warnings[j]);
		if (wait.error != NULL)
		{
			g_printerr("librelaunch: %s: %s\n", launch_item_get_title(item), wait.error->message);
			g_clear_error(&wait.error);
			failures++;
		}
		else if (!quiet)
			g_printerr("librelaunch: %s: %u change%s\n", launch_item_get_title(item), wait.changes,
			           wait.changes == 1 ? "" : "s");
		g_strfreev(wait.warnings);
	}
	return failures > 0 ? CLI_ERROR : CLI_OK;
}

/* sources: the metadata sources, their secrets and whether they are set */
static gint
verb_sources(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autoptr(GPtrArray) sources = NULL;
	guint i;

	if (!cli_parse(verb("sources"), NULL,
	               "Lists the metadata sources in metadata.sources order and the secrets they need.\n\n"
	               "Examples:\n  librelaunch sources\n  librelaunch secret set steamgriddb",
	               &argc, &argv))
		return CLI_USAGE;
	sources = launch_metadata_fetcher_list(launch_service_get_metadata(cli->service));
	for (i = 0; i < sources->len; i++)
	{
		LaunchInfoProvider *source = g_ptr_array_index(sources, i);
		const gchar *id = launch_info_provider_get_id(source);
		const gchar * const *secrets = launch_info_provider_get_secrets(source);
		g_autoptr(GString) needs = g_string_new(NULL);
		gboolean enabled = g_strv_contains((const gchar * const *)cli->config->metadata.sources, id);
		guint j;

		for (j = 0; secrets != NULL && secrets[j] != NULL; j++)
		{
			g_autofree gchar *where = NULL;
			g_autofree gchar *value = launch_secret_lookup(secrets[j], &where);

			g_string_append_printf(needs, "%s%s (%s)", needs->len > 0 ? ", " : "", secrets[j],
			                       value != NULL ? where : "missing");
		}
		g_print("%-20s %-20s %-8s %s\n", id, launch_info_provider_get_name(source), enabled ? "enabled" : "off",
		        needs->len > 0 ? needs->str : "no key needed");
	}
	return CLI_OK;
}

/* secret set|delete NAME: API keys, read from stdin, never echoed */
static gint
verb_secret(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autoptr(GError) error = NULL;

	(void)cli;
	if (!cli_parse(verb("secret"), NULL,
	               "Stores API keys for metadata sources in the desktop keyring (else in a 0600 secrets.yaml).\n"
	               "The value is read from standard input, so it never lands in your shell history.\n\n"
	               "Examples:\n  librelaunch secret set steamgriddb\n"
	               "  pass show steamgriddb | librelaunch secret set steamgriddb\n"
	               "  librelaunch secret delete steamgriddb",
	               &argc, &argv))
		return CLI_USAGE;
	if (argc == 3 && g_strcmp0(argv[1], "set") == 0)
	{
		g_autoptr(GIOChannel) in = g_io_channel_unix_new(0);
		g_autofree gchar *line = NULL;
		g_autofree gchar *where = NULL;
		gsize length;

		if (isatty(0))
			g_printerr("Value for %s (one line, Enter to finish): ", argv[2]);
		if (g_io_channel_read_line(in, &line, &length, NULL, NULL) != G_IO_STATUS_NORMAL || line == NULL)
		{
			g_printerr("librelaunch secret: no value given\n");
			return CLI_USAGE;
		}
		g_strchomp(line);
		if (*line == '\0')
		{
			g_printerr("librelaunch secret: no value given\n");
			return CLI_USAGE;
		}
		if (!launch_secret_store(argv[2], line, &where, &error))
			return cli_report(error);
		memset(line, 0, strlen(line));
		g_printerr("librelaunch: stored %s in the %s\n", argv[2], g_strcmp0(where, "keyring") == 0 ? "keyring" : "secrets file");
		return CLI_OK;
	}
	if (argc == 3 && g_strcmp0(argv[1], "delete") == 0)
	{
		if (!launch_secret_delete(argv[2], &error))
			return cli_report(error);
		return CLI_OK;
	}
	g_printerr("librelaunch secret: set NAME | delete NAME (librelaunch sources lists the names)\n");
	return CLI_USAGE;
}

/* -- save-game backups ------------------------------------------------------------------- */

/* "12.3 MiB" */
static gchar *
saves_size(
	gint64 bytes
){
	return g_format_size_full((guint64)MAX(bytes, 0), G_FORMAT_SIZE_IEC_UNITS);
}

/* the items named on the command line (or every item with --all) */
static GPtrArray *
saves_items(
	CliContext  *cli,
	gint         argc,
	gchar      **argv,
	gboolean     all,
	gint        *status
){
	GPtrArray *items = g_ptr_array_new_with_free_func(g_object_unref);
	gint i;

	if (all)
	{
		GListModel *model = G_LIST_MODEL(cli->library);
		guint n;

		for (n = 0; n < g_list_model_get_n_items(model); n++)
			g_ptr_array_add(items, g_list_model_get_item(model, n));
		return items;
	}
	for (i = 2; i < argc; i++)
	{
		LaunchItem *item = cli_lookup(cli, argv[i], status);

		if (item == NULL)
		{
			g_ptr_array_unref(items);
			return NULL;
		}
		g_ptr_array_add(items, g_object_ref(item));
	}
	return items;
}

/* saves ACTION ...: locate, list, backup, restore, path, prune, delete, update-manifest, routine */
static gint
verb_saves(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *format = NULL;
	g_autofree gchar *reason = NULL;
	LaunchSaves *saves = launch_app_get_saves(cli->app);
	gboolean all = FALSE;
	gboolean changed = FALSE;
	gboolean no_safety = FALSE;
	gboolean dry_run = FALSE;
	gboolean force = FALSE;
	gint64 backup_id = 0;
	const gchar *action;
	gint status = CLI_OK;
	guint i;
	GOptionEntry entries[] = {
		{ "all", 'a', 0, G_OPTION_ARG_NONE, &all, "backup: every item (with saves)", NULL },
		{ "changed", 'c', 0, G_OPTION_ARG_NONE, &changed, "backup: skip items whose saves did not change", NULL },
		{ "format", 'f', 0, G_OPTION_ARG_STRING, &format, "backup: tar.zst, tar.gz, tar.xz, tar.bz2, tar or zip", "FMT" },
		{ "reason", 0, 0, G_OPTION_ARG_STRING, &reason, "backup: recorded with it (default manual)", "WHY" },
		{ "backup", 'b', 0, G_OPTION_ARG_INT64, &backup_id, "restore: this backup id (default the newest)", "ID" },
		{ "no-safety", 0, 0, G_OPTION_ARG_NONE, &no_safety, "restore: no backup of the current saves first", NULL },
		{ "dry-run", 'n', 0, G_OPTION_ARG_NONE, &dry_run, "restore: list the files it would write", NULL },
		{ "force", 0, 0, G_OPTION_ARG_NONE, &force, "update-manifest: download even if fresh", NULL },
		{ NULL }
	};

	if (!cli_parse(verb("saves"), entries,
	               "ACTION is one of:\n"
	               "  locate ITEM...          where the saves are now\n"
	               "  list [ITEM]             the backups (id, date, size, files, reason)\n"
	               "  backup ITEM... | --all  back up (each item its own archive)\n"
	               "  restore ITEM...         restore the newest backup (or --backup ID)\n"
	               "  path ITEM [add|remove PATH]  save paths added by hand\n"
	               "  prune [ITEM]            delete backups beyond saves.keep\n"
	               "  delete ID...            delete backups\n"
	               "  update-manifest         download the Ludusavi manifest now\n"
	               "  routine                 back up every item whose saves changed\n\n"
	               "Examples:\n"
	               "  librelaunch saves backup 'Hollow Knight' 'Celeste' --format=zip\n"
	               "  librelaunch saves backup --all --changed\n"
	               "  librelaunch saves restore 'Hollow Knight' --backup 42\n"
	               "  librelaunch saves path 'Old Game' add '~/.local/share/oldgame/save'\n"
	               "  librelaunch saves list",
	               &argc, &argv))
		return CLI_USAGE;
	if (argc < 2)
	{
		g_printerr("librelaunch saves: name an action (see --help)\n");
		return CLI_USAGE;
	}
	action = argv[1];
	if (format != NULL &&
	    !launch_config_set_string(cli->config, "saves.format", format, &error))
		return cli_report(error);

	if (g_strcmp0(action, "update-manifest") == 0)
	{
		g_autofree gchar *path = NULL;

		if (!launch_saves_update_manifest(saves, force, NULL, &error))
			return cli_report(error);
		path = launch_saves_get_manifest(saves, FALSE, NULL, NULL);
		g_print("%s\n", path != NULL ? path : "");
		return CLI_OK;
	}
	if (g_strcmp0(action, "locate") == 0)
	{
		g_autoptr(GPtrArray) items = saves_items(cli, argc, argv, all, &status);
		g_autoptr(GPtrArray) found = NULL;

		if (items == NULL)
			return status;
		/* the manifest is read once for all of them */
		found = launch_saves_locate_items(saves, items, NULL);
		for (i = 0; i < items->len; i++)
		{
			LaunchItem *item = g_ptr_array_index(items, i);
			GPtrArray *paths = g_ptr_array_index(found, i);
			guint j;

			for (j = 0; paths != NULL && j < paths->len; j++)
				g_print("%s\t%s\n", launch_item_get_title(item), (const gchar *)g_ptr_array_index(paths, j));
			if (items->len == 1 && (paths == NULL || paths->len == 0))
			{
				g_printerr("librelaunch saves: no save location known for \"%s\"\n", launch_item_get_title(item));
				return CLI_NOT_FOUND;
			}
		}
		return CLI_OK;
	}
	if (g_strcmp0(action, "list") == 0)
	{
		g_autoptr(GPtrArray) backups = NULL;
		LaunchItem *item = NULL;

		if (argc > 2 && (item = cli_lookup(cli, argv[2], &status)) == NULL)
			return status;
		backups = launch_library_list_save_backups(cli->library, item != NULL ? launch_item_get_id(item) : NULL);
		for (i = 0; i < backups->len; i++)
		{
			LaunchSaveBackup *b = g_ptr_array_index(backups, i);
			LaunchItem *owner = launch_library_get_item_by_id(cli->library, b->item_id);
			g_autofree gchar *when = cli_format_time(b->created);
			g_autofree gchar *size = saves_size(b->size);

			g_print("%" G_GINT64_FORMAT "\t%s\t%s\t%d file%s\t%s\t%s\t%s\n", b->id, when, size, b->files, b->files == 1 ? "" : "s",
			        b->reason,
			        owner != NULL ? launch_item_get_title(owner) : b->item_id, b->path);
		}
		return CLI_OK;
	}
	if (g_strcmp0(action, "backup") == 0 || g_strcmp0(action, "routine") == 0)
	{
		gboolean routine = g_strcmp0(action, "routine") == 0;
		g_autoptr(GPtrArray) items = saves_items(cli, argc, argv, all || routine, &status);
		g_autoptr(GPtrArray) results = NULL;
		guint made = 0;
		guint failed = 0;

		if (items == NULL)
			return status;
		if (items->len == 0)
		{
			g_printerr("librelaunch saves backup: name items, or --all\n");
			return CLI_USAGE;
		}
		results = launch_saves_backup(saves, items, routine ? "scheduled" : (reason != NULL ? reason : "manual"),
		                              changed || routine ? LAUNCH_SAVES_ONLY_CHANGED : LAUNCH_SAVES_NONE, NULL, &error);
		if (results == NULL)
			return cli_report(error);
		for (i = 0; i < results->len; i++)
		{
			LaunchSaveResult *r = g_ptr_array_index(results, i);

			/* with --all, items without saves are only noise */
			if ((all || routine) && r->status == LAUNCH_SAVE_NO_SAVES)
				continue;
			if (r->status == LAUNCH_SAVE_CREATED)
			{
				g_autofree gchar *size = saves_size(r->backup->size);

				g_print("%s\tbacked up\t%d file%s, %s\t%s\n", r->title, r->backup->files, r->backup->files == 1 ? "" : "s", size,
				        r->backup->path);
				made++;
			}
			else
			{
				g_print("%s\t%s%s%s\n", r->title, launch_save_status_to_string(r->status), r->message != NULL ? "\t" : "",
				        r->message != NULL ? r->message : "");
				failed += r->status == LAUNCH_SAVE_FAILED;
			}
		}
		if (failed > 0)
			return CLI_ERROR;
		/* naming items that had nothing to back up is "not found" */
		return made > 0 || all || routine || changed ? CLI_OK : CLI_NOT_FOUND;
	}
	if (g_strcmp0(action, "restore") == 0)
	{
		g_autoptr(GPtrArray) items = saves_items(cli, argc, argv, FALSE, &status);

		if (items == NULL)
			return status;
		if (items->len == 0 || (backup_id > 0 && items->len != 1))
		{
			g_printerr("librelaunch saves restore: name the items (one with --backup)\n");
			return CLI_USAGE;
		}
		for (i = 0; i < items->len; i++)
		{
			LaunchItem *item = g_ptr_array_index(items, i);
			g_autoptr(GPtrArray) files = NULL;
			g_autoptr(GError) local = NULL;
			guint j;

			if (dry_run)
			{
				g_autoptr(GPtrArray) backups = launch_library_list_save_backups(cli->library, launch_item_get_id(item));
				g_autoptr(LaunchSaveBackup) chosen = backup_id > 0 ? launch_library_get_save_backup(cli->library, backup_id)
				                                                   : (backups->len > 0
				                                                      ? launch_save_backup_copy(g_ptr_array_index(backups, 0))
				                                                      : NULL);

				if (chosen == NULL)
				{
					g_printerr("librelaunch saves: \"%s\" has no backup\n", launch_item_get_title(item));
					status = CLI_NOT_FOUND;
					continue;
				}
				g_print("%s\twould restore %s\n", launch_item_get_title(item), chosen->path);
				continue;
			}
			if (!launch_saves_restore(saves, item, backup_id, !no_safety, &files, &local))
			{
				g_printerr("librelaunch saves: %s: %s\n", launch_item_get_title(item), local->message);
				status = g_error_matches(local, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND) ? CLI_NOT_FOUND : CLI_ERROR;
				continue;
			}
			g_print("%s\trestored %u files\n", launch_item_get_title(item), files->len);
			for (j = 0; j < files->len; j++)
				g_debug("restored %s", (const gchar *)g_ptr_array_index(files, j));
		}
		return status;
	}
	if (g_strcmp0(action, "path") == 0)
	{
		g_auto(GStrv) paths = NULL;
		LaunchItem *item;

		if (argc < 3 || (argc > 3 && argc != 5))
		{
			g_printerr("librelaunch saves path ITEM [add|remove PATH]\n");
			return CLI_USAGE;
		}
		if ((item = cli_lookup(cli, argv[2], &status)) == NULL)
			return status;
		if (argc == 5 && g_strcmp0(argv[3], "add") == 0)
			return launch_saves_add_user_path(saves, item, argv[4], &error) ? CLI_OK : cli_report(error);
		if (argc == 5 && g_strcmp0(argv[3], "remove") == 0)
			return launch_saves_remove_user_path(saves, item, argv[4], &error) ? CLI_OK : cli_report(error);
		if (argc == 5)
		{
			g_printerr("librelaunch saves path: add or remove\n");
			return CLI_USAGE;
		}
		paths = launch_saves_get_user_paths(saves, item);
		for (i = 0; paths[i] != NULL; i++)
			g_print("%s\n", paths[i]);
		return CLI_OK;
	}
	if (g_strcmp0(action, "prune") == 0)
	{
		LaunchItem *item = NULL;
		guint deleted;

		if (argc > 2 && (item = cli_lookup(cli, argv[2], &status)) == NULL)
			return status;
		deleted = launch_saves_prune(saves, item != NULL ? launch_item_get_id(item) : NULL, &error);
		if (error != NULL)
			return cli_report(error);
		g_print("deleted %u backup%s\n", deleted, deleted == 1 ? "" : "s");
		return CLI_OK;
	}
	if (g_strcmp0(action, "delete") == 0)
	{
		gint n;

		if (argc < 3)
		{
			g_printerr("librelaunch saves delete ID...\n");
			return CLI_USAGE;
		}
		for (n = 2; n < argc; n++)
		{
			gint64 id = g_ascii_strtoll(argv[n], NULL, 10);

			if (id <= 0 || launch_library_get_save_backup(cli->library, id) == NULL)
			{
				g_printerr("librelaunch saves: no backup %s\n", argv[n]);
				return CLI_NOT_FOUND;
			}
			if (!launch_saves_delete_backup(saves, id, &error))
				return cli_report(error);
		}
		return CLI_OK;
	}
	g_printerr("librelaunch saves: unknown action \"%s\" (see --help)\n", action);
	return CLI_USAGE;
}

/* -- gowl ------------------------------------------------------------------------------- */

static void
print_rule(
	const gchar          *label,
	const LaunchGowlRule *rule
){
	g_print("%s\ttag=%d\tmonitor=%s\tfullscreen=%s\tfloating=%s\n", label, rule->tag,
	        rule->monitor != NULL ? rule->monitor : "-",
	        rule->set_fullscreen ? (rule->fullscreen ? "yes" : "no") : "default",
	        rule->set_floating ? (rule->floating ? "yes" : "no") : "default");
}

/* "yes", "no" or "default" into a tri-state */
static gboolean
parse_tristate(
	const gchar *text,
	gboolean    *set,
	gboolean    *value
){
	if (g_strcmp0(text, "yes") == 0 || g_strcmp0(text, "true") == 0)
		*set = *value = TRUE;
	else if (g_strcmp0(text, "no") == 0 || g_strcmp0(text, "false") == 0)
	{
		*set = TRUE;
		*value = FALSE;
	}
	else if (g_strcmp0(text, "default") == 0)
		*set = *value = FALSE;
	else
		return FALSE;
	return TRUE;
}

/* gowl status | rule ITEM [tag=N monitor=NAME fullscreen=yes|no|default floating=...] [--clear] | rules */
static gint
verb_gowl(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autoptr(GError) error = NULL;
	LaunchGowl *gowl = launch_app_get_gowl(cli->app);
	gboolean clear = FALSE;
	gint status = CLI_OK;
	GOptionEntry entries[] = {
		{ "clear", 0, 0, G_OPTION_ARG_NONE, &clear, "rule: remove the item's rule", NULL },
		{ NULL }
	};

	if (!cli_parse(verb("gowl"), entries,
	               "ACTION is one of:\n"
	               "  status                  gowl's socket and the defaults\n"
	               "  rule ITEM [K=V...]      show or set where an item's windows go:\n"
	               "                          tag=1..31 (0 none), monitor=NAME (\"\" none),\n"
	               "                          fullscreen=yes|no|default, floating=yes|no|default\n"
	               "  rules                   every item with a rule\n\n"
	               "Examples:\n"
	               "  librelaunch gowl status\n"
	               "  librelaunch gowl rule 'Hollow Knight' tag=9 fullscreen=yes\n"
	               "  librelaunch gowl rule 'Krita' monitor=DP-2 tag=3\n"
	               "  librelaunch gowl rule 'Krita' --clear",
	               &argc, &argv))
		return CLI_USAGE;
	if (argc < 2 || g_strcmp0(argv[1], "status") == 0)
	{
		g_autofree gchar *path = launch_gowl_get_socket_path(cli->config);

		g_print("socket\t%s\n", path);
		g_print("running\t%s\n", g_file_test(path, G_FILE_TEST_EXISTS) ? "yes" : "no");
		g_print("enabled\t%s\n", cli->config->gowl.enabled ? "yes" : "no");
		g_print("games_tag\t%d\nfullscreen_games\t%s\nfollow\t%s\nreturn_on_exit\t%s\nfloat_picker\t%s\n",
		        cli->config->gowl.games_tag, cli->config->gowl.fullscreen_games ? "yes" : "no",
		        cli->config->gowl.follow ? "yes" : "no", cli->config->gowl.return_on_exit ? "yes" : "no",
		        cli->config->gowl.float_picker ? "yes" : "no");
		return CLI_OK;
	}
	if (g_strcmp0(argv[1], "rules") == 0)
	{
		GListModel *model = G_LIST_MODEL(cli->library);
		guint i;

		for (i = 0; i < g_list_model_get_n_items(model); i++)
		{
			g_autoptr(LaunchItem) item = g_list_model_get_item(model, i);
			g_autoptr(LaunchGowlRule) rule = launch_gowl_get_rule(gowl, item);

			if (rule->tag > 0 || rule->monitor != NULL || rule->set_fullscreen || rule->set_floating)
				print_rule(launch_item_get_title(item), rule);
		}
		return CLI_OK;
	}
	if (g_strcmp0(argv[1], "rule") == 0)
	{
		g_autoptr(LaunchGowlRule) rule = NULL;
		g_autoptr(LaunchGowlRule) effective = NULL;
		LaunchItem *item;
		gint i;

		if (argc < 3)
		{
			g_printerr("librelaunch gowl rule ITEM [K=V...]\n");
			return CLI_USAGE;
		}
		if ((item = cli_lookup(cli, argv[2], &status)) == NULL)
			return status;
		rule = clear ? g_new0(LaunchGowlRule, 1) : launch_gowl_get_rule(gowl, item);
		for (i = 3; i < argc; i++)
		{
			g_auto(GStrv) kv = g_strsplit(argv[i], "=", 2);
			gboolean ok = kv[0] != NULL && kv[1] != NULL;

			if (ok && g_strcmp0(kv[0], "tag") == 0)
			{
				gchar *end = NULL;

				rule->tag = (gint)g_ascii_strtoll(kv[1], &end, 10);
				ok = end != kv[1] && *end == '\0';
			}
			else if (ok && g_strcmp0(kv[0], "monitor") == 0)
			{
				g_free(rule->monitor);
				rule->monitor = *kv[1] != '\0' ? g_strdup(kv[1]) : NULL;
			}
			else if (ok && g_strcmp0(kv[0], "fullscreen") == 0)
				ok = parse_tristate(kv[1], &rule->set_fullscreen, &rule->fullscreen);
			else if (ok && g_strcmp0(kv[0], "floating") == 0)
				ok = parse_tristate(kv[1], &rule->set_floating, &rule->floating);
			else
				ok = FALSE;
			if (!ok)
			{
				g_printerr("librelaunch gowl rule: \"%s\" is not tag=N, monitor=NAME, fullscreen=… or floating=…\n",
				           argv[i]);
				return CLI_USAGE;
			}
		}
		if ((argc > 3 || clear) && !launch_gowl_set_rule(gowl, item, rule, &error))
			return cli_report(error);
		effective = launch_gowl_get_effective_rule(gowl, item);
		print_rule("rule", rule);
		print_rule("applied", effective);
		return CLI_OK;
	}
	g_printerr("librelaunch gowl: unknown action \"%s\" (see --help)\n", argv[1]);
	return CLI_USAGE;
}

/* desktop ITEM [--remove]: a .desktop entry so other launchers start it through librelaunch */
static gint
verb_desktop(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *path = NULL;
	gboolean remove = FALSE;
	LaunchItem *item;
	gint status;
	GOptionEntry entries[] = {
		{ "remove", 'r', 0, G_OPTION_ARG_NONE, &remove, "Remove the entry instead", NULL },
		{ NULL }
	};

	if (!cli_parse(verb("desktop"), entries,
	               "Writes $XDG_DATA_HOME/applications/librelaunch-ID.desktop, so the desktop's menus, rofi or gowl\n"
	               "start the item through librelaunch (profiles, wrappers and tracking apply).\n\n"
	               "Examples:\n  librelaunch desktop 'Half-Life 2'\n  librelaunch desktop 'Half-Life 2' --remove",
	               &argc, &argv))
		return CLI_USAGE;
	if (argc != 2)
	{
		g_printerr("librelaunch desktop: name one item\n");
		return CLI_USAGE;
	}
	status = CLI_OK;
	item = cli_lookup(cli, argv[1], &status);
	if (item == NULL)
		return status;
	if (remove)
		return launch_desktop_entry_remove(launch_item_get_id(item), &error) ? CLI_OK : cli_report(error);
	path = launch_desktop_entry_export(cli->library, item, &error);
	if (path == NULL)
		return cli_report(error);
	g_print("%s\n", path);
	return CLI_OK;
}

/* -- plugins -------------------------------------------------------------------------------- */

static const gchar *
plugin_state(
	LaunchPluginManager *manager,
	LaunchPlugin        *plugin
){
	if (launch_plugin_is_loaded(plugin))
		return "loaded";
	if (launch_plugin_get_load_error(plugin) != NULL)
		return "failed";
	return launch_plugin_manager_is_enabled(manager, launch_plugin_get_id(plugin)) ? "enabled" : "off";
}

/* a string list option with @value added or removed */
static gchar **
list_with(
	gchar       **list,
	const gchar  *value,
	gboolean      add
){
	GPtrArray *out = g_ptr_array_new();
	guint i;

	for (i = 0; list != NULL && list[i] != NULL; i++)
	{
		if (g_strcmp0(list[i], value) != 0)
			g_ptr_array_add(out, g_strdup(list[i]));
	}
	if (add)
		g_ptr_array_add(out, g_strdup(value));
	g_ptr_array_add(out, NULL);
	return (gchar **)g_ptr_array_free(out, FALSE);
}

static gint
plugin_enable(
	CliContext   *cli,
	LaunchPlugin *plugin,
	gchar       **grants,
	gboolean      yes
){
	g_autoptr(GError) error = NULL;
	g_auto(GStrv) enable = NULL;
	g_auto(GStrv) grant_list = NULL;
	const gchar *id = launch_plugin_get_id(plugin);
	gboolean native = g_strcmp0(launch_plugin_get_runtime(plugin), "crispy") == 0;
	guint i;

	if (!yes)
	{
		gchar answer[8];

		if (!isatty(STDIN_FILENO))
		{
			g_printerr("librelaunch plugin: pass --yes to enable without a terminal to confirm on\n");
			return CLI_USAGE;
		}
		g_printerr("Enable %s (%s, %s)?\n", id, launch_plugin_get_name(plugin), launch_plugin_get_runtime(plugin));
		if (native)
			g_printerr("  It is native code: it runs inside librelaunch with everything you can do.\n");
		else
		{
			g_printerr("  It runs sandboxed.");
			for (i = 0; grants != NULL && grants[i] != NULL; i++)
				g_printerr("%s%s", i == 0 ? " Granted: " : ", ", grants[i]);
			g_printerr("\n");
		}
		g_printerr("  From %s\n[y/N] ", launch_plugin_get_dir(plugin));
		if (fgets(answer, sizeof(answer), stdin) == NULL || (answer[0] != 'y' && answer[0] != 'Y'))
			return CLI_ERROR;
	}
	enable = list_with(cli->config->plugins.enable, id, TRUE);
	grant_list = g_strdupv(cli->config->plugins.grants);
	for (i = 0; grants != NULL && grants[i] != NULL; i++)
	{
		g_autofree gchar *entry = g_strdup_printf("%s:%s", id, grants[i]);
		gchar **next = list_with(grant_list, entry, TRUE);

		g_strfreev(grant_list);
		grant_list = next;
	}
	if (!launch_config_set_boolean(cli->config, "plugins.enabled", TRUE, &error) ||
	    !launch_config_set_string_list(cli->config, "plugins.enable", (const gchar * const *)enable, &error) ||
	    !launch_config_set_string_list(cli->config, "plugins.grants", (const gchar * const *)grant_list, &error) ||
	    !launch_config_save(cli->config, &error))
		return cli_report(error);
	g_printerr("librelaunch: enabled %s (running instances load it when restarted)\n", id);
	return CLI_OK;
}

static gint
plugin_disable(
	CliContext  *cli,
	const gchar *id
){
	g_autoptr(GError) error = NULL;
	g_auto(GStrv) enable = list_with(cli->config->plugins.enable, id, FALSE);
	g_autoptr(GPtrArray) grants = g_ptr_array_new();
	g_autofree gchar *prefix = g_strdup_printf("%s:", id);
	guint i;

	for (i = 0; cli->config->plugins.grants != NULL && cli->config->plugins.grants[i] != NULL; i++)
	{
		if (!g_str_has_prefix(cli->config->plugins.grants[i], prefix))
			g_ptr_array_add(grants, cli->config->plugins.grants[i]);
	}
	g_ptr_array_add(grants, NULL);
	if (!launch_config_set_string_list(cli->config, "plugins.enable", (const gchar * const *)enable, &error) ||
	    !launch_config_set_string_list(cli->config, "plugins.grants", (const gchar * const *)grants->pdata, &error) ||
	    !launch_config_save(cli->config, &error))
		return cli_report(error);
	return CLI_OK;
}

/* plugin new RUNTIME ID: a working skeleton in the user's plugin directory */
static gint
plugin_new(
	const gchar *runtime,
	const gchar *id,
	const gchar *dir_option
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *base = dir_option != NULL ? g_strdup(dir_option)
	                                            : g_build_filename(g_get_user_data_dir(), "librelaunch", "plugins", NULL);
	g_autofree gchar *dir = g_build_filename(base, id, NULL);
	g_autofree gchar *manifest_path = g_build_filename(dir, "plugin.yaml", NULL);
	g_autofree gchar *manifest = NULL;
	g_autofree gchar *entry_path = NULL;
	const gchar *entry;
	const gchar *source;

	if (g_file_test(dir, G_FILE_TEST_EXISTS))
	{
		g_printerr("librelaunch plugin: %s exists\n", dir);
		return CLI_CONFLICT;
	}
	if (g_strcmp0(runtime, "lua") == 0)
	{
		entry = "main.lua";
		source = "-- a librelaunch plugin\n\nfunction register()\n\tlaunch.register_command(\"hello\", \"Say hello\")\nend\n\n"
		         "function on_command(ev)\n\treturn \"Hello from \" .. launch.plugin_id\nend\n";
	}
	else if (g_strcmp0(runtime, "tallow") == 0)
	{
		entry = "main.tlw";
		source = "/* a librelaunch plugin */\nimport launch;\n\nfn plugin_register() {\n\tregister_command(\"hello\", \"Say hello\");\n}\n\n"
		         "fn on_command(ev: Event) -> own ?str {\n\treturn some \"Hello!\".dup();\n}\n";
	}
	else if (g_strcmp0(runtime, "crispy") == 0)
	{
		entry = "plugin.c";
		source = "/* a librelaunch plugin */\n#include <librelaunch.h>\n\nextern const guint launch_plugin_abi_version;\n"
		         "gboolean launch_plugin_register(LaunchPlugin *plugin, GError **error);\n\n"
		         "const guint launch_plugin_abi_version = LAUNCH_PLUGIN_ABI_VERSION;\n\n"
		         "gboolean\nlaunch_plugin_register(\n\tLaunchPlugin  *plugin,\n\tGError       **error\n){\n"
		         "\treturn launch_plugin_register_command(plugin, \"hello\", \"Say hello\", error);\n}\n";
	}
	else
	{
		g_printerr("librelaunch plugin new: lua, tallow or crispy\n");
		return CLI_USAGE;
	}
	manifest = g_strdup_printf("id: %s\nname: %s\nversion: 0.1.0\ndescription: \"\"\nruntime: %s\nentry: %s\n"
	                           "hooks: [command]\ncapabilities: []\n", id, id, runtime, entry);
	entry_path = g_build_filename(dir, entry, NULL);
	if (g_mkdir_with_parents(dir, 0755) != 0 || !g_file_set_contents(manifest_path, manifest, -1, &error) ||
	    !g_file_set_contents(entry_path, source, -1, &error))
	{
		g_printerr("librelaunch plugin: cannot write %s%s%s\n", dir, error != NULL ? ": " : "",
		           error != NULL ? error->message : "");
		return CLI_ERROR;
	}
	g_print("%s\n", dir);
	g_printerr("librelaunch: created %s; enable it with: librelaunch plugin enable %s\n", dir, id);
	return CLI_OK;
}

static gint
verb_plugin(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_auto(GStrv) grants = NULL;
	g_autofree gchar *dir_option = NULL;
	LaunchPluginManager *manager;
	LaunchPlugin *plugin;
	gboolean yes = FALSE;
	guint i;
	GOptionEntry entries[] = {
		{ "grant", 'g', 0, G_OPTION_ARG_STRING_ARRAY, &grants, "enable: grant a capability (write, launch, network, files)",
		  "CAP" },
		{ "yes", 'y', 0, G_OPTION_ARG_NONE, &yes, "enable: do not ask", NULL },
		{ "dir", 0, 0, G_OPTION_ARG_FILENAME, &dir_option, "new: create the plugin in DIR", "DIR" },
		{ NULL }
	};

	if (!cli_parse(verb("plugin"), entries,
	               "Plugins are opt-in: list shows every plugin found, enable turns one on (asking first).\n\n"
	               "Actions:\n  list | info ID | enable ID [--grant CAP] | disable ID | run ID COMMAND [ARG] |\n"
	               "  new lua|tallow|crispy ID [--dir DIR]\n\n"
	               "Examples:\n  librelaunch plugin list\n  librelaunch plugin enable hello-lua --grant write\n"
	               "  librelaunch plugin run hello-lua launches 'Half-Life 2'\n  librelaunch plugin new lua my-plugin",
	               &argc, &argv))
		return CLI_USAGE;
	manager = launch_app_get_plugins(cli->app);
	/* list, info and enable need every plugin found, enabled or not: with
	 * none enabled at start-up nothing was looked for yet */
	if (argc >= 2 && (g_strcmp0(argv[1], "list") == 0 || g_strcmp0(argv[1], "info") == 0 ||
	                  g_strcmp0(argv[1], "enable") == 0))
	{
		g_autoptr(GPtrArray) found = launch_plugin_manager_list(manager);

		if (found->len == 0)
			launch_plugin_manager_load(manager);
	}
	if (argc == 2 && g_strcmp0(argv[1], "list") == 0)
	{
		g_autoptr(GPtrArray) plugins = launch_plugin_manager_list(manager);

		for (i = 0; i < plugins->len; i++)
		{
			plugin = g_ptr_array_index(plugins, i);
			g_print("%-20s %-7s %-8s %s\n", launch_plugin_get_id(plugin), launch_plugin_get_runtime(plugin),
			        plugin_state(manager, plugin), launch_plugin_get_description(plugin));
		}
		if (plugins->len == 0)
		{
			g_auto(GStrv) dirs = launch_plugin_manager_get_search_dirs(manager);

			g_printerr("librelaunch: no plugins found in %s (librelaunch plugin new lua NAME makes one)\n", dirs[0]);
		}
		return CLI_OK;
	}
	if (argc == 3 && g_strcmp0(argv[1], "info") == 0)
	{
		g_auto(GStrv) commands = NULL;
		g_autofree gchar *hooks = NULL;
		g_autofree gchar *wanted = NULL;
		g_autoptr(GString) granted = g_string_new(NULL);
		const gchar * const *caps;

		plugin = launch_plugin_manager_lookup(manager, argv[2]);
		if (plugin == NULL)
		{
			g_printerr("librelaunch plugin: no plugin \"%s\"\n", argv[2]);
			return CLI_NOT_FOUND;
		}
		caps = launch_plugin_get_capabilities(plugin);
		for (i = 0; caps[i] != NULL; i++)
		{
			if (launch_plugin_is_granted(plugin, caps[i]))
				g_string_append_printf(granted, "%s%s", granted->len > 0 ? ", " : "", caps[i]);
		}
		hooks = g_strjoinv(", ", (gchar **)launch_plugin_get_hooks(plugin));
		wanted = g_strjoinv(", ", (gchar **)caps);
		commands = launch_plugin_list_commands(plugin);
		g_print("id:           %s\nname:         %s\nversion:      %s\nruntime:      %s\nstate:        %s\n"
		        "directory:    %s\nhooks:        %s\nasks for:     %s\ngranted:      %s\n",
		        launch_plugin_get_id(plugin), launch_plugin_get_name(plugin), launch_plugin_get_version(plugin),
		        launch_plugin_get_runtime(plugin), plugin_state(manager, plugin), launch_plugin_get_dir(plugin), hooks,
		        *wanted != '\0' ? wanted : "nothing", granted->len > 0 ? granted->str : "nothing");
		for (i = 0; commands[i] != NULL; i++)
			g_print("command:      %s - %s\n", commands[i], launch_plugin_get_command_description(plugin, commands[i]));
		if (launch_plugin_get_load_error(plugin) != NULL)
			g_print("error:        %s\n", launch_plugin_get_load_error(plugin));
		return CLI_OK;
	}
	if (argc == 3 && g_strcmp0(argv[1], "enable") == 0)
	{
		plugin = launch_plugin_manager_lookup(manager, argv[2]);
		if (plugin == NULL)
		{
			g_printerr("librelaunch plugin: no plugin \"%s\" (librelaunch plugin list)\n", argv[2]);
			return CLI_NOT_FOUND;
		}
		return plugin_enable(cli, plugin, grants, yes);
	}
	if (argc == 3 && g_strcmp0(argv[1], "disable") == 0)
		return plugin_disable(cli, argv[2]);
	if ((argc == 4 || argc == 5) && g_strcmp0(argv[1], "run") == 0)
	{
		g_autoptr(GError) error = NULL;
		g_autofree gchar *output = NULL;

		if (!launch_plugin_manager_run_command(manager, argv[2], argv[3], argc == 5 ? argv[4] : NULL, &output, &error))
			return cli_report(error);
		if (output != NULL)
			g_print("%s\n", output);
		return CLI_OK;
	}
	if (argc == 4 && g_strcmp0(argv[1], "new") == 0)
		return plugin_new(argv[2], argv[3], dir_option);
	g_printerr("librelaunch plugin: list | info ID | enable ID | disable ID | run ID COMMAND [ARG] | new RUNTIME ID\n");
	return CLI_USAGE;
}

/* -- the table ---------------------------------------------------------------------------- */

const CliVerb launch_cli_verbs[] = {
	{ "list", "", "List items (filters, sort, formats incl. fzf)", verb_list },
	{ "search", "WORDS...", "Full-text search", verb_search },
	{ "show", "ITEM", "Show an item: details, profiles, notes, history", verb_show },
	{ "launch", "ITEM", "Launch an item", verb_launch },
	{ "pick", "", "Choose with fzf and launch", verb_pick },
	{ "art", "ITEM", "List covers (or heroes, logos, icons) to choose from; --set one", verb_art },
	{ "stats", "", "Playtime over the last weeks (--format org for notes)", verb_stats },
	{ "health", "", "What is wrong: items that cannot launch, missing covers, duplicates", verb_health },
	{ "random", "", "Pick something to play (the never played first)", verb_random },
	{ "stop", "ITEM", "Stop an item's running session (needs a running instance)", verb_stop },
	{ "scan", "[PROVIDER]", "Scan providers for items", verb_scan },
	{ "add", "PROGRAM", "Add an item", verb_add },
	{ "edit", "ITEM", "Change an item's fields", verb_edit },
	{ "remove", "ITEM", "Remove an item", verb_remove },
	{ "tag", "ITEM TAG...", "Add tags", verb_tag },
	{ "untag", "ITEM TAG...", "Remove tags", verb_untag },
	{ "note", "ITEM TEXT", "Add (or --remove) a note", verb_note },
	{ "link", "ITEM URL", "Add (or --remove) a related link", verb_link },
	{ "meta", "ITEM [KEY [VALUE]]", "List, get or set metadata", verb_meta },
	{ "profile", "ACTION ITEM [NAME]", "List, add, set, default or remove profiles", verb_profile },
	{ "sessions", "[ITEM]", "Launch history", verb_sessions },
	{ "query", "LQL", "Query the library with LQL", verb_query },
	{ "collection", "ACTION [NAME] [ITEM...]", "Manage collections and smart collections", verb_collection },
	{ "export", "[FILE]", "Export the library as YAML", verb_export },
	{ "import", "FILE", "Merge an export into the library", verb_import },
	{ "providers", "", "List providers and their state", verb_providers },
	{ "runners", "", "List Wine, Proton and umu runners", verb_runners },
	{ "systems", "", "List emulator systems", verb_systems },
	{ "build", "ITEM", "Build (or --update) a source item", verb_build },
	{ "fetch", "ITEM...", "Fetch metadata and artwork (or --all, --missing)", verb_fetch },
	{ "sources", "", "List metadata sources and their keys", verb_sources },
	{ "secret", "set|delete NAME", "Store or remove a metadata API key", verb_secret },
	{ "plugin", "ACTION [ID]", "List, enable, disable, run or create plugins", verb_plugin },
	{ "desktop", "ITEM", "Export (or --remove) a .desktop entry for an item", verb_desktop },
	{ "saves", "ACTION [ITEM...]", "Back up, restore and locate save games", verb_saves },
	{ "gowl", "ACTION [ITEM]", "Where launched windows go under the gowl compositor", verb_gowl },
	{ "media", "ACTION [ARGS...]", "Media servers (Jellyfin, Plex): add, sync, continue, play", cli_verb_media },
	{ NULL, NULL, NULL, NULL }
};
