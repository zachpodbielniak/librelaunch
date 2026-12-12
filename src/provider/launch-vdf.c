/* launch-vdf.c - Valve's text KeyValues (.vdf, .acf)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The format Steam keeps its libraries and app manifests in:
 *
 *   "AppState" { "appid" "620" "name" "Portal 2" "UserConfig" { ... } }
 *
 * Keys and values are quoted strings (backslash escapes) or bare words;
 * a key followed by braces opens a nested block; // starts a comment.
 * The result is a GVariant a{sv} whose values are strings or nested
 * a{sv}; a repeated key keeps its last value.
 */

#include <string.h>

#include "librelaunch.h"

typedef struct
{
	const gchar *p;
	const gchar *end;
	gint         line;
} Lexer;

/* skips whitespace and // comments */
static void
skip_space(
	Lexer *lx
){
	while (lx->p < lx->end)
	{
		if (*lx->p == '\n')
		{
			lx->line++;
			lx->p++;
		}
		else if (g_ascii_isspace(*lx->p))
			lx->p++;
		else if (*lx->p == '/' && lx->p + 1 < lx->end && lx->p[1] == '/')
		{
			while (lx->p < lx->end && *lx->p != '\n')
				lx->p++;
		}
		else
			break;
	}
}

/* a quoted or bare token; NULL at a brace or the end */
static gchar *
read_token(
	Lexer   *lx,
	GError **error
){
	GString *out;

	skip_space(lx);
	if (lx->p >= lx->end || *lx->p == '{' || *lx->p == '}')
		return NULL;
	out = g_string_new(NULL);
	if (*lx->p == '"')
	{
		lx->p++;
		while (lx->p < lx->end && *lx->p != '"')
		{
			if (*lx->p == '\\' && lx->p + 1 < lx->end)
			{
				lx->p++;
				switch (*lx->p)
				{
				case 'n': g_string_append_c(out, '\n'); break;
				case 't': g_string_append_c(out, '\t'); break;
				default:  g_string_append_c(out, *lx->p); break;
				}
			}
			else
			{
				if (*lx->p == '\n')
					lx->line++;
				g_string_append_c(out, *lx->p);
			}
			lx->p++;
		}
		if (lx->p >= lx->end)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "line %d: unterminated string", lx->line);
			g_string_free(out, TRUE);
			return NULL;
		}
		lx->p++;
	}
	else
	{
		while (lx->p < lx->end && !g_ascii_isspace(*lx->p) && *lx->p != '{' && *lx->p != '}' && *lx->p != '"')
			g_string_append_c(out, *lx->p++);
	}
	return g_string_free(out, FALSE);
}

/* the pairs up to a closing brace (or the end at depth 0) */
static GVariant *
read_block(
	Lexer    *lx,
	guint     depth,
	GError  **error
){
	g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
	                                                   (GDestroyNotify)g_variant_unref);
	g_autoptr(GPtrArray) order = g_ptr_array_new_with_free_func(g_free);
	GVariantBuilder builder;
	guint i;

	if (depth > 64)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "line %d: blocks nest too deep", lx->line);
		return NULL;
	}
	for (;;)
	{
		g_autofree gchar *key = NULL;
		GVariant *value;

		skip_space(lx);
		if (lx->p >= lx->end)
		{
			if (depth > 0)
			{
				g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "line %d: missing '}'", lx->line);
				return NULL;
			}
			break;
		}
		if (*lx->p == '}')
		{
			if (depth == 0)
			{
				g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "line %d: unexpected '}'", lx->line);
				return NULL;
			}
			lx->p++;
			break;
		}
		key = read_token(lx, error);
		if (key == NULL)
		{
			if (error != NULL && *error == NULL)
				g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "line %d: expected a key", lx->line);
			return NULL;
		}
		skip_space(lx);
		if (lx->p < lx->end && *lx->p == '{')
		{
			lx->p++;
			value = read_block(lx, depth + 1, error);
			if (value == NULL)
				return NULL;
		}
		else
		{
			g_autofree gchar *text = read_token(lx, error);

			if (text == NULL)
			{
				if (error != NULL && *error == NULL)
					g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "line %d: \"%s\" has no value",
					            lx->line, key);
				return NULL;
			}
			value = g_variant_new_string(text);
		}
		if (!g_hash_table_contains(seen, key))
			g_ptr_array_add(order, g_strdup(key));
		g_hash_table_replace(seen, g_strdup(key), g_variant_ref_sink(value));
	}
	g_variant_builder_init(&builder, G_VARIANT_TYPE_VARDICT);
	for (i = 0; i < order->len; i++)
	{
		const gchar *key = g_ptr_array_index(order, i);

		g_variant_builder_add(&builder, "{sv}", key, g_hash_table_lookup(seen, key));
	}
	return g_variant_builder_end(&builder);
}

