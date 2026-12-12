/* launch-cli-media.c - the `media` verb: servers, sync, continue, play
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Everything goes through LaunchMediaManager.  Secrets are read from
 * stdin (--password-stdin, --token-stdin), never from arguments, so they
 * stay out of the shell history and /proc.  Code sign-ins (Jellyfin Quick
 * Connect, the plex.tv PIN) print the code and link to stderr and wait.
 * Playing hands the launch to a running instance when there is one (it
 * reports progress); otherwise this process plays and reports.
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "launch-cli-private.h"

/* how long a code sign-in is waited for when the server names no expiry */
#define CODE_WAIT_SECONDS (600)

/* one line of stdin, without its newline; NULL at end of input */
static gchar *
read_secret(
	void
){
	gchar buffer[4096];
	gsize len;

	if (fgets(buffer, sizeof(buffer), stdin) == NULL)
		return NULL;
	len = strlen(buffer);
	while (len > 0 && (buffer[len - 1] == '\n' || buffer[len - 1] == '\r'))
		buffer[--len] = '\0';
	return len > 0 ? g_strdup(buffer) : NULL;
}

/* "3h ago" for a sync time, "never" */
static gchar *
sync_age(
	gint64 when
){
	gint64 now = g_get_real_time() / G_USEC_PER_SEC;
	g_autofree gchar *span = NULL;

	if (when <= 0)
		return g_strdup("never");
	span = cli_format_duration(MAX(now - when, 1));
	return g_strdup_printf("%s ago", span);
}

/* "1:02:03" or "2:03" for milliseconds */
static gchar *
clock_text(
	gint64 ms
){
	gint64 s = ms / 1000;

	if (s >= 3600)
		return g_strdup_printf("%" G_GINT64_FORMAT ":%02" G_GINT64_FORMAT ":%02" G_GINT64_FORMAT, s / 3600,
		                       (s / 60) % 60, s % 60);
	return g_strdup_printf("%" G_GINT64_FORMAT ":%02" G_GINT64_FORMAT, s / 60, s % 60);
}

/* prints entries as lines, or JSON */
static void
print_entries(
	LaunchMediaManager *media,
	GPtrArray          *entries,
	gboolean            json
){
	guint i;

	if (json)
	{
		JsonArray *array = json_array_new();
		g_autoptr(JsonNode) node = json_node_new(JSON_NODE_ARRAY);

		for (i = 0; i < entries->len; i++)
		{
			LaunchMediaEntry *entry = g_ptr_array_index(entries, i);
			JsonNode *one = launch_media_entry_to_json(entry);
			LaunchItem *item = launch_media_manager_get_entry_item(media, entry);

			/* the library item it belongs to, for `media play ITEM --episode REF` */
			json_object_set_string_member(json_node_get_object(one), "item_id",
			                              item != NULL ? launch_item_get_id(item) : NULL);
			json_array_add_element(array, one);
		}
		json_node_take_array(node, array);
		cli_print_json(node);
		return;
	}
	for (i = 0; i < entries->len; i++)
	{
		LaunchMediaEntry *e = g_ptr_array_index(entries, i);
		g_autofree gchar *label = launch_media_entry_get_label(e);
		g_autofree gchar *where = clock_text(e->position);
		g_autofree gchar *length = clock_text(e->duration);
		const gchar *state;

		if (e->kind == LAUNCH_MEDIA_ENTRY_SEASON || e->kind == LAUNCH_MEDIA_ENTRY_SHOW)
			state = e->unplayed > 0 ? "" : "watched";
		else
			state = e->played ? "watched" : (e->position > 0 ? "in progress" : "");
		if (e->kind == LAUNCH_MEDIA_ENTRY_SEASON)
			g_print("%s\t%s\t%d unwatched\t%s\n", e->ref, label, e->unplayed, state);
		else
			g_print("%s\t%s\t%s/%s\t%s\n", e->ref, label, e->position > 0 ? where : "-", e->duration > 0 ? length : "-",
			        state);
	}
}

/* -- signing in ----------------------------------------------------------------- */

typedef struct
{
	gchar    *user;
	gboolean  password_stdin;
	gboolean  token_stdin;
	gboolean  quick_connect;
	gboolean  pin;
	gchar    *choose;       /* plex: the account's server to add */
} SignIn;

