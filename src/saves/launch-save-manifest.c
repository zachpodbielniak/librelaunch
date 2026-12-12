/* launch-save-manifest.c - reading the Ludusavi manifest
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The manifest (github.com/mtkennerly/ludusavi-manifest) is one YAML
 * mapping of tens of thousands of games, about 18 MB:
 *
 *   "Game Name":
 *     files:
 *       "<winAppData>/Game/Saves":
 *         tags: [save]
 *         when: [{os: windows}]
 *     installDir: {"Game": {}}
 *     steam: {id: 123}
 *
 * It is read with libyaml's event API, one game at a time: each game's
 * value becomes a small tree, is matched against what is wanted (Steam id
 * first, then the normalised title), kept or dropped.  Nothing but the
 * matches stays in memory.
 */

#include <string.h>
#include <yaml.h>

#include "saves/launch-saves-private.h"

/* a parsed YAML node: a scalar, or a mapping/sequence of children */
typedef struct _Node Node;
struct _Node
{
	yaml_node_type_t  type;
	gchar            *value;      /* scalars */
	GPtrArray        *children;   /* mappings: key, value, key, value...; sequences: items */
};

static void
node_free(
	gpointer data
){
	Node *node = data;

	if (node == NULL)
		return;
	g_free(node->value);
	if (node->children != NULL)
		g_ptr_array_unref(node->children);
	g_free(node);
}

static Node *
node_new(
	yaml_node_type_t type
){
	Node *node = g_new0(Node, 1);

	node->type = type;
	if (type != YAML_SCALAR_NODE)
		node->children = g_ptr_array_new_with_free_func(node_free);
	return node;
}

/* the value of @key in a mapping node */
static Node *
node_get(
	Node        *map,
	const gchar *key
){
	guint i;

	if (map == NULL || map->type != YAML_MAPPING_NODE)
		return NULL;
	for (i = 0; i + 1 < map->children->len; i += 2)
	{
		Node *k = g_ptr_array_index(map->children, i);

		if (k->type == YAML_SCALAR_NODE && g_strcmp0(k->value, key) == 0)
			return g_ptr_array_index(map->children, i + 1);
	}
	return NULL;
}

/* the next event; FALSE (with @error) at a parse error */
static gboolean
next_event(
	yaml_parser_t  *parser,
	yaml_event_t   *event,
	const gchar    *path,
	GError        **error
){
	if (!yaml_parser_parse(parser, event))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "%s: line %lu: %s", path,
		            (unsigned long)parser->problem_mark.line + 1,
		            parser->problem != NULL ? parser->problem : "invalid YAML");
		return FALSE;
	}
	return TRUE;
}

/* the node starting at @event (which this consumes), recursively */
static Node *
read_node(
	yaml_parser_t  *parser,
	yaml_event_t   *event,
	const gchar    *path,
	GError        **error
){
	Node *node;

	switch (event->type)
	{
	case YAML_SCALAR_EVENT:
		node = node_new(YAML_SCALAR_NODE);
		node->value = g_strndup((const gchar *)event->data.scalar.value, event->data.scalar.length);
		yaml_event_delete(event);
		return node;
	case YAML_ALIAS_EVENT:
		/* the manifest uses no anchors; an alias reads as an empty scalar */
		yaml_event_delete(event);
		return node_new(YAML_SCALAR_NODE);
	case YAML_MAPPING_START_EVENT:
	case YAML_SEQUENCE_START_EVENT:
		{
			yaml_event_type_t end = event->type == YAML_MAPPING_START_EVENT ? YAML_MAPPING_END_EVENT
			                                                                 : YAML_SEQUENCE_END_EVENT;

			node = node_new(event->type == YAML_MAPPING_START_EVENT ? YAML_MAPPING_NODE : YAML_SEQUENCE_NODE);
			yaml_event_delete(event);
			for (;;)
			{
				yaml_event_t child;
				Node *value;

				if (!next_event(parser, &child, path, error))
				{
					node_free(node);
					return NULL;
				}
				if (child.type == end)
				{
					yaml_event_delete(&child);
					return node;
				}
				value = read_node(parser, &child, path, error);
				if (value == NULL)
				{
					node_free(node);
					return NULL;
				}
				g_ptr_array_add(node->children, value);
			}
		}
	default:
		yaml_event_delete(event);
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "%s: unexpected YAML structure", path);
		return NULL;
	}
}