/**
 * launch_vdf_parse:
 * @text: KeyValues text
 * @error: return location for a #GError
 *
 * Returns: (transfer full) (nullable): an a{sv} of strings and nested
 *   a{sv}, or %NULL (%LAUNCH_ERROR_INVALID with the line)
 */
GVariant *
launch_vdf_parse(
	const gchar  *text,
	GError      **error
){
	Lexer lx;
	GVariant *root;

	g_return_val_if_fail(text != NULL, NULL);
	lx.p = text;
	lx.end = text + strlen(text);
	lx.line = 1;
	root = read_block(&lx, 0, error);
	return root != NULL ? g_variant_ref_sink(root) : NULL;
}

/**
 * launch_vdf_parse_file:
 * @path: a .vdf or .acf file
 * @error: return location for a #GError
 *
 * Returns: (transfer full) (nullable): see launch_vdf_parse()
 */
GVariant *
launch_vdf_parse_file(
	const gchar  *path,
	GError      **error
){
	g_autofree gchar *text = NULL;
	g_autoptr(GError) local = NULL;
	GVariant *root;

	if (!g_file_get_contents(path, &text, NULL, &local))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "%s", local->message);
		return NULL;
	}
	root = launch_vdf_parse(text, &local);
	if (root == NULL)
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "%s: %s", path, local->message);
	return root;
}

/* the value at a "/"-separated path, case-insensitive keys as Steam treats them */
static GVariant *
lookup(
	GVariant    *dict,
	const gchar *path
){
	g_auto(GStrv) parts = g_strsplit(path, "/", -1);
	g_autoptr(GVariant) current = g_variant_ref(dict);
	guint i;

	for (i = 0; parts[i] != NULL; i++)
	{
		GVariantIter iter;
		const gchar *key;
		GVariant *value;
		GVariant *found = NULL;

		if (!g_variant_is_of_type(current, G_VARIANT_TYPE_VARDICT))
			return NULL;
		g_variant_iter_init(&iter, current);
		while (g_variant_iter_next(&iter, "{&sv}", &key, &value))
		{
			if (g_ascii_strcasecmp(key, parts[i]) == 0)
			{
				g_clear_pointer(&found, g_variant_unref);
				found = value;
			}
			else
				g_variant_unref(value);
		}
		if (found == NULL)
			return NULL;
		g_variant_unref(current);
		current = found;
	}
	return g_steal_pointer(&current);
}

/**
 * launch_vdf_lookup_string:
 * @dict: a parsed document or block
 * @path: keys separated by "/" ("AppState/name"), matched case-insensitively
 *
 * Returns: (nullable): the string, owned by @dict
 */
const gchar *
launch_vdf_lookup_string(
	GVariant    *dict,
	const gchar *path
){
	g_autoptr(GVariant) value = NULL;

	g_return_val_if_fail(dict != NULL && path != NULL, NULL);
	value = lookup(dict, path);
	if (value == NULL || !g_variant_is_of_type(value, G_VARIANT_TYPE_STRING))
		return NULL;
	/* the string lives as long as @dict, which holds the value too */
	return g_variant_get_string(value, NULL);
}

/**
 * launch_vdf_lookup_dict:
 * @dict: a parsed document or block
 * @path: keys separated by "/"
 *
 * Returns: (transfer full) (nullable): the nested block
 */
GVariant *
launch_vdf_lookup_dict(
	GVariant    *dict,
	const gchar *path
){
	GVariant *value;

	g_return_val_if_fail(dict != NULL && path != NULL, NULL);
	value = lookup(dict, path);
	if (value != NULL && !g_variant_is_of_type(value, G_VARIANT_TYPE_VARDICT))
		g_clear_pointer(&value, g_variant_unref);
	return value;
}