/* polls a code sign-in until done, printing the code once */
static gchar *
wait_for_code(
	LaunchMediaManager  *media,
	LaunchMediaServer   *server,
	LaunchMediaLogin    *login,
	GError             **error
){
	gint64 until;

	if (!launch_media_manager_login_begin(media, server, login, NULL, error))
		return NULL;
	if (login->method == LAUNCH_MEDIA_LOGIN_PIN)
		g_printerr("Open this link and sign in to approve librelaunch:\n  %s\n", login->link);
	else
		g_printerr("Approve this code in a signed-in client (Quick Connect): %s\n  (%s)\n", login->code, login->link);
	g_printerr("Waiting...\n");
	until = login->expires > 0 ? login->expires : g_get_real_time() / G_USEC_PER_SEC + CODE_WAIT_SECONDS;
	for (;;)
	{
		gchar *token = NULL;
		LaunchMediaLoginStatus status;

		status = launch_media_manager_login_finish(media, server, login, &token, NULL, error);
		if (status == LAUNCH_MEDIA_LOGIN_DONE)
			return token;
		if (status == LAUNCH_MEDIA_LOGIN_FAILED)
			return NULL;
		if (g_get_real_time() / G_USEC_PER_SEC > until)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_AUTH, "the code was not approved in time");
			return NULL;
		}
		g_usleep((gulong)MAX(login->interval, 1) * G_USEC_PER_SEC);
	}
}

/* turns an account token into one server's: discover, choose, reach */
static gchar *
choose_discovered(
	LaunchMediaManager  *media,
	LaunchMediaServer   *server,
	const gchar         *account,
	const gchar         *wanted,
	GError             **error
){
	g_autoptr(GPtrArray) found = NULL;
	LaunchMediaDiscovered *chosen = NULL;
	guint i;

	found = launch_media_manager_discover(media, server, account, NULL, error);
	if (found == NULL)
		return NULL;
	for (i = 0; i < found->len; i++)
	{
		LaunchMediaDiscovered *d = g_ptr_array_index(found, i);

		if (wanted == NULL ? found->len == 1
		                   : (g_ascii_strcasecmp(d->name != NULL ? d->name : "", wanted) == 0 ||
		                      g_strcmp0(d->machine_id, wanted) == 0))
			chosen = d;
	}
	if (chosen == NULL)
	{
		g_autoptr(GString) names = g_string_new(NULL);

		for (i = 0; i < found->len; i++)
		{
			LaunchMediaDiscovered *d = g_ptr_array_index(found, i);

			g_string_append_printf(names, "\n  %s%s", d->name, d->owned ? "" : " (shared)");
		}
		if (found->len == 0)
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "the account reaches no server");
		else
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "%s; choose one with --server NAME:%s",
			            wanted != NULL ? "no such server" : "the account reaches several servers", names->str);
		return NULL;
	}
	if (!launch_media_manager_choose_address(media, server, chosen, NULL, error))
		return NULL;
	return g_strdup(chosen->token);
}

/* signs @server in as asked; returns its token */
static gchar *
sign_in(
	LaunchMediaManager  *media,
	LaunchMediaServer   *server,
	SignIn              *how,
	GError             **error
){
	g_autoptr(LaunchMediaLogin) login = NULL;
	g_autofree gchar *secret = NULL;
	g_autofree gchar *token = NULL;
	gboolean has_url = server->url != NULL && *server->url != '\0';

	if ((how->password_stdin || how->token_stdin) && (secret = read_secret()) == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "nothing on stdin");
		return NULL;
	}
	if (how->quick_connect)
		login = launch_media_login_new(LAUNCH_MEDIA_LOGIN_QUICK_CONNECT, NULL, NULL);
	else if (how->pin)
		login = launch_media_login_new(LAUNCH_MEDIA_LOGIN_PIN, NULL, NULL);
	else if (how->password_stdin)
		login = launch_media_login_new(LAUNCH_MEDIA_LOGIN_PASSWORD, how->user, secret);
	else if (how->token_stdin)
		login = launch_media_login_new(LAUNCH_MEDIA_LOGIN_TOKEN, how->user, secret);
	else
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID,
		            "say how to sign in: --password-stdin, --token-stdin, --quick-connect or --pin");
		return NULL;
	}
	if (login->method == LAUNCH_MEDIA_LOGIN_PASSWORD && (how->user == NULL || *how->user == '\0'))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "--password-stdin needs --user NAME");
		return NULL;
	}

	if (login->method == LAUNCH_MEDIA_LOGIN_QUICK_CONNECT || login->method == LAUNCH_MEDIA_LOGIN_PIN)
		token = wait_for_code(media, server, login, error);
	else
	{
		LaunchMediaLoginStatus status;

		/* a Plex token without an address is an account's: discover */
		if (!has_url && login->method == LAUNCH_MEDIA_LOGIN_TOKEN)
			return choose_discovered(media, server, login->secret, how->choose, error);
		if (!launch_media_manager_login_begin(media, server, login, NULL, error))
			return NULL;
		status = launch_media_manager_login_finish(media, server, login, &token, NULL, error);
		if (status != LAUNCH_MEDIA_LOGIN_DONE)
			return NULL;
	}
	if (token == NULL)
		return NULL;
	/* a PIN signs in the account: pick its server */
	if (login->method == LAUNCH_MEDIA_LOGIN_PIN)
		return choose_discovered(media, server, token, how->choose, error);
	return g_steal_pointer(&token);
}