void
launch_save_game_free(
	SaveGame *game
){
	if (game == NULL)
		return;
	g_free(game->name);
	if (game->rules != NULL)
		g_ptr_array_unref(game->rules);
	g_strfreev(game->install_dirs);
	g_free(game);
}

static void
rule_free(
	gpointer data
){
	SaveRule *rule = data;

	g_free(rule->pattern);
	g_free(rule);
}

/* the operating systems of a rule's "when" list; 0 when any one is unconditional */
static guint
rule_os(
	Node *when
){
	guint os = 0;
	guint i;

	if (when == NULL || when->type != YAML_SEQUENCE_NODE)
		return SAVE_OS_ANY;
	for (i = 0; i < when->children->len; i++)
	{
		Node *condition = g_ptr_array_index(when->children, i);
		Node *name = node_get(condition, "os");

		if (name == NULL || name->type != YAML_SCALAR_NODE)
			return SAVE_OS_ANY;    /* a condition on the store only: any OS */
		if (g_strcmp0(name->value, "linux") == 0)
			os |= SAVE_OS_LINUX;
		else if (g_strcmp0(name->value, "windows") == 0)
			os |= SAVE_OS_WINDOWS;
		else if (g_strcmp0(name->value, "mac") == 0)
			os |= SAVE_OS_MAC;
	}
	return os;
}

/* the game's value node into a SaveGame */
static SaveGame *
game_from_node(
	const gchar *name,
	Node        *value
){
	SaveGame *game = g_new0(SaveGame, 1);
	Node *files = node_get(value, "files");
	Node *install = node_get(value, "installDir");
	Node *steam = node_get(node_get(value, "steam"), "id");
	GPtrArray *dirs = g_ptr_array_new();
	guint i;

	game->name = g_strdup(name);
	game->steam_id = steam != NULL && steam->type == YAML_SCALAR_NODE ? g_ascii_strtoll(steam->value, NULL, 10) : 0;
	game->rules = g_ptr_array_new_with_free_func(rule_free);
	for (i = 0; files != NULL && files->type == YAML_MAPPING_NODE && i + 1 < files->children->len; i += 2)
	{
		Node *pattern = g_ptr_array_index(files->children, i);
		Node *entry = g_ptr_array_index(files->children, i + 1);
		Node *tags = node_get(entry, "tags");
		SaveRule *rule = g_new0(SaveRule, 1);
		guint j;

		rule->pattern = g_strdup(pattern->value);
		for (j = 0; tags != NULL && tags->type == YAML_SEQUENCE_NODE && j < tags->children->len; j++)
		{
			Node *tag = g_ptr_array_index(tags->children, j);

			rule->save |= g_strcmp0(tag->value, "save") == 0;
			rule->config |= g_strcmp0(tag->value, "config") == 0;
		}
		/* untagged paths count as saves, as in Ludusavi */
		if (tags == NULL)
			rule->save = TRUE;
		rule->os = rule_os(node_get(entry, "when"));
		g_ptr_array_add(game->rules, rule);
	}
	for (i = 0; install != NULL && install->type == YAML_MAPPING_NODE && i + 1 < install->children->len; i += 2)
		g_ptr_array_add(dirs, g_strdup(((Node *)g_ptr_array_index(install->children, i))->value));
	g_ptr_array_add(dirs, NULL);
	game->install_dirs = (gchar **)g_ptr_array_free(dirs, FALSE);
	return game;
}

