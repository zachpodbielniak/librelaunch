/* launch-secrets.c - API keys for metadata sources, never in the config
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A secret NAME (steamgriddb, igdb_client_id, ...) is looked up in order:
 *
 *   1. $LAUNCH_SECRET_NAME (upper case), for containers and CI;
 *   2. the desktop keyring through libsecret (when built with it and a
 *      session bus exists, so headless runs never block on D-Bus);
 *   3. $XDG_CONFIG_HOME/librelaunch/secrets.yaml, `NAME: value` lines,
 *      ignored unless only you can read it (mode 0600).
 *
 * Values are never logged, printed or sent anywhere but their source.
 */

#include <errno.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "librelaunch.h"

#ifdef LAUNCH_HAVE_SECRET
#include <libsecret/secret.h>

static const SecretSchema *
secret_schema(
	void
){
	static const SecretSchema schema = {
		"org.librelaunch.Secret", SECRET_SCHEMA_NONE,
		{
			{ "name", SECRET_SCHEMA_ATTRIBUTE_STRING },
			{ NULL, 0 },
		},
		0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
	};

	return &schema;
}
#endif

/* whether a keyring can be asked without hanging */
static gboolean
keyring_reachable(
	void
){
#ifdef LAUNCH_HAVE_SECRET
	g_autofree gchar *bus = g_build_filename(g_get_user_runtime_dir(), "bus", NULL);

	return g_getenv("DBUS_SESSION_BUS_ADDRESS") != NULL || g_file_test(bus, G_FILE_TEST_EXISTS);
#else
	return FALSE;
#endif
}

/* lower-case letters, digits and _ only: it ends up in an env var name */
static gboolean
valid_name(
	const gchar *name
){
	const gchar *p;

	if (name == NULL || *name == '\0')
		return FALSE;
	for (p = name; *p != '\0'; p++)
	{
		if (!g_ascii_islower(*p) && !g_ascii_isdigit(*p) && *p != '_' && *p != '-')
			return FALSE;
	}
	return TRUE;
}

/**
 * launch_secret_get_file:
 *
 * Returns: (transfer full): the secrets file,
 *   $XDG_CONFIG_HOME/librelaunch/secrets.yaml
 */
gchar *
launch_secret_get_file(
	void
){
	return g_build_filename(g_get_user_config_dir(), "librelaunch", "secrets.yaml", NULL);
}

/* the file's `name: value` lines; NULL when absent or unsafe */
static GHashTable *
read_file(
	gboolean warn
){
	g_autofree gchar *path = launch_secret_get_file();
	g_autofree gchar *text = NULL;
	g_auto(GStrv) lines = NULL;
	GHashTable *table;
	struct stat st;
	guint i;

	if (stat(path, &st) != 0)
		return NULL;
	if ((st.st_mode & 0077) != 0 || st.st_uid != getuid())
	{
		if (warn)
			g_warning("ignoring %s: others can read it (chmod 600 %s)", path, path);
		return NULL;
	}
	if (!g_file_get_contents(path, &text, NULL, NULL))
		return NULL;
	table = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	lines = g_strsplit(text, "\n", -1);
	for (i = 0; lines[i] != NULL; i++)
	{
		gchar *line = g_strstrip(lines[i]);
		gchar *colon;
		gchar *value;
		gsize len;

		if (*line == '\0' || *line == '#')
			continue;
		colon = strchr(line, ':');
		if (colon == NULL)
			continue;
		*colon = '\0';
		value = g_strstrip(colon + 1);
		len = strlen(value);
		/* a quoted value: 'x' or "x" */
		if (len >= 2 && (value[0] == '"' || value[0] == '\'') && value[len - 1] == value[0])
		{
			value[len - 1] = '\0';
			value++;
		}
		g_hash_table_replace(table, g_strdup(g_strstrip(line)), g_strdup(value));
	}
	return table;
}

/* writes @table back with mode 0600 */
static gboolean
write_file(
	GHashTable  *table,
	GError     **error
){
	g_autofree gchar *path = launch_secret_get_file();
	g_autofree gchar *dir = g_path_get_dirname(path);
	g_autoptr(GString) text = g_string_new("# librelaunch secrets: API keys for metadata sources (mode 0600)\n");
	g_autoptr(GPtrArray) keys = g_ptr_array_new();
	GHashTableIter iter;
	gpointer key;
	guint i;

	if (g_mkdir_with_parents(dir, 0700) != 0)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot create %s: %s", dir, g_strerror(errno));
		return FALSE;
	}
	g_hash_table_iter_init(&iter, table);
	while (g_hash_table_iter_next(&iter, &key, NULL))
		g_ptr_array_add(keys, key);
	g_ptr_array_sort_values(keys, (GCompareFunc)g_strcmp0);
	for (i = 0; i < keys->len; i++)
	{
		const gchar *name = g_ptr_array_index(keys, i);
		g_autofree gchar *escaped = g_strescape(g_hash_table_lookup(table, name), NULL);

		g_string_append_printf(text, "%s: \"%s\"\n", name, escaped);
	}
	return g_file_set_contents_full(path, text->str, (gssize)text->len, G_FILE_SET_CONTENTS_CONSISTENT, 0600, error);
}