/* -- actions -------------------------------------------------------------------- */

static gint
list_servers(
	CliContext *cli,
	gboolean    json
){
	LaunchMediaManager *media = launch_app_get_media(cli->app);
	g_autoptr(GPtrArray) servers = launch_media_manager_list_servers(media, NULL);
	guint i;

	if (json)
	{
		JsonArray *array = json_array_new();
		g_autoptr(JsonNode) node = json_node_new(JSON_NODE_ARRAY);

		for (i = 0; i < servers->len; i++)
			json_array_add_element(array, launch_media_server_to_json(g_ptr_array_index(servers, i)));
		json_node_take_array(node, array);
		cli_print_json(node);
		return CLI_OK;
	}
	for (i = 0; i < servers->len; i++)
	{
		LaunchMediaServer *s = g_ptr_array_index(servers, i);
		g_autofree gchar *age = sync_age(s->last_sync);

		g_print("%s\t%s\t%s\t%s\t%s\t%s%s%s\n", s->id, s->backend, s->name, s->url,
		        s->user_name != NULL && *s->user_name != '\0' ? s->user_name : "-", s->enabled ? "synced " : "disabled, ",
		        s->enabled ? age : age, s->verify_tls ? "" : "\tTLS not verified");
	}
	return CLI_OK;
}

/* `media libraries [SERVER]`: each server's libraries */
static gint
list_libraries(
	CliContext  *cli,
	const gchar *server,
	gboolean     json
){
	LaunchMediaManager *media = launch_app_get_media(cli->app);
	g_autoptr(GPtrArray) libraries = NULL;
	g_autoptr(GPtrArray) servers = launch_media_manager_list_servers(media, NULL);
	guint i;

	if (server != NULL)
	{
		g_autoptr(LaunchMediaServer) found = launch_media_manager_find_server(media, server);

		if (found == NULL)
		{
			g_printerr("librelaunch media libraries: no media server \"%s\"\n", server);
			return CLI_NOT_FOUND;
		}
	}
	libraries = launch_media_manager_list_libraries(media, server);
	if (json)
	{
		JsonArray *array = json_array_new();
		g_autoptr(JsonNode) node = json_node_new(JSON_NODE_ARRAY);

		for (i = 0; i < libraries->len; i++)
			json_array_add_element(array, launch_media_library_to_json(g_ptr_array_index(libraries, i)));
		json_node_take_array(node, array);
		cli_print_json(node);
		return CLI_OK;
	}
	for (i = 0; i < libraries->len; i++)
	{
		LaunchMediaLibrary *library = g_ptr_array_index(libraries, i);
		const gchar *server_name = library->server_id;
		guint s;

		for (s = 0; s < servers->len; s++)
		{
			LaunchMediaServer *candidate = g_ptr_array_index(servers, s);

			if (g_strcmp0(candidate->id, library->server_id) == 0)
				server_name = candidate->name;
		}
		g_print("%s\t%s\t%s\t%s\t%u items\t%s\n", server_name, library->id, library->name,
		        launch_enum_to_nick(LAUNCH_TYPE_MEDIA_LIBRARY_KIND, library->kind), library->items,
		        library->in_all_items ? "in All items" : "not in All items");
	}
	return CLI_OK;
}

