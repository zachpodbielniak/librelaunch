/* launch-ctl-mcp.c - librelaunchctl mcp: the library for AI agents
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * An mcp-glib server on stdio.  Every tool forwards its arguments as the
 * params of one control method on the running instance, so MCP can do
 * exactly what librelaunchctl can, under the same validation.  stdout
 * carries only MCP; diagnostics go to stderr.
 */

#include <mcp.h>

#include "launch-ctl.h"

typedef struct
{
	const gchar *name;
	const gchar *method;
	const gchar *description;
	const gchar *schema;    /* JSON Schema of the arguments */
} CtlTool;

#define ITEM_PROP "\"item\":{\"type\":\"string\",\"description\":\"Item id, 8+ character id prefix, or title\"}"

static const CtlTool tools[] = {
	{ "list_items", "items.list",
	  "List library items, optionally filtered.",
	  "{\"type\":\"object\",\"properties\":{"
	  "\"kind\":{\"type\":\"string\",\"enum\":[\"app\",\"game\",\"rom\",\"tool\",\"link\",\"movie\",\"show\",\"album\"]},"
	  "\"provider\":{\"type\":\"string\"},\"tag\":{\"type\":\"string\"},"
	  "\"favorites\":{\"type\":\"boolean\"},\"hidden\":{\"type\":\"boolean\"},"
	  "\"limit\":{\"type\":\"integer\"}}}" },
	{ "search_items", "items.search",
	  "Full-text search over titles, descriptions, tags and notes.",
	  "{\"type\":\"object\",\"properties\":{\"text\":{\"type\":\"string\"}},\"required\":[\"text\"]}" },
	{ "get_item", "items.get",
	  "One item with its launch profiles, notes, links, metadata and recent sessions.",
	  "{\"type\":\"object\",\"properties\":{" ITEM_PROP "},\"required\":[\"item\"]}" },
	{ "update_item", "items.update",
	  "Edit an item's title, description, favorite, hidden, rating (0-5) or status (backlog, playing, completed, abandoned).",
	  "{\"type\":\"object\",\"properties\":{" ITEM_PROP ",\"title\":{\"type\":\"string\"},"
	  "\"description\":{\"type\":\"string\"},\"favorite\":{\"type\":\"boolean\"},\"hidden\":{\"type\":\"boolean\"},"
	  "\"rating\":{\"type\":\"integer\"},\"status\":{\"type\":\"string\"}},\"required\":[\"item\"]}" },
	{ "launch_item", "launch",
	  "Launch an item, optionally with a named profile. Returns the session.",
	  "{\"type\":\"object\",\"properties\":{" ITEM_PROP ",\"profile\":{\"type\":\"string\"}},\"required\":[\"item\"]}" },
	{ "stop_session", "sessions.stop",
	  "Stop the running session of an item.",
	  "{\"type\":\"object\",\"properties\":{" ITEM_PROP ",\"force\":{\"type\":\"boolean\"}},\"required\":[\"item\"]}" },
	{ "list_sessions", "sessions.list",
	  "Running sessions, or stored history with history=true.",
	  "{\"type\":\"object\",\"properties\":{\"history\":{\"type\":\"boolean\"}," ITEM_PROP ",\"limit\":{\"type\":\"integer\"}}}" },
	{ "tag_item", "tags.add", "Add a tag to an item.",
	  "{\"type\":\"object\",\"properties\":{" ITEM_PROP ",\"tag\":{\"type\":\"string\"}},\"required\":[\"item\",\"tag\"]}" },
	{ "untag_item", "tags.remove", "Remove a tag from an item.",
	  "{\"type\":\"object\",\"properties\":{" ITEM_PROP ",\"tag\":{\"type\":\"string\"}},\"required\":[\"item\",\"tag\"]}" },
	{ "add_note", "notes.add", "Add a note to an item.",
	  "{\"type\":\"object\",\"properties\":{" ITEM_PROP ",\"text\":{\"type\":\"string\"}},\"required\":[\"item\",\"text\"]}" },
	{ "add_link", "links.add", "Add a related link to an item.",
	  "{\"type\":\"object\",\"properties\":{" ITEM_PROP ",\"url\":{\"type\":\"string\"},\"label\":{\"type\":\"string\"},"
	  "\"kind\":{\"type\":\"string\"}},\"required\":[\"item\",\"url\"]}" },
	{ "query_library", "query",
	  "Run an LQL query over the library, e.g. items | filter \"rpg\" in tags | sort playtime DESC | limit 5. "
	  "Sources: items, sessions, tags, collections, backups, media_servers, media_libraries.",
	  "{\"type\":\"object\",\"properties\":{\"query\":{\"type\":\"string\"}},\"required\":[\"query\"]}" },
	{ "library_health", "library.health",
	  "What is wrong in the library: items that cannot launch now (and why), games and ROMs without cover art, "
	  "items with the same title as another. Hidden and media-server items are not checked.",
	  "{\"type\":\"object\",\"properties\":{}}" },
	{ "artwork_choices", "artwork.choices",
	  "The images the metadata sources offer for an item (SteamGridDB for any game with a key, Steam's library art "
	  "for Steam games): url, thumbnail, size, author. kind: cover (default), hero, logo, icon; search: another title.",
	  "{\"type\":\"object\",\"properties\":{" ITEM_PROP ",\"kind\":{\"type\":\"string\"},\"search\":"
	  "{\"type\":\"string\"}},\"required\":[\"item\"]}" },
	{ "set_artwork", "artwork.set",
	  "Make an image an item's own cover (or hero, logo, icon): a url from artwork_choices (downloaded) or a local file.",
	  "{\"type\":\"object\",\"properties\":{" ITEM_PROP ",\"kind\":{\"type\":\"string\"},\"url\":"
	  "{\"type\":\"string\"},\"file\":{\"type\":\"string\"}},\"required\":[\"item\"]}" },
	{ "playtime_stats", "library.stats",
	  "Playtime over the last weeks (default 12): total hours, sessions, days played, the most played items and "
	  "hours per week. format=org returns an org-mode section ready for notes.",
	  "{\"type\":\"object\",\"properties\":{\"weeks\":{\"type\":\"integer\"},\"top\":{\"type\":\"integer\"},"
	  "\"format\":{\"type\":\"string\",\"enum\":[\"json\",\"org\"]}}}" },
	{ "pick_random", "items.random",
	  "Pick one item to play at random: the backlog, then what was never launched, first (any=true: from everything).",
	  "{\"type\":\"object\",\"properties\":{\"kind\":{\"type\":\"string\"},\"tag\":{\"type\":\"string\"},"
	  "\"any\":{\"type\":\"boolean\"}}}" },
	{ "scan_library", "scan", "Scan providers for new or changed items.",
	  "{\"type\":\"object\",\"properties\":{\"provider\":{\"type\":\"string\"}}}" },
	{ "list_collections", "collections.list", "Collections and smart collections.",
	  "{\"type\":\"object\",\"properties\":{}}" },
	{ "collection_items", "collections.items", "The items of a collection.",
	  "{\"type\":\"object\",\"properties\":{\"collection\":{\"type\":\"string\"}},\"required\":[\"collection\"]}" },
	{ "profile_command", "profiles.command", "The exact command a launch would run, without running it.",
	  "{\"type\":\"object\",\"properties\":{" ITEM_PROP ",\"profile\":{\"type\":\"string\"}},\"required\":[\"item\"]}" },
	{ "fetch_metadata", "metadata.fetch",
	  "Fetch a description, facts, artwork and links for an item from the metadata sources and store them.",
	  "{\"type\":\"object\",\"properties\":{" ITEM_PROP ",\"force\":{\"type\":\"boolean\"}},\"required\":[\"item\"]}" },
	{ "get_config", "config.get", "Read an option, or every option when no key is given.",
	  "{\"type\":\"object\",\"properties\":{\"key\":{\"type\":\"string\"}}}" },
	{ "locate_saves", "saves.locate", "Where an item's save games are on disk now.",
	  "{\"type\":\"object\",\"properties\":{" ITEM_PROP "},\"required\":[\"item\"]}" },
	{ "list_save_backups", "saves.list", "Save-game backups, newest first, of one item or all.",
	  "{\"type\":\"object\",\"properties\":{" ITEM_PROP "}}" },
	{ "backup_saves", "saves.backup",
	  "Back up the save games of several items (each its own archive), or all items with all=true; "
	  "changed=true skips unchanged saves.",
	  "{\"type\":\"object\",\"properties\":{\"items\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},"
	  "\"description\":\"item ids or titles\"},\"all\":{\"type\":\"boolean\"},\"changed\":{\"type\":\"boolean\"}}}" },
	{ "restore_saves", "saves.restore",
	  "Restore items' newest save backup (or a given backup id for one item); the current saves are backed up first.",
	  "{\"type\":\"object\",\"properties\":{\"items\":{\"type\":\"array\",\"items\":{\"type\":\"string\"}},"
	  "\"backup\":{\"type\":\"integer\"}},\"required\":[\"items\"]}" },
	{ "list_media_servers", "media.servers",
	  "The media servers added (Jellyfin, Plex; any number of each), with when each was last synced. Never tokens.",
	  "{\"type\":\"object\",\"properties\":{\"backend\":{\"type\":\"string\"}}}" },
	{ "list_media_libraries", "media.libraries",
	  "Each media server's libraries (Jellyfin views, Plex sections: Movies, Shows, Music...) with item counts and "
	  "whether each shows in All items.",
	  "{\"type\":\"object\",\"properties\":{\"server\":{\"type\":\"string\"}}}" },
	{ "set_media_library", "media.library_update",
	  "Put a media server's library in the All items view (in_all_items=true) or keep it out (false); its own view "
	  "still lists it. server and library by name or id.",
	  "{\"type\":\"object\",\"properties\":{\"server\":{\"type\":\"string\"},\"library\":{\"type\":\"string\"},"
	  "\"in_all_items\":{\"type\":\"boolean\"}},\"required\":[\"server\",\"library\",\"in_all_items\"]}" },
	{ "sync_media", "media.sync",
	  "Sync media servers into the library (one by name or id, or all); full=true also removes what a server no "
	  "longer has.",
	  "{\"type\":\"object\",\"properties\":{\"server\":{\"type\":\"string\"},\"full\":{\"type\":\"boolean\"}}}" },
	{ "media_continue", "media.continue",
	  "What to resume and the next episodes, across every media server, newest first.",
	  "{\"type\":\"object\",\"properties\":{\"refresh\":{\"type\":\"boolean\"}}}" },
	{ "media_episodes", "media.children",
	  "A show's seasons, a season's episodes (ref = the season's ref), or an album's tracks.",
	  "{\"type\":\"object\",\"properties\":{" ITEM_PROP ",\"ref\":{\"type\":\"string\"}},\"required\":[\"item\"]}" },
	{ "play_media", "media.play",
	  "Play a movie, show (its next episode) or album with mpv; entry plays one episode or track by its ref; start "
	  "is in milliseconds (-1 resumes).",
	  "{\"type\":\"object\",\"properties\":{" ITEM_PROP ",\"entry\":{\"type\":\"string\"},"
	  "\"start\":{\"type\":\"integer\"}},\"required\":[\"item\"]}" },
	{ "mark_watched", "media.set_played",
	  "Mark a media item, or one episode or track (entry = its ref), watched or (played=false) unwatched.",
	  "{\"type\":\"object\",\"properties\":{" ITEM_PROP ",\"entry\":{\"type\":\"string\"},"
	  "\"played\":{\"type\":\"boolean\"}},\"required\":[\"item\"]}" },
};