/**
 * launch_secret_lookup:
 * @name: the secret's name ("steamgriddb")
 * @where: (out) (optional) (transfer full) (nullable): where it was found:
 *   "env", "keyring" or "file"
 *
 * Returns: (transfer full) (nullable): the value, or %NULL when unset
 */
gchar *
launch_secret_lookup(
	const gchar  *name,
	gchar       **where
){
	g_autofree gchar *env_name = NULL;
	g_autoptr(GHashTable) table = NULL;
	const gchar *env;
	gchar *value;

	if (where != NULL)
		*where = NULL;
	if (!valid_name(name))
		return NULL;
	env_name = g_ascii_strup(name, -1);
	g_strdelimit(env_name, "-", '_');
	{
		g_autofree gchar *var = g_strdup_printf("LAUNCH_SECRET_%s", env_name);

		env = g_getenv(var);
	}
	if (env != NULL && *env != '\0')
	{
		if (where != NULL)
			*where = g_strdup("env");
		return g_strdup(env);
	}
#ifdef LAUNCH_HAVE_SECRET
	if (keyring_reachable())
	{
		value = secret_password_lookup_sync(secret_schema(), NULL, NULL, "name", name, NULL);
		if (value != NULL)
		{
			gchar *copy = g_strdup(value);

			secret_password_free(value);
			if (where != NULL)
				*where = g_strdup("keyring");
			return copy;
		}
	}
#endif
	table = read_file(TRUE);
	value = table != NULL ? g_strdup(g_hash_table_lookup(table, name)) : NULL;
	if (value != NULL && where != NULL)
		*where = g_strdup("file");
	return value;
}

/**
 * launch_secret_store:
 * @name: the secret's name
 * @value: its value
 * @where: (out) (optional) (transfer full) (nullable): "keyring" or "file"
 * @error: return location for a #GError
 *
 * Stores a secret in the keyring when one is reachable, else in the
 * secrets file (created with mode 0600).
 *
 * Returns: %TRUE on success
 */
gboolean
launch_secret_store(
	const gchar  *name,
	const gchar  *value,
	gchar       **where,
	GError      **error
){
	g_autoptr(GHashTable) table = NULL;

	if (where != NULL)
		*where = NULL;
	if (!valid_name(name))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "\"%s\" is not a secret name (a-z, 0-9, _)",
		            name != NULL ? name : "");
		return FALSE;
	}
	g_return_val_if_fail(value != NULL, FALSE);
#ifdef LAUNCH_HAVE_SECRET
	if (keyring_reachable())
	{
		g_autoptr(GError) local = NULL;
		g_autofree gchar *label = g_strdup_printf("librelaunch: %s", name);

		if (secret_password_store_sync(secret_schema(), SECRET_COLLECTION_DEFAULT, label, value, NULL, &local,
		                               "name", name, NULL))
		{
			if (where != NULL)
				*where = g_strdup("keyring");
			return TRUE;
		}
		g_debug("keyring refused %s, using the secrets file: %s", name, local->message);
	}
#endif
	table = read_file(FALSE);
	if (table == NULL)
		table = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	g_hash_table_replace(table, g_strdup(name), g_strdup(value));
	if (!write_file(table, error))
		return FALSE;
	if (where != NULL)
		*where = g_strdup("file");
	return TRUE;
}

/**
 * launch_secret_delete:
 * @name: the secret's name
 * @error: return location for a #GError
 *
 * Removes a secret from the keyring and the secrets file (an environment
 * variable is yours to unset).
 *
 * Returns: %TRUE on success, also when it was not stored
 */
gboolean
launch_secret_delete(
	const gchar  *name,
	GError      **error
){
	g_autoptr(GHashTable) table = NULL;

	if (!valid_name(name))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "\"%s\" is not a secret name", name != NULL ? name : "");
		return FALSE;
	}
#ifdef LAUNCH_HAVE_SECRET
	if (keyring_reachable())
		secret_password_clear_sync(secret_schema(), NULL, NULL, "name", name, NULL);
#endif
	table = read_file(FALSE);
	if (table != NULL && g_hash_table_remove(table, name))
		return write_file(table, error);
	return TRUE;
}