/* `media library show|hide SERVER LIBRARY` */
static gint
library_action(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autoptr(GError) error = NULL;
	gboolean show;

	if (argc < 5 || (g_strcmp0(argv[2], "show") != 0 && g_strcmp0(argv[2], "hide") != 0))
	{
		g_printerr("librelaunch media library: show|hide SERVER LIBRARY\n");
		return CLI_USAGE;
	}
	show = g_strcmp0(argv[2], "show") == 0;
	if (!launch_media_manager_set_library_in_all_items(launch_app_get_media(cli->app), argv[3], argv[4], show,
	                                                   &error))
		return cli_report(error);
	g_print("%s %s All items\n", argv[4], show ? "is in" : "left");
	return CLI_OK;
}

/* on a terminal: a server's items are stored (artwork comes after) */
static void
on_cli_synced(
	LaunchMediaManager *media,
	const gchar        *server_id,
	guint               added,
	guint               updated,
	guint               removed,
	gpointer            user_data
){
	g_autoptr(LaunchMediaServer) server = launch_media_manager_find_server(media, server_id);

	(void)user_data;
	g_printerr("%s: %u added, %u updated, %u removed\n", server != NULL ? server->name : server_id, added, updated,
	           removed);
}

/* on a terminal: how much artwork is left, on one line */
static void
on_cli_artwork(
	LaunchMediaManager *media,
	const gchar        *server_id,
	guint               stored,
	guint               remaining,
	gpointer            user_data
){
	(void)media;
	(void)server_id;
	(void)stored;
	(void)user_data;
	if (remaining > 0)
		g_printerr("\rartwork: %u to download   ", remaining);
	else
		g_printerr("\rartwork: done                \n");
}

/* prints a sync's outcome (and its progress, on a terminal) */
static gint
run_sync(
	CliContext  *cli,
	const gchar *server_id,
	gboolean     full
){
	g_autoptr(GError) error = NULL;
	LaunchMediaManager *media = launch_app_get_media(cli->app);
	gulong synced_id = 0;
	gulong artwork_id = 0;
	guint added = 0;
	guint updated = 0;
	guint removed = 0;
	gboolean ok;

	/* the items are stored first, then the artwork downloads: say so */
	if (isatty(STDERR_FILENO))
	{
		synced_id = g_signal_connect(media, "synced", G_CALLBACK(on_cli_synced), NULL);
		artwork_id = g_signal_connect(media, "artwork-fetched", G_CALLBACK(on_cli_artwork), NULL);
	}
	ok = launch_media_manager_sync(media, server_id, full, NULL, &added, &updated, &removed, &error);
	g_clear_signal_handler(&synced_id, media);
	g_clear_signal_handler(&artwork_id, media);
	if (!ok)
		return cli_report(error);
	g_print("%u added, %u updated, %u removed\n", added, updated, removed);
	return CLI_OK;
}