typedef struct
{
	gchar     *path;
	CtlClient *client;
} McpState;

static McpToolResult *
error_result(
	const gchar *message
){
	McpToolResult *result = mcp_tool_result_new(TRUE);

	mcp_tool_result_add_text(result, message);
	return result;
}

/* forwards one tool call; reconnects once when the instance restarted */
static McpToolResult *
tool_handler(
	McpServer   *server,
	const gchar *name,
	JsonObject  *arguments,
	gpointer     user_data
){
	McpState *state = user_data;
	const CtlTool *tool;
	g_autoptr(GError) error = NULL;
	g_autoptr(JsonNode) result = NULL;
	g_autofree gchar *text = NULL;
	McpToolResult *out;
	guint i;
	gint attempt;

	(void)server;
	tool = NULL;
	for (i = 0; i < G_N_ELEMENTS(tools) && tool == NULL; i++)
	{
		if (g_strcmp0(tools[i].name, name) == 0)
			tool = &tools[i];
	}
	if (tool == NULL)
		return error_result("unknown tool");
	for (attempt = 0; attempt < 2 && result == NULL; attempt++)
	{
		g_clear_error(&error);
		if (state->client == NULL)
			state->client = ctl_client_connect(state->path, &error);
		if (state->client == NULL)
			break;
		result = ctl_client_call(state->client, tool->method, arguments, &error);
		/* only a broken connection is worth a second try */
		if (result == NULL && error->code == CTL_EXIT_ERROR &&
		    g_str_has_prefix(error->message, "the instance closed"))
			g_clear_pointer(&state->client, ctl_client_free);
		else
			break;
	}
	if (result == NULL)
		return error_result(error != NULL ? error->message : "the call failed");
	text = json_to_string(result, TRUE);
	out = mcp_tool_result_new(FALSE);
	mcp_tool_result_add_text(out, text);
	return out;
}