GPtrArray *
launch_save_manifest_find(
	const gchar  *path,
	GPtrArray    *wanted,
	GError      **error
){
	g_autoptr(GHashTable) by_title = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	g_autoptr(GHashTable) by_steam = g_hash_table_new(g_int64_hash, g_int64_equal);
	GPtrArray *found;
	yaml_parser_t parser;
	yaml_event_t event;
	FILE *file;
	gboolean ok = FALSE;
	gboolean done = FALSE;
	guint i;

	/* what is wanted, by normalised title and by Steam id (index + 1) */
	found = g_ptr_array_new_full(wanted->len, (GDestroyNotify)launch_save_game_free);
	g_ptr_array_set_size(found, (gint)wanted->len);
	for (i = 0; i < wanted->len; i++)
	{
		SaveWanted *w = g_ptr_array_index(wanted, i);

		if (w->title != NULL)
			g_hash_table_insert(by_title, launch_library_normalize_title(w->title), GUINT_TO_POINTER(i + 1));
		if (w->steam_id > 0)
			g_hash_table_insert(by_steam, &w->steam_id, GUINT_TO_POINTER(i + 1));
	}

	file = fopen(path, "rb");
	if (file == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "cannot read the save manifest %s", path);
		g_ptr_array_unref(found);
		return NULL;
	}
	yaml_parser_initialize(&parser);
	yaml_parser_set_input_file(&parser, file);

	/* stream start, document start, the top mapping */
	while (!done && next_event(&parser, &event, path, error))
	{
		yaml_event_type_t type = event.type;

		yaml_event_delete(&event);
		if (type == YAML_MAPPING_START_EVENT)
			done = TRUE;
		else if (type == YAML_STREAM_END_EVENT)
			break;
	}
	if (!done)
	{
		if (error != NULL && *error == NULL)
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "%s: not a manifest", path);
		goto out;
	}

	/* each game: a scalar key, then its value */
	for (;;)
	{
		g_autofree gchar *name = NULL;
		g_autofree gchar *normal = NULL;
		Node *value;
		Node *steam;
		guint index;

		if (!next_event(&parser, &event, path, error))
			goto out;
		if (event.type == YAML_MAPPING_END_EVENT)
		{
			yaml_event_delete(&event);
			break;
		}
		if (event.type != YAML_SCALAR_EVENT)
		{
			yaml_event_delete(&event);
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "%s: a game name was expected", path);
			goto out;
		}
		name = g_strndup((const gchar *)event.data.scalar.value, event.data.scalar.length);
		yaml_event_delete(&event);
		if (!next_event(&parser, &event, path, error))
			goto out;
		value = read_node(&parser, &event, path, error);
		if (value == NULL)
			goto out;

		/* the Steam id decides first, then the title */
		index = 0;
		steam = node_get(node_get(value, "steam"), "id");
		if (steam != NULL && steam->type == YAML_SCALAR_NODE)
		{
			gint64 id = g_ascii_strtoll(steam->value, NULL, 10);

			index = GPOINTER_TO_UINT(g_hash_table_lookup(by_steam, &id));
		}
		if (index == 0)
		{
			normal = launch_library_normalize_title(name);
			index = GPOINTER_TO_UINT(g_hash_table_lookup(by_title, normal));
			/* a title match never replaces a Steam id match */
			if (index != 0 && g_ptr_array_index(found, index - 1) != NULL)
				index = 0;
		}
		if (index != 0)
		{
			SaveGame *game = game_from_node(name, value);
			SaveGame *old = g_ptr_array_index(found, index - 1);

			launch_save_game_free(old);
			found->pdata[index - 1] = game;
		}
		node_free(value);
	}
	ok = TRUE;

out:
	yaml_parser_delete(&parser);
	fclose(file);
	if (!ok)
	{
		g_ptr_array_unref(found);
		return NULL;
	}
	return found;
}