static gint
server_action(
	CliContext  *cli,
	gint         argc,
	gchar      **argv,
	SignIn      *how,
	const gchar *name,
	gboolean     insecure,
	gboolean     no_sync,
	gboolean     yes
){
	g_autoptr(GError) error = NULL;
	LaunchMediaManager *media = launch_app_get_media(cli->app);
	const gchar *action = argc > 2 ? argv[2] : NULL;

	if (g_strcmp0(action, "add") == 0)
	{
		g_autoptr(LaunchMediaServer) server = NULL;
		g_autofree gchar *token = NULL;

		if (argc < 4)
		{
			g_printerr("librelaunch media server add: name a backend (jellyfin, plex) and a URL\n");
			return CLI_USAGE;
		}
		server = launch_media_manager_new_server(media, argv[3], name, argc > 4 ? argv[4] : NULL, &error);
		if (server == NULL)
			return cli_report(error);
		server->verify_tls = !insecure;
		if ((server->url == NULL || *server->url == '\0') && !how->pin && !how->token_stdin)
		{
			g_printerr("librelaunch media server add: give the server's URL (or, for Plex, --pin or --token-stdin)\n");
			return CLI_USAGE;
		}
		token = sign_in(media, server, how, &error);
		if (token == NULL || !launch_media_manager_add_server(media, server, token, &error))
			return cli_report(error);
		g_print("%s\t%s\t%s\t%s\n", server->id, server->backend, server->name, server->url);
		return no_sync ? CLI_OK : run_sync(cli, server->id, TRUE);
	}
	if (g_strcmp0(action, "login") == 0)
	{
		g_autoptr(LaunchMediaServer) server = NULL;
		g_autofree gchar *token = NULL;

		if (argc < 4 || (server = launch_media_manager_find_server(media, argv[3])) == NULL)
		{
			g_printerr("librelaunch media server login: name a server\n");
			return argc < 4 ? CLI_USAGE : CLI_NOT_FOUND;
		}
		token = sign_in(media, server, how, &error);
		if (token == NULL || !launch_media_manager_update_server(media, server, &error) ||
		    !launch_media_manager_set_token(media, server->id, token, &error))
			return cli_report(error);
		g_print("%s\tsigned in%s%s\n", server->name, server->user_name != NULL ? " as " : "",
		        server->user_name != NULL ? server->user_name : "");
		return CLI_OK;
	}
	if (g_strcmp0(action, "remove") == 0 || g_strcmp0(action, "enable") == 0 || g_strcmp0(action, "disable") == 0 ||
	    g_strcmp0(action, "test") == 0 || g_strcmp0(action, "edit") == 0)
	{
		g_autoptr(LaunchMediaServer) server = NULL;

		if (argc < 4)
		{
			g_printerr("librelaunch media server %s: name a server\n", action);
			return CLI_USAGE;
		}
		server = launch_media_manager_find_server(media, argv[3]);
		if (server == NULL)
		{
			g_printerr("librelaunch: no media server \"%s\"\n", argv[3]);
			return CLI_NOT_FOUND;
		}
		if (g_strcmp0(action, "test") == 0)
		{
			g_autofree gchar *info = launch_media_manager_test_server(media, server->id, NULL, &error);

			if (info == NULL)
				return cli_report(error);
			g_print("%s\n", info);
			return CLI_OK;
		}
		if (g_strcmp0(action, "remove") == 0)
		{
			guint removed = 0;

			if (!yes)
			{
				g_printerr("librelaunch media server remove: this removes %s and its items; add --yes\n", server->name);
				return CLI_USAGE;
			}
			if (!launch_media_manager_remove_server(media, server->id, &removed, &error))
				return cli_report(error);
			g_print("removed %s and %u item%s\n", server->name, removed, removed == 1 ? "" : "s");
			return CLI_OK;
		}
		if (g_strcmp0(action, "edit") == 0)
		{
			if (name != NULL)
			{
				g_free(server->name);
				server->name = g_strdup(name);
			}
			if (argc > 4)
			{
				g_free(server->url);
				server->url = g_strdup(argv[4]);
			}
			if (insecure)
				server->verify_tls = FALSE;
		}
		else
			server->enabled = g_strcmp0(action, "enable") == 0;
		if (!launch_media_manager_update_server(media, server, &error))
			return cli_report(error);
		return CLI_OK;
	}
	g_printerr("librelaunch media server: add, login, edit, enable, disable, test or remove\n");
	return CLI_USAGE;
}

typedef struct
{
	GMainLoop *loop;
	gint       status;
	gboolean   reported;
	guint      timeout;
} PlayWait;

static void
on_play_exited(
	LaunchSession *session,
	gpointer       user_data
){
	PlayWait *wait = user_data;

	wait->status = launch_session_get_exit_status(session);
	g_main_loop_quit(wait->loop);
}

static void
on_play_reported(
	LaunchMediaManager *media,
	gpointer            user_data
){
	PlayWait *wait = user_data;

	(void)media;
	wait->reported = TRUE;
	g_main_loop_quit(wait->loop);
}

static gboolean
on_report_timeout(
	gpointer user_data
){
	PlayWait *wait = user_data;

	wait->timeout = 0;
	g_main_loop_quit(wait->loop);
	return G_SOURCE_REMOVE;
}