static void
on_disconnected(
	McpServer *server,
	gpointer   user_data
){
	(void)server;
	/* replies are written asynchronously: let the last ones reach the
	 * client before exiting (it may close stdin right after sending) */
	g_timeout_add_once(300, (GSourceOnceFunc)g_main_loop_quit, user_data);
}

gint
ctl_mcp_run(
	const gchar *socket_path
){
	g_autoptr(McpServer) server = NULL;
	g_autoptr(McpStdioTransport) transport = NULL;
	g_autoptr(GMainLoop) loop = NULL;
	McpState state;
	guint i;

	state.path = g_strdup(socket_path);
	state.client = NULL;
	loop = g_main_loop_new(NULL, FALSE);
	server = mcp_server_new("librelaunch", LAUNCH_CTL_VERSION);
	mcp_server_set_instructions(server,
	                            "Tools for the user's librelaunch app and game library: find items, launch them, "
	                            "stop them, see sessions, organize with tags, notes and links, and query with LQL. "
	                            "Items are named by id, id prefix or title.");
	for (i = 0; i < G_N_ELEMENTS(tools); i++)
	{
		g_autoptr(McpTool) tool = mcp_tool_new(tools[i].name, tools[i].description);
		g_autoptr(JsonParser) parser = json_parser_new();
		g_autoptr(GError) error = NULL;

		if (!json_parser_load_from_data(parser, tools[i].schema, -1, &error))
		{
			g_printerr("librelaunchctl mcp: bad schema for %s: %s\n", tools[i].name, error->message);
			return CTL_EXIT_ERROR;
		}
		mcp_tool_set_input_schema(tool, json_parser_get_root(parser));
		mcp_server_add_tool(server, tool, tool_handler, &state, NULL);
	}
	g_signal_connect(server, "client-disconnected", G_CALLBACK(on_disconnected), loop);
	transport = mcp_stdio_transport_new();
	mcp_server_set_transport(server, MCP_TRANSPORT(transport));
	mcp_server_start_async(server, NULL, NULL, NULL);
	g_main_loop_run(loop);
	g_clear_pointer(&state.client, ctl_client_free);
	g_free(state.path);
	return CTL_EXIT_OK;
}