static gint
play(
	CliContext  *cli,
	LaunchItem  *item,
	const gchar *entry_ref,
	gint64       start,
	gboolean     detach,
	gboolean     quiet
){
	g_autoptr(GError) error = NULL;
	g_autoptr(JsonObject) params = json_object_new();
	g_autoptr(JsonObject) forwarded = NULL;
	LaunchMediaManager *media = launch_app_get_media(cli->app);
	LaunchSession *session;
	PlayWait wait;
	gint status = -1;
	gulong handler;

	/* a running instance follows the player and reports for it */
	json_object_set_string_member(params, "item", launch_item_get_id(item));
	if (entry_ref != NULL)
		json_object_set_string_member(params, "entry", entry_ref);
	json_object_set_int_member(params, "start", start);
	if (launch_control_forward_session(NULL, "media.play", params, !detach, &forwarded, &status, &error))
	{
		if (!quiet)
			g_printerr("librelaunch: playing %s through the running instance\n", launch_item_get_title(item));
		return CLI_OK;
	}
	if (!g_error_matches(error, LAUNCH_ERROR, LAUNCH_ERROR_NO_INSTANCE))
		return cli_report(error);
	g_clear_error(&error);

	session = launch_media_manager_play(media, item, entry_ref, start, &error);
	if (session == NULL)
		return cli_report(error);
	if (!quiet)
		g_printerr("librelaunch: playing %s (pid %d)\n", launch_item_get_title(item), launch_session_get_pid(session));
	if (detach)
	{
		if (!quiet)
			g_printerr("librelaunch: detached: progress is not reported without a running instance\n");
		return CLI_OK;
	}
	/* stay until it ends, then until the last report was sent */
	wait.loop = g_main_loop_new(NULL, FALSE);
	wait.status = -1;
	wait.reported = FALSE;
	wait.timeout = 0;
	handler = g_signal_connect(media, "continue-changed", G_CALLBACK(on_play_reported), &wait);
	g_signal_connect(session, "exited", G_CALLBACK(on_play_exited), &wait);
	if (launch_session_get_state(session) == LAUNCH_SESSION_RUNNING)
		g_main_loop_run(wait.loop);
	wait.timeout = g_timeout_add_seconds(15, on_report_timeout, &wait);
	if (!wait.reported)
		g_main_loop_run(wait.loop);
	g_clear_handle_id(&wait.timeout, g_source_remove);
	g_signal_handler_disconnect(media, handler);
	g_main_loop_unref(wait.loop);
	return CLI_OK;
}

gint
cli_verb_media(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *format = NULL;
	g_autofree gchar *name = NULL;
	g_autofree gchar *episode = NULL;
	g_autofree gchar *season = NULL;
	LaunchMediaManager *media = launch_app_get_media(cli->app);
	SignIn how;
	gboolean insecure = FALSE;
	gboolean no_sync = FALSE;
	gboolean full = FALSE;
	gboolean refresh = FALSE;
	gboolean unwatched = FALSE;
	gboolean from_start = FALSE;
	gboolean detach = FALSE;
	gboolean quiet = FALSE;
	gboolean yes = FALSE;
	gdouble start_seconds = -1.0;
	const gchar *action;
	gboolean json;
	gint status = CLI_OK;
	GOptionEntry entries[] = {
		{ "format", 'f', 0, G_OPTION_ARG_STRING, &format, "table (default) or json", "FORMAT" },
		{ "name", 0, 0, G_OPTION_ARG_STRING, &name, "server add/edit: the display name", "NAME" },
		{ "user", 'u', 0, G_OPTION_ARG_STRING, &how.user, "sign-in: the user name", "USER" },
		{ "password-stdin", 0, 0, G_OPTION_ARG_NONE, &how.password_stdin, "sign-in: read the password from stdin", NULL },
		{ "token-stdin", 0, 0, G_OPTION_ARG_NONE, &how.token_stdin,
		  "sign-in: read a token or API key from stdin", NULL },
		{ "quick-connect", 0, 0, G_OPTION_ARG_NONE, &how.quick_connect, "sign-in: Jellyfin Quick Connect (a code)",
		  NULL },
		{ "pin", 0, 0, G_OPTION_ARG_NONE, &how.pin, "sign-in: plex.tv (open a link)", NULL },
		{ "server", 0, 0, G_OPTION_ARG_STRING, &how.choose, "sign-in: the account's server to add (Plex)", "NAME" },
		{ "insecure", 0, 0, G_OPTION_ARG_NONE, &insecure, "server add/edit: do not verify TLS (self-signed)", NULL },
		{ "no-sync", 0, 0, G_OPTION_ARG_NONE, &no_sync, "server add: do not sync right away", NULL },
		{ "yes", 'y', 0, G_OPTION_ARG_NONE, &yes, "server remove: do not ask", NULL },
		{ "full", 0, 0, G_OPTION_ARG_NONE, &full, "sync: everything, removing what servers no longer have", NULL },
		{ "refresh", 0, 0, G_OPTION_ARG_NONE, &refresh, "continue: ask the servers now", NULL },
		{ "season", 's', 0, G_OPTION_ARG_STRING, &season, "episodes: one season (number or id)", "N" },
		{ "episode", 'e', 0, G_OPTION_ARG_STRING, &episode, "play/watched: S01E02, a track number, or an id", "E" },
		{ "start", 0, 0, G_OPTION_ARG_DOUBLE, &start_seconds, "play: start at this second", "S" },
		{ "from-start", 0, 0, G_OPTION_ARG_NONE, &from_start, "play: ignore the resume point", NULL },
		{ "detach", 'd', 0, G_OPTION_ARG_NONE, &detach, "play: return at once", NULL },
		{ "quiet", 'q', 0, G_OPTION_ARG_NONE, &quiet, "play: no status messages", NULL },
		{ "unwatched", 0, 0, G_OPTION_ARG_NONE, &unwatched, "watched: mark unwatched instead", NULL },
		{ NULL }
	};

	memset(&how, 0, sizeof(how));
	if (!cli_parse(cli_find_verb("media"), entries,
	               "ACTION is one of:\n"
	               "  backends                    the kinds of server and how they sign in\n"
	               "  servers                     the servers added\n"
	               "  server add BACKEND [URL]    add a server (any number per backend)\n"
	               "  server login SERVER         sign in again (a new token)\n"
	               "  server edit SERVER [URL]    rename (--name), move, or --insecure\n"
	               "  server enable|disable SERVER\n"
	               "  server test SERVER          ask the server who it is\n"
	               "  server remove SERVER --yes  remove it, its items and its token\n"
	               "  sync [SERVER] [--full]      bring the library up to date\n"
	               "  libraries [SERVER]          each server's libraries (views, sections)\n"
	               "  library show|hide SERVER LIBRARY\n"
	               "                              put a library in All items, or keep it out\n"
	               "  continue                    what to resume, every server\n"
	               "  episodes ITEM [--season N]  a show's seasons and episodes, an album's tracks\n"
	               "  play ITEM [--episode E]     play (a show: its next episode)\n"
	               "  watched ITEM [--episode E] [--unwatched]\n\n"
	               "Secrets are read from stdin, never from arguments.\n\n"
	               "Examples:\n"
	               "  librelaunch media server add jellyfin https://jf.home:8920 --user zach --password-stdin\n"
	               "  librelaunch media server add jellyfin https://jf.parents.net --quick-connect --name Parents\n"
	               "  librelaunch media server add plex --pin --server 'Den'\n"
	               "  pass show plex | librelaunch media server add plex http://10.0.0.5:32400 --token-stdin\n"
	               "  librelaunch media sync --full\n"
	               "  librelaunch media libraries nas-main\n"
	               "  librelaunch media library hide nas-main Music\n"
	               "  librelaunch media continue\n"
	               "  librelaunch media episodes Firefly --season 1\n"
	               "  librelaunch media play Firefly --episode S01E02\n"
	               "  librelaunch media watched Firefly --episode S01E01",
	               &argc, &argv))
	{
		g_free(how.user);
		g_free(how.choose);
		return CLI_USAGE;
	}
	if (argc < 2)
	{
		g_printerr("librelaunch media: name an action (see --help)\n");
		g_free(how.user);
		g_free(how.choose);
		return CLI_USAGE;
	}
	action = argv[1];
	json = g_strcmp0(format, "json") == 0;

	if (g_strcmp0(action, "backends") == 0)
	{
		g_autoptr(GPtrArray) backends = launch_media_manager_list_backends(media);
		g_autoptr(GFlagsClass) flags = g_type_class_ref(LAUNCH_TYPE_MEDIA_CAPABILITIES);
		guint i;

		for (i = 0; i < backends->len; i++)
		{
			LaunchMediaBackend *b = g_ptr_array_index(backends, i);
			LaunchMediaCapabilities caps = launch_media_backend_get_capabilities(b);
			g_autoptr(GString) can = g_string_new(NULL);
			guint f;

			for (f = 0; f < flags->n_values; f++)
				if ((caps & flags->values[f].value) != 0)
					g_string_append_printf(can, "%s%s", can->len > 0 ? "," : "", flags->values[f].value_nick);
			g_print("%s\t%s\t%s\n", launch_media_backend_get_id(b), launch_media_backend_get_name(b), can->str);
		}
	}
	else if (g_strcmp0(action, "servers") == 0)
		status = list_servers(cli, json);
	else if (g_strcmp0(action, "server") == 0)
		status = server_action(cli, argc, argv, &how, name, insecure, no_sync, yes);
	else if (g_strcmp0(action, "sync") == 0)
		status = run_sync(cli, argc > 2 ? argv[2] : NULL, full);
	else if (g_strcmp0(action, "libraries") == 0)
		status = list_libraries(cli, argc > 2 ? argv[2] : NULL, json);
	else if (g_strcmp0(action, "library") == 0)
		status = library_action(cli, argc, argv);
	else if (g_strcmp0(action, "continue") == 0)
	{
		g_autoptr(GPtrArray) entries_found = launch_media_manager_list_continue(media, refresh, NULL, &error);

		if (entries_found == NULL)
			status = cli_report(error);
		else
			print_entries(media, entries_found, json);
	}
	else if (g_strcmp0(action, "episodes") == 0 || g_strcmp0(action, "play") == 0 || g_strcmp0(action, "watched") == 0)
	{
		g_autoptr(LaunchMediaEntry) chosen = NULL;
		LaunchItem *item;

		if (argc < 3)
		{
			g_printerr("librelaunch media %s: name an item\n", action);
			status = CLI_USAGE;
			goto out;
		}
		item = cli_lookup(cli, argv[2], &status);
		if (item == NULL)
			goto out;
		if (!launch_media_manager_owns_item(media, item))
		{
			g_printerr("librelaunch: %s is not on a media server\n", launch_item_get_title(item));
			status = CLI_USAGE;
			goto out;
		}
		if (episode != NULL && (chosen = launch_media_manager_find_entry(media, item, episode, NULL, &error)) == NULL)
		{
			status = cli_report(error);
			goto out;
		}
		if (g_strcmp0(action, "episodes") == 0)
		{
			g_autoptr(GPtrArray) children = launch_media_manager_list_children(media, item, NULL, NULL, &error);
			guint i;

			if (children == NULL)
			{
				status = cli_report(error);
				goto out;
			}
			/* a show: the episodes of each season (or one) */
			if (children->len > 0 &&
			    ((LaunchMediaEntry *)g_ptr_array_index(children, 0))->kind == LAUNCH_MEDIA_ENTRY_SEASON)
			{
				g_autoptr(GPtrArray) all = g_ptr_array_new_with_free_func((GDestroyNotify)launch_media_entry_free);

				for (i = 0; i < children->len; i++)
				{
					LaunchMediaEntry *s = g_ptr_array_index(children, i);
					g_autofree gchar *number = g_strdup_printf("%d", s->index);
					g_autoptr(GPtrArray) episodes = NULL;
					guint e;

					if (season != NULL && g_strcmp0(season, number) != 0 && g_strcmp0(season, s->ref) != 0)
						continue;
					episodes = launch_media_manager_list_children(media, item, s->ref, NULL, &error);
					if (episodes == NULL)
					{
						status = cli_report(error);
						goto out;
					}
					if (season == NULL && !json)
						g_ptr_array_add(all, launch_media_entry_copy(s));
					for (e = 0; e < episodes->len; e++)
						g_ptr_array_add(all, launch_media_entry_copy(g_ptr_array_index(episodes, e)));
				}
				print_entries(media, all, json);
			}
			else
				print_entries(media, children, json);
		}
		else if (g_strcmp0(action, "play") == 0)
		{
			gint64 start = from_start ? 0 : (start_seconds >= 0 ? (gint64)(start_seconds * 1000.0) : -1);

			status = play(cli, item, chosen != NULL ? chosen->ref : NULL, start, detach, quiet);
		}
		else
		{
			if (!launch_media_manager_set_played(media, item, chosen != NULL ? chosen->ref : NULL, !unwatched, NULL,
			                                     &error))
				status = cli_report(error);
			else
				g_print("%s\t%s\n", chosen != NULL ? chosen->title : launch_item_get_title(item),
				        unwatched ? "unwatched" : "watched");
		}
	}
	else
	{
		g_printerr("librelaunch media: unknown action \"%s\" (see --help)\n", action);
		status = CLI_USAGE;
	}
out:
	g_free(how.user);
	g_free(how.choose);
	return status;
}
