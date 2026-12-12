/* launch-config.c - the configuration: one public struct, YAML and C
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Two representations are kept side by side:
 *
 * - the public struct members: the effective values every consumer
 *   reads, filled from the schema defaults, then the YAML file, then an
 *   optional config.c;
 * - a yaml-glib document tree with comments: exactly what the user's file
 *   says.  Setters edit this tree so a save writes the user's file back
 *   with their comments, unknown keys and order intact; config.c changes
 *   never reach it.
 */

#include <errno.h>
#include <string.h>
#include "librelaunch.h"
#include <yaml-glib.h>
#include "launch-default-config.h"

typedef struct
{
	YamlNode  *root;         /* the document tree (a mapping), owned */
	gchar     *path;         /* (nullable) file the tree was loaded from */
	gchar     *save_path;    /* (nullable) where save() writes */
	gchar     *loaded_hash;  /* (nullable) SHA-256 of @path when loaded */
	GPtrArray *warnings;     /* gchar*, problems found while loading */
} LaunchConfigPrivate;

G_DEFINE_FINAL_TYPE_WITH_PRIVATE(LaunchConfig, launch_config, G_TYPE_OBJECT)

enum
{
	SIGNAL_CHANGED,
	N_SIGNALS
};

static guint signals[N_SIGNALS];

#define PRIV(self) ((LaunchConfigPrivate *)launch_config_get_instance_private(self))

/* -- struct members by offset ---------------------------------------------- */

static gpointer
member_ptr(
	LaunchConfig             *self,
	const LaunchConfigOption *opt
){
	return (guint8 *)self + opt->offset;
}

/*
 * member_set_text:
 *
 * Stores a validated scalar into the option's member.  Booleans and
 * integers are parsed; strings and enums are copied.
 */
static void
member_set_text(
	LaunchConfig             *self,
	const LaunchConfigOption *opt,
	const gchar              *text
){
	gpointer ptr;

	ptr = member_ptr(self, opt);
	switch (opt->type)
	{
	case LAUNCH_CONFIG_TYPE_BOOLEAN:
		*(gboolean *)ptr = g_strcmp0(text, "true") == 0;
		break;
	case LAUNCH_CONFIG_TYPE_INT:
		*(gint *)ptr = (gint)g_ascii_strtoll(text, NULL, 10);
		break;
	case LAUNCH_CONFIG_TYPE_STRING:
	case LAUNCH_CONFIG_TYPE_ENUM:
		g_free(*(gchar **)ptr);
		*(gchar **)ptr = g_strdup(text);
		break;
	case LAUNCH_CONFIG_TYPE_STRING_LIST:
	case LAUNCH_CONFIG_TYPE_SECTION:
	default:
		g_assert_not_reached();
	}
}

/* replaces a list member; @value is copied, %NULL means empty */
static void
member_set_list(
	LaunchConfig             *self,
	const LaunchConfigOption *opt,
	const gchar * const      *value
){
	gchar ***ptr;
	gchar **copy;

	ptr = member_ptr(self, opt);
	if (value != NULL)
		copy = g_strdupv((gchar **)value);
	else
		copy = g_new0(gchar *, 1);
	g_strfreev(*ptr);
	*ptr = copy;
}

/* the schema default, as a list ("a,b" -> [a, b], "" -> []) */
static gchar **
default_list(
	const LaunchConfigOption *opt
){
	if (*opt->default_value == '\0')
		return g_new0(gchar *, 1);
	return g_strsplit(opt->default_value, ",", -1);
}

/* resets every member to its schema default */
static void
reset_defaults(
	LaunchConfig *self
){
	const LaunchConfigOption *options;
	guint n;
	guint i;

	options = launch_config_schema_get_options(&n);
	for (i = 0; i < n; i++)
	{
		const LaunchConfigOption *opt = &options[i];

		if (opt->type == LAUNCH_CONFIG_TYPE_SECTION)
			continue;
		if (opt->type == LAUNCH_CONFIG_TYPE_STRING_LIST)
		{
			g_auto(GStrv) list = default_list(opt);
			member_set_list(self, opt, (const gchar * const *)list);
		}
		else
			member_set_text(self, opt, opt->default_value);
	}
}

/* frees every string and list member */
static void
free_members(
	LaunchConfig *self
){
	const LaunchConfigOption *options;
	guint n;
	guint i;

	options = launch_config_schema_get_options(&n);
	for (i = 0; i < n; i++)
	{
		const LaunchConfigOption *opt = &options[i];

		if (opt->type == LAUNCH_CONFIG_TYPE_STRING || opt->type == LAUNCH_CONFIG_TYPE_ENUM)
			g_clear_pointer((gchar **)member_ptr(self, opt), g_free);
		else if (opt->type == LAUNCH_CONFIG_TYPE_STRING_LIST)
			g_clear_pointer((gchar ***)member_ptr(self, opt), g_strfreev);
	}
}

/* -- the document tree ------------------------------------------------------ */

/*
 * lookup_node:
 *
 * Walks a dotted key through nested mappings.  Returns (transfer none) the
 * value node, or NULL if any component is missing or not a mapping.
 */
static YamlNode *
lookup_node(
	YamlNode    *root,
	const gchar *key
){
	g_auto(GStrv) parts = NULL;
	YamlNode *node;
	guint i;

	if (root == NULL)
		return NULL;
	parts = g_strsplit(key, ".", -1);
	node = root;
	for (i = 0; parts[i] != NULL; i++)
	{
		if (yaml_node_get_node_type(node) != YAML_NODE_MAPPING)
			return NULL;
		node = yaml_mapping_get_member(yaml_node_get_mapping(node), parts[i]);
		if (node == NULL)
			return NULL;
	}
	return node;
}

static const gchar *
scalar_text(
	YamlNode *node
){
	if (node == NULL || yaml_node_get_node_type(node) != YAML_NODE_SCALAR)
		return NULL;
	return yaml_node_get_scalar(node);
}

static void
add_warning(
	LaunchConfig *self,
	const gchar  *format,
	...
) G_GNUC_PRINTF(2, 3);

static void
add_warning(
	LaunchConfig *self,
	const gchar  *format,
	...
){
	va_list args;

	va_start(args, format);
	g_ptr_array_add(PRIV(self)->warnings, g_strdup_vprintf(format, args));
	va_end(args);
}

/*
 * warn_unknown:
 *
 * Records a warning for every key the schema does not know.  Unknown keys
 * stay in the tree and are written back untouched: they may belong to a
 * newer librelaunch or a plugin, and deleting a user's settings silently
 * is never acceptable.
 */
static void
warn_unknown(
	LaunchConfig *self,
	YamlMapping  *mapping,
	const gchar  *prefix
){
	guint i;
	guint n;

	n = yaml_mapping_get_size(mapping);
	for (i = 0; i < n; i++)
	{
		g_autofree gchar *key = NULL;
		const LaunchConfigOption *opt;
		YamlNode *value;

		key = prefix != NULL ? g_strdup_printf("%s.%s", prefix, yaml_mapping_get_key(mapping, i))
		                     : g_strdup(yaml_mapping_get_key(mapping, i));
		value = yaml_mapping_get_value(mapping, i);
		opt = launch_config_schema_lookup(key);
		if (opt == NULL)
		{
			add_warning(self, "unknown option \"%s\" (kept, ignored)", key);
			continue;
		}
		if (opt->type == LAUNCH_CONFIG_TYPE_SECTION && yaml_node_get_node_type(value) == YAML_NODE_MAPPING)
			warn_unknown(self, yaml_node_get_mapping(value), key);
	}
}

/*
 * apply_tree:
 *
 * Resets the members to their defaults and overlays every option present
 * in the tree.  A value of the wrong shape or failing the schema keeps the
 * default and records a warning: a typo never stops librelaunch starting.
 */
static void
apply_tree(
	LaunchConfig *self
){
	LaunchConfigPrivate *priv;
	const LaunchConfigOption *options;
	guint n;
	guint i;

	priv = PRIV(self);
	reset_defaults(self);
	options = launch_config_schema_get_options(&n);
	for (i = 0; i < n; i++)
	{
		const LaunchConfigOption *opt = &options[i];
		YamlNode *node;

		node = lookup_node(priv->root, opt->key);
		if (node == NULL || yaml_node_get_node_type(node) == YAML_NODE_NULL)
			continue;

		if (opt->type == LAUNCH_CONFIG_TYPE_SECTION)
		{
			if (yaml_node_get_node_type(node) != YAML_NODE_MAPPING)
				add_warning(self, "\"%s\" must be a section (mapping); its options use defaults", opt->key);
			continue;
		}

		if (opt->type == LAUNCH_CONFIG_TYPE_STRING_LIST)
		{
			YamlSequence *seq;
			GPtrArray *items;
			gboolean ok;
			guint j;

			if (yaml_node_get_node_type(node) != YAML_NODE_SEQUENCE)
			{
				add_warning(self, "\"%s\" must be a list; using the default", opt->key);
				continue;
			}
			seq = yaml_node_get_sequence(node);
			items = g_ptr_array_new();
			ok = TRUE;
			for (j = 0; j < yaml_sequence_get_length(seq); j++)
			{
				const gchar *text;

				text = scalar_text(yaml_sequence_get_element(seq, j));
				if (text == NULL || !launch_config_option_validate(opt, text, NULL))
				{
					add_warning(self, "\"%s\" item %u must be a single string; using the default", opt->key,
					            j + 1);
					ok = FALSE;
					break;
				}
				g_ptr_array_add(items, (gpointer)text);
			}
			g_ptr_array_add(items, NULL);
			if (ok)
				member_set_list(self, opt, (const gchar * const *)items->pdata);
			g_ptr_array_free(items, TRUE);
			continue;
		}

		{
			g_autoptr(GError) error = NULL;
			const gchar *text;

			text = scalar_text(node);
			if (text == NULL)
			{
				add_warning(self, "\"%s\" must be a single value; using the default", opt->key);
				continue;
			}
			if (!launch_config_option_validate(opt, text, &error))
			{
				add_warning(self, "%s; using the default \"%s\"", error->message, opt->default_value);
				continue;
			}
			member_set_text(self, opt, text);
		}
	}
}

/*
 * parse_into:
 *
 * Parses @text with comment capture and makes it this config's tree.  An
 * empty document means "all defaults", not an error.
 */
static gboolean
parse_into(
	LaunchConfig  *self,
	const gchar   *text,
	const gchar   *origin,
	GError       **error
){
	g_autoptr(YamlParser) parser = NULL;
	g_autoptr(GError) local = NULL;
	LaunchConfigPrivate *priv;
	YamlNode *root;

	priv = PRIV(self);
	parser = yaml_parser_new();
	yaml_parser_set_capture_comments(parser, TRUE);
	if (!yaml_parser_load_from_data(parser, text, -1, &local))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG, "%s: %s", origin, local->message);
		return FALSE;
	}
	root = yaml_parser_steal_root(parser);
	if (root == NULL || yaml_node_get_node_type(root) == YAML_NODE_NULL)
	{
		g_autoptr(YamlMapping) empty = yaml_mapping_new();

		if (root != NULL)
			yaml_node_unref(root);
		root = yaml_node_new_mapping(empty);
	}
	if (yaml_node_get_node_type(root) != YAML_NODE_MAPPING)
	{
		yaml_node_unref(root);
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG, "%s: the top level must be a mapping of sections",
		            origin);
		return FALSE;
	}
	g_clear_pointer(&priv->root, yaml_node_unref);
	priv->root = root;
	g_ptr_array_set_size(priv->warnings, 0);
	warn_unknown(self, yaml_node_get_mapping(root), NULL);
	apply_tree(self);
	return TRUE;
}

/* -- GObject ----------------------------------------------------------------- */

static void
launch_config_finalize(
	GObject *object
){
	LaunchConfig *self;
	LaunchConfigPrivate *priv;

	self = LAUNCH_CONFIG(object);
	priv = PRIV(self);
	free_members(self);
	g_clear_pointer(&priv->root, yaml_node_unref);
	g_free(priv->path);
	g_free(priv->save_path);
	g_free(priv->loaded_hash);
	g_ptr_array_unref(priv->warnings);
	G_OBJECT_CLASS(launch_config_parent_class)->finalize(object);
}

static void
launch_config_class_init(
	LaunchConfigClass *klass
){
	G_OBJECT_CLASS(klass)->finalize = launch_config_finalize;

	/**
	 * LaunchConfig::changed:
	 * @self: the #LaunchConfig
	 * @key: the dotted key that changed
	 *
	 * Emitted after a setter stored a new value.  Detailed by key, so a
	 * frontend can connect to `changed::ui.theme` alone.
	 */
	signals[SIGNAL_CHANGED] = g_signal_new("changed", G_TYPE_FROM_CLASS(klass),
	                                       G_SIGNAL_RUN_LAST | G_SIGNAL_DETAILED, 0, NULL, NULL, NULL,
	                                       G_TYPE_NONE, 1, G_TYPE_STRING);
}

static void
launch_config_init(
	LaunchConfig *self
){
	LaunchConfigPrivate *priv;

	priv = PRIV(self);
	priv->warnings = g_ptr_array_new_with_free_func(g_free);
	reset_defaults(self);
}

/* -- construction and loading ------------------------------------------------ */

/**
 * launch_config_get_default_yaml:
 *
 * Returns: (transfer none): the embedded data/default-config.yaml
 */
const gchar *
launch_config_get_default_yaml(
	void
){
	return launch_default_config_yaml;
}

/**
 * launch_config_get_default_c:
 *
 * Returns: (transfer none): the embedded data/default-config.c template
 */
const gchar *
launch_config_get_default_c(
	void
){
	return launch_default_config_c;
}

/**
 * launch_config_new:
 *
 * A configuration holding the built-in defaults.  Its document is the
 * embedded commented default file, so saving it writes a complete,
 * documented config.yaml.
 *
 * Returns: (transfer full): a new #LaunchConfig
 */
LaunchConfig *
launch_config_new(
	void
){
	g_autoptr(GError) error = NULL;
	LaunchConfig *self;

	self = g_object_new(LAUNCH_TYPE_CONFIG, NULL);
	if (!parse_into(self, launch_default_config_yaml, "built-in defaults", &error))
		g_critical("the embedded default configuration does not parse: %s", error->message);
	g_ptr_array_set_size(PRIV(self)->warnings, 0);
	return self;
}

/**
 * launch_config_get_user_path:
 *
 * Returns: (transfer full): `$XDG_CONFIG_HOME/librelaunch/config.yaml`
 */
gchar *
launch_config_get_user_path(
	void
){
	return g_build_filename(g_get_user_config_dir(), "librelaunch", "config.yaml", NULL);
}

/**
 * launch_config_find_path:
 *
 * Searches `$LAUNCH_CONFIG`, `$XDG_CONFIG_HOME/librelaunch/config.yaml`,
 * each `$XDG_CONFIG_DIRS/librelaunch/config.yaml` and
 * `SYSCONFDIR/librelaunch/config.yaml`, in that order.
 *
 * Returns: (transfer full) (nullable): the first existing file
 */
gchar *
launch_config_find_path(
	void
){
	const gchar * const *dirs;
	const gchar *env;
	gchar *path;
	guint i;

	env = g_getenv("LAUNCH_CONFIG");
	if (env != NULL && *env != '\0' && g_file_test(env, G_FILE_TEST_IS_REGULAR))
		return g_strdup(env);

	path = launch_config_get_user_path();
	if (g_file_test(path, G_FILE_TEST_IS_REGULAR))
		return path;
	g_free(path);

	dirs = g_get_system_config_dirs();
	for (i = 0; dirs[i] != NULL; i++)
	{
		path = g_build_filename(dirs[i], "librelaunch", "config.yaml", NULL);
		if (g_file_test(path, G_FILE_TEST_IS_REGULAR))
			return path;
		g_free(path);
	}

	path = g_build_filename(LAUNCH_SYSCONFDIR, "librelaunch", "config.yaml", NULL);
	if (g_file_test(path, G_FILE_TEST_IS_REGULAR))
		return path;
	g_free(path);
	return NULL;
}

/* SHA-256 of a file's bytes, or NULL if it cannot be read */
static gchar *
file_sha256(
	const gchar *path
){
	g_autofree gchar *data = NULL;
	gsize len;

	if (!g_file_get_contents(path, &data, &len, NULL))
		return NULL;
	return g_compute_checksum_for_data(G_CHECKSUM_SHA256, (const guchar *)data, len);
}

/*
 * is_system_location:
 *
 * Whether @path is a system-wide file (under $XDG_CONFIG_DIRS or
 * SYSCONFDIR).  Saves never go there: they go to the user's own file,
 * which then shadows the system one.  Any other file (--config,
 * $LAUNCH_CONFIG, the user's file) is saved back in place.
 */
static gboolean
is_system_location(
	const gchar *path
){
	const gchar * const *dirs;
	guint i;

	dirs = g_get_system_config_dirs();
	for (i = 0; dirs[i] != NULL; i++)
	{
		if (g_str_has_prefix(path, dirs[i]))
			return TRUE;
	}
	return g_str_has_prefix(path, LAUNCH_SYSCONFDIR "/");
}

/**
 * launch_config_load_data:
 * @self: a #LaunchConfig
 * @text: a YAML document
 * @origin: a name for @text in messages
 * @error: return location for a #GError
 *
 * Replaces the document with @text and applies it.  On a parse error
 * nothing changes.
 *
 * Returns: %TRUE on success
 */
gboolean
launch_config_load_data(
	LaunchConfig  *self,
	const gchar   *text,
	const gchar   *origin,
	GError       **error
){
	g_return_val_if_fail(LAUNCH_IS_CONFIG(self), FALSE);
	g_return_val_if_fail(text != NULL, FALSE);

	return parse_into(self, text, origin != NULL ? origin : "(data)", error);
}

/**
 * launch_config_load_file:
 * @self: a #LaunchConfig
 * @path: a YAML file
 * @error: return location for a #GError
 *
 * Replaces the document with @path's contents and applies it.  Saves go
 * back to @path, except for a system-wide file: those are never written,
 * and saves go to the user's config file instead.
 *
 * Returns: %TRUE on success
 */
gboolean
launch_config_load_file(
	LaunchConfig  *self,
	const gchar   *path,
	GError       **error
){
	g_autofree gchar *text = NULL;
	g_autoptr(GError) local = NULL;
	LaunchConfigPrivate *priv;
	gsize len;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(self), FALSE);
	g_return_val_if_fail(path != NULL, FALSE);

	priv = PRIV(self);
	if (!g_file_get_contents(path, &text, &len, &local))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "%s", local->message);
		return FALSE;
	}
	if (!parse_into(self, text, path, error))
		return FALSE;

	g_free(priv->path);
	priv->path = g_strdup(path);
	g_free(priv->loaded_hash);
	priv->loaded_hash = g_compute_checksum_for_data(G_CHECKSUM_SHA256, (const guchar *)text, len);
	g_free(priv->save_path);
	priv->save_path = is_system_location(path) ? launch_config_get_user_path() : g_strdup(path);
	return TRUE;
}

/**
 * launch_config_load:
 * @explicit_path: (nullable): a file named with `--config`; it must exist
 * @error: return location for a #GError
 *
 * Builds the configuration the usual way: built-in defaults, then
 * @explicit_path or the first file launch_config_find_path() finds.  With
 * no file, the defaults are used and a later save creates the user's file.
 * Problems with individual values are warnings
 * (launch_config_get_warnings()), not errors.
 *
 * Returns: (transfer full) (nullable): the configuration, or %NULL when
 *   @explicit_path is missing or a file does not parse
 */
LaunchConfig *
launch_config_load(
	const gchar  *explicit_path,
	GError      **error
){
	g_autoptr(LaunchConfig) self = NULL;
	g_autofree gchar *path = NULL;

	self = launch_config_new();
	if (explicit_path != NULL && *explicit_path != '\0')
	{
		if (!g_file_test(explicit_path, G_FILE_TEST_IS_REGULAR))
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "%s: no such configuration file",
			            explicit_path);
			return NULL;
		}
		path = g_strdup(explicit_path);
	}
	else
		path = launch_config_find_path();

	if (path == NULL)
	{
		PRIV(self)->save_path = launch_config_get_user_path();
		return g_steal_pointer(&self);
	}
	if (!launch_config_load_file(self, path, error))
		return NULL;
	return g_steal_pointer(&self);
}

/**
 * launch_config_get_path:
 * @self: a #LaunchConfig
 *
 * Returns: (transfer none) (nullable): the file loaded, or %NULL for the
 *   built-in defaults
 */
const gchar *
launch_config_get_path(
	LaunchConfig *self
){
	g_return_val_if_fail(LAUNCH_IS_CONFIG(self), NULL);
	return PRIV(self)->path;
}

/**
 * launch_config_get_save_path:
 * @self: a #LaunchConfig
 *
 * Returns: (transfer none) (nullable): where launch_config_save() writes
 */
const gchar *
launch_config_get_save_path(
	LaunchConfig *self
){
	g_return_val_if_fail(LAUNCH_IS_CONFIG(self), NULL);
	return PRIV(self)->save_path;
}

/**
 * launch_config_set_save_path:
 * @self: a #LaunchConfig
 * @path: (nullable): the file launch_config_save() writes
 *
 * Overrides where saves go (tests, `--config` with a scratch file).
 */
void
launch_config_set_save_path(
	LaunchConfig *self,
	const gchar  *path
){
	LaunchConfigPrivate *priv;

	g_return_if_fail(LAUNCH_IS_CONFIG(self));
	priv = PRIV(self);
	g_free(priv->save_path);
	priv->save_path = g_strdup(path);
	g_clear_pointer(&priv->loaded_hash, g_free);
}

/**
 * launch_config_get_warnings:
 * @self: a #LaunchConfig
 *
 * Returns: (transfer full) (array zero-terminated=1): the problems found
 *   while loading (unknown keys, invalid values)
 */
gchar **
launch_config_get_warnings(
	LaunchConfig *self
){
	LaunchConfigPrivate *priv;
	gchar **out;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(self), NULL);
	priv = PRIV(self);
	out = g_new0(gchar *, priv->warnings->len + 1);
	for (i = 0; i < priv->warnings->len; i++)
		out[i] = g_strdup(g_ptr_array_index(priv->warnings, i));
	return out;
}

/**
 * launch_config_is_set:
 * @self: a #LaunchConfig
 * @key: a dotted key
 *
 * Returns: %TRUE if the YAML document sets @key explicitly
 */
gboolean
launch_config_is_set(
	LaunchConfig *self,
	const gchar  *key
){
	g_return_val_if_fail(LAUNCH_IS_CONFIG(self), FALSE);
	return lookup_node(PRIV(self)->root, key) != NULL;
}

/* -- getters ----------------------------------------------------------------- */

/* the row for @key if it has one of @types (a programming error otherwise) */
static const LaunchConfigOption *
typed_option(
	const gchar      *key,
	LaunchConfigType  type_a,
	LaunchConfigType  type_b
){
	const LaunchConfigOption *opt;

	opt = launch_config_schema_lookup(key);
	g_return_val_if_fail(opt != NULL, NULL);
	g_return_val_if_fail(opt->type == type_a || opt->type == type_b, NULL);
	return opt;
}

/**
 * launch_config_get_string:
 * @self: a #LaunchConfig
 * @key: a string or enum option
 *
 * Returns: (transfer none): the effective value
 */
const gchar *
launch_config_get_string(
	LaunchConfig *self,
	const gchar  *key
){
	const LaunchConfigOption *opt;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(self), NULL);
	opt = typed_option(key, LAUNCH_CONFIG_TYPE_STRING, LAUNCH_CONFIG_TYPE_ENUM);
	if (opt == NULL)
		return NULL;
	return *(gchar **)member_ptr(self, opt);
}

/**
 * launch_config_get_int:
 * @self: a #LaunchConfig
 * @key: an integer option
 *
 * Returns: the effective value
 */
gint
launch_config_get_int(
	LaunchConfig *self,
	const gchar  *key
){
	const LaunchConfigOption *opt;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(self), 0);
	opt = typed_option(key, LAUNCH_CONFIG_TYPE_INT, LAUNCH_CONFIG_TYPE_INT);
	if (opt == NULL)
		return 0;
	return *(gint *)member_ptr(self, opt);
}

/**
 * launch_config_get_boolean:
 * @self: a #LaunchConfig
 * @key: a boolean option
 *
 * Returns: the effective value
 */
gboolean
launch_config_get_boolean(
	LaunchConfig *self,
	const gchar  *key
){
	const LaunchConfigOption *opt;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(self), FALSE);
	opt = typed_option(key, LAUNCH_CONFIG_TYPE_BOOLEAN, LAUNCH_CONFIG_TYPE_BOOLEAN);
	if (opt == NULL)
		return FALSE;
	return *(gboolean *)member_ptr(self, opt);
}

/**
 * launch_config_get_string_list:
 * @self: a #LaunchConfig
 * @key: a list option
 *
 * Returns: (transfer none) (array zero-terminated=1): the effective list,
 *   never %NULL
 */
const gchar * const *
launch_config_get_string_list(
	LaunchConfig *self,
	const gchar  *key
){
	static const gchar * const empty[] = { NULL };
	const LaunchConfigOption *opt;
	gchar **list;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(self), empty);
	opt = typed_option(key, LAUNCH_CONFIG_TYPE_STRING_LIST, LAUNCH_CONFIG_TYPE_STRING_LIST);
	if (opt == NULL)
		return empty;
	list = *(gchar ***)member_ptr(self, opt);
	return list != NULL ? (const gchar * const *)list : empty;
}

/**
 * launch_config_get_value_text:
 * @self: a #LaunchConfig
 * @key: any option
 *
 * The effective value as text, for `config.get` and diagnostics: lists
 * are joined with commas.
 *
 * Returns: (transfer full) (nullable): the value, or %NULL for an unknown
 *   key or a section
 */
gchar *
launch_config_get_value_text(
	LaunchConfig *self,
	const gchar  *key
){
	const LaunchConfigOption *opt;
	gpointer ptr;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(self), NULL);
	opt = launch_config_schema_lookup(key);
	if (opt == NULL || opt->type == LAUNCH_CONFIG_TYPE_SECTION)
		return NULL;
	ptr = member_ptr(self, opt);
	switch (opt->type)
	{
	case LAUNCH_CONFIG_TYPE_BOOLEAN:
		return g_strdup(*(gboolean *)ptr ? "true" : "false");
	case LAUNCH_CONFIG_TYPE_INT:
		return g_strdup_printf("%d", *(gint *)ptr);
	case LAUNCH_CONFIG_TYPE_STRING_LIST:
		return g_strjoinv(",", *(gchar ***)ptr);
	default:
		return g_strdup(*(gchar **)ptr);
	}
}

/* -- setters ----------------------------------------------------------------- */

/*
 * ensure_parent:
 *
 * Returns (transfer none) the mapping that holds @key's leaf, creating
 * missing sections (with their schema doc as a comment) on the way.
 */
static YamlMapping *
ensure_parent(
	LaunchConfig *self,
	const gchar  *key
){
	g_auto(GStrv) parts = NULL;
	YamlMapping *mapping;
	GString *path;
	guint i;

	parts = g_strsplit(key, ".", -1);
	mapping = yaml_node_get_mapping(PRIV(self)->root);
	path = g_string_new(NULL);
	for (i = 0; parts[i] != NULL && parts[i + 1] != NULL; i++)
	{
		YamlNode *child;

		if (path->len > 0)
			g_string_append_c(path, '.');
		g_string_append(path, parts[i]);
		child = yaml_mapping_get_member(mapping, parts[i]);
		if (child == NULL || yaml_node_get_node_type(child) != YAML_NODE_MAPPING)
		{
			g_autoptr(YamlMapping) fresh = yaml_mapping_new();
			g_autoptr(YamlNode) node = yaml_node_new_mapping(fresh);
			const LaunchConfigOption *section;

			section = launch_config_schema_lookup(path->str);
			if (child != NULL)
			{
				/* replacing a malformed section keeps its comments */
				yaml_node_set_leading_comments(node, yaml_node_get_leading_comments(child));
				yaml_node_set_trailing_comment(node, yaml_node_get_trailing_comment(child));
				yaml_node_set_blank_before(node, yaml_node_get_blank_before(child));
			}
			else if (section != NULL)
			{
				g_auto(GStrv) lines = g_strsplit(section->doc, "\n", -1);
				guint j;

				yaml_node_set_blank_before(node, TRUE);
				for (j = 0; lines[j] != NULL; j++)
					yaml_node_add_leading_comment(node, lines[j]);
			}
			yaml_mapping_set_member(mapping, parts[i], node);
			child = yaml_mapping_get_member(mapping, parts[i]);
		}
		mapping = yaml_node_get_mapping(child);
	}
	g_string_free(path, TRUE);
	return mapping;
}

/*
 * replace_value:
 *
 * Stores @node (transfer full) at @key in the document, carrying over the
 * comments of the node it replaces (yaml-glib drops them with the old
 * value); a new key gets its schema doc as a comment.  Emits ::changed.
 */
static void
replace_value(
	LaunchConfig *self,
	const gchar  *key,
	YamlNode     *node
){
	const LaunchConfigOption *opt;
	YamlMapping *parent;
	YamlNode *old;
	const gchar *leaf;

	parent = ensure_parent(self, key);
	leaf = strrchr(key, '.');
	leaf = leaf != NULL ? leaf + 1 : key;
	old = yaml_mapping_get_member(parent, leaf);
	if (old != NULL)
	{
		yaml_node_set_leading_comments(node, yaml_node_get_leading_comments(old));
		yaml_node_set_trailing_comment(node, yaml_node_get_trailing_comment(old));
		yaml_node_set_blank_before(node, yaml_node_get_blank_before(old));
	}
	else
	{
		opt = launch_config_schema_lookup(key);
		yaml_node_set_blank_before(node, TRUE);
		if (opt != NULL)
		{
			g_auto(GStrv) lines = g_strsplit(opt->doc, "\n", -1);
			guint i;

			for (i = 0; lines[i] != NULL; i++)
				yaml_node_add_leading_comment(node, lines[i]);
		}
	}
	yaml_mapping_set_member(parent, leaf, node);
	yaml_node_unref(node); /* the mapping took its own reference */
	g_signal_emit(self, signals[SIGNAL_CHANGED], g_quark_from_string(key), key);
}

/* validates @key/@text for a setter of @type; the row on success */
static const LaunchConfigOption *
check_option(
	const gchar       *key,
	LaunchConfigType   type_a,
	LaunchConfigType   type_b,
	const gchar       *text,
	GError           **error
){
	const LaunchConfigOption *opt;

	opt = launch_config_schema_lookup(key);
	if (opt == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "unknown option \"%s\"", key != NULL ? key : "");
		return NULL;
	}
	if (opt->type != type_a && opt->type != type_b)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "\"%s\" is a %s option", key,
		            launch_enum_to_nick(LAUNCH_TYPE_CONFIG_TYPE, opt->type));
		return NULL;
	}
	if (text != NULL && !launch_config_option_validate(opt, text, error))
		return NULL;
	return opt;
}

/**
 * launch_config_set_string:
 * @self: a #LaunchConfig
 * @key: a string or enum option
 * @value: the new value
 * @error: return location for a #GError
 *
 * Validates and stores @value in the effective config and the document,
 * then emits #LaunchConfig::changed.  Nothing is written to disk until
 * launch_config_save().
 *
 * Returns: %TRUE on success
 */
gboolean
launch_config_set_string(
	LaunchConfig  *self,
	const gchar   *key,
	const gchar   *value,
	GError       **error
){
	const LaunchConfigOption *opt;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(self), FALSE);
	g_return_val_if_fail(value != NULL, FALSE);

	opt = check_option(key, LAUNCH_CONFIG_TYPE_STRING, LAUNCH_CONFIG_TYPE_ENUM, value, error);
	if (opt == NULL)
		return FALSE;
	member_set_text(self, opt, value);
	replace_value(self, key, yaml_node_new_string(value));
	return TRUE;
}

/**
 * launch_config_set_int:
 * @self: a #LaunchConfig
 * @key: an integer option
 * @value: the new value
 * @error: return location for a #GError
 *
 * As launch_config_set_string(), for integers.
 *
 * Returns: %TRUE on success
 */
gboolean
launch_config_set_int(
	LaunchConfig  *self,
	const gchar   *key,
	gint           value,
	GError       **error
){
	g_autofree gchar *text = NULL;
	const LaunchConfigOption *opt;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(self), FALSE);

	text = g_strdup_printf("%d", value);
	opt = check_option(key, LAUNCH_CONFIG_TYPE_INT, LAUNCH_CONFIG_TYPE_INT, text, error);
	if (opt == NULL)
		return FALSE;
	member_set_text(self, opt, text);
	replace_value(self, key, yaml_node_new_int(value));
	return TRUE;
}

/**
 * launch_config_set_boolean:
 * @self: a #LaunchConfig
 * @key: a boolean option
 * @value: the new value
 * @error: return location for a #GError
 *
 * As launch_config_set_string(), for booleans.
 *
 * Returns: %TRUE on success
 */
gboolean
launch_config_set_boolean(
	LaunchConfig  *self,
	const gchar   *key,
	gboolean       value,
	GError       **error
){
	const LaunchConfigOption *opt;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(self), FALSE);

	opt = check_option(key, LAUNCH_CONFIG_TYPE_BOOLEAN, LAUNCH_CONFIG_TYPE_BOOLEAN, value ? "true" : "false", error);
	if (opt == NULL)
		return FALSE;
	member_set_text(self, opt, value ? "true" : "false");
	replace_value(self, key, yaml_node_new_boolean(value));
	return TRUE;
}

/**
 * launch_config_set_string_list:
 * @self: a #LaunchConfig
 * @key: a list option
 * @value: (array zero-terminated=1) (nullable): the new list; %NULL is
 *   empty
 * @error: return location for a #GError
 *
 * As launch_config_set_string(), for lists.
 *
 * Returns: %TRUE on success
 */
gboolean
launch_config_set_string_list(
	LaunchConfig        *self,
	const gchar         *key,
	const gchar * const *value,
	GError             **error
){
	g_autoptr(YamlSequence) seq = NULL;
	const LaunchConfigOption *opt;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(self), FALSE);

	opt = check_option(key, LAUNCH_CONFIG_TYPE_STRING_LIST, LAUNCH_CONFIG_TYPE_STRING_LIST, NULL, error);
	if (opt == NULL)
		return FALSE;
	seq = yaml_sequence_new();
	for (i = 0; value != NULL && value[i] != NULL; i++)
	{
		if (!launch_config_option_validate(opt, value[i], error))
			return FALSE;
		yaml_sequence_add_string_element(seq, value[i]);
	}
	member_set_list(self, opt, value);
	replace_value(self, key, yaml_node_new_sequence(seq));
	return TRUE;
}

/**
 * launch_config_set_from_text:
 * @self: a #LaunchConfig
 * @key: any option
 * @text: the value as text; lists are comma-separated ("" is empty)
 * @error: return location for a #GError
 *
 * Sets any option from text, for `config.set` over the control socket and
 * the CLI.
 *
 * Returns: %TRUE on success
 */
gboolean
launch_config_set_from_text(
	LaunchConfig  *self,
	const gchar   *key,
	const gchar   *text,
	GError       **error
){
	const LaunchConfigOption *opt;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(self), FALSE);
	g_return_val_if_fail(text != NULL, FALSE);

	opt = launch_config_schema_lookup(key);
	if (opt == NULL || opt->type == LAUNCH_CONFIG_TYPE_SECTION)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "unknown option \"%s\"", key != NULL ? key : "");
		return FALSE;
	}
	switch (opt->type)
	{
	case LAUNCH_CONFIG_TYPE_BOOLEAN:
		if (!launch_config_option_validate(opt, text, error))
			return FALSE;
		return launch_config_set_boolean(self, key, g_strcmp0(text, "true") == 0, error);
	case LAUNCH_CONFIG_TYPE_INT:
		if (!launch_config_option_validate(opt, text, error))
			return FALSE;
		return launch_config_set_int(self, key, (gint)g_ascii_strtoll(text, NULL, 10), error);
	case LAUNCH_CONFIG_TYPE_STRING_LIST:
		{
			g_auto(GStrv) items = NULL;
			guint i;

			items = *text == '\0' ? g_new0(gchar *, 1) : g_strsplit(text, ",", -1);
			for (i = 0; items[i] != NULL; i++)
				g_strstrip(items[i]);
			return launch_config_set_string_list(self, key, (const gchar * const *)items, error);
		}
	default:
		return launch_config_set_string(self, key, text, error);
	}
}

/**
 * launch_config_needs_confirmation:
 * @key: a dotted key
 *
 * Returns: %TRUE if changing @key widens what runs or is trusted (plugin
 *   switches and grants); a frontend asks before setting it
 */
gboolean
launch_config_needs_confirmation(
	const gchar *key
){
	const LaunchConfigOption *opt;

	opt = launch_config_schema_lookup(key);
	return opt != NULL && (opt->flags & LAUNCH_CONFIG_FLAG_SECURITY) != 0;
}

/**
 * launch_config_validate:
 * @self: a #LaunchConfig
 *
 * Re-checks every member against the schema and resets invalid ones to
 * their defaults with a warning.  Run after a `config.c`, which assigns
 * members without validation.
 *
 * Returns: the number of members that were reset
 */
guint
launch_config_validate(
	LaunchConfig *self
){
	const LaunchConfigOption *options;
	guint n;
	guint i;
	guint reset;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(self), 0);

	reset = 0;
	options = launch_config_schema_get_options(&n);
	for (i = 0; i < n; i++)
	{
		const LaunchConfigOption *opt = &options[i];
		g_autoptr(GError) error = NULL;

		if (opt->type == LAUNCH_CONFIG_TYPE_SECTION)
			continue;
		if (opt->type == LAUNCH_CONFIG_TYPE_STRING_LIST)
		{
			gchar ***list = member_ptr(self, opt);

			if (*list == NULL)
			{
				member_set_list(self, opt, NULL);
				add_warning(self, "\"%s\" was NULL; using an empty list", opt->key);
				reset++;
			}
			continue;
		}
		{
			g_autofree gchar *text = launch_config_get_value_text(self, opt->key);

			if (text != NULL && launch_config_option_validate(opt, text, &error))
				continue;
			add_warning(self, "%s; using the default \"%s\"",
			            error != NULL ? error->message : "a value is missing", opt->default_value);
			member_set_text(self, opt, opt->default_value);
			reset++;
		}
	}
	return reset;
}

/* -- saving ------------------------------------------------------------------- */

/**
 * launch_config_to_yaml:
 * @self: a #LaunchConfig
 * @error: return location for a #GError
 *
 * Returns: (transfer full) (nullable): the document as YAML, with the
 *   user's comments
 */
gchar *
launch_config_to_yaml(
	LaunchConfig  *self,
	GError       **error
){
	g_autoptr(YamlGenerator) generator = NULL;
	gsize len;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(self), NULL);

	generator = yaml_generator_new();
	yaml_generator_set_emit_comments(generator, TRUE);
	yaml_generator_set_root(generator, PRIV(self)->root);
	return yaml_generator_to_data(generator, &len, error);
}

/*
 * write_document:
 *
 * The conflict check and the atomic write, shared by the blocking and the
 * async save.  @expect is the hash the file must still have (NULL when it
 * did not exist or the path changed).
 */
static gboolean
write_document(
	const gchar  *path,
	const gchar  *text,
	const gchar  *expect,
	GError      **error
){
	g_autofree gchar *dir = NULL;
	g_autofree gchar *current = NULL;
	g_autoptr(GError) local = NULL;

	if (expect != NULL)
	{
		current = file_sha256(path);
		if (current != NULL && g_strcmp0(current, expect) != 0)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFLICT,
			            "%s changed on disk since it was loaded; not overwriting it", path);
			return FALSE;
		}
	}
	dir = g_path_get_dirname(path);
	if (g_mkdir_with_parents(dir, 0700) != 0)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot create %s: %s", dir, g_strerror(errno));
		return FALSE;
	}
	if (!g_file_set_contents_full(path, text, -1, G_FILE_SET_CONTENTS_CONSISTENT, 0600, &local))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "%s", local->message);
		return FALSE;
	}
	return TRUE;
}

/**
 * launch_config_save:
 * @self: a #LaunchConfig
 * @error: return location for a #GError
 *
 * Writes the document to launch_config_get_save_path() atomically (mode
 * 0600), creating the file and its directory if needed.  Fails with
 * %LAUNCH_ERROR_CONFLICT if the file was edited on disk since it was
 * loaded, instead of overwriting the edit.
 *
 * Returns: %TRUE on success
 */
gboolean
launch_config_save(
	LaunchConfig  *self,
	GError       **error
){
	g_autofree gchar *text = NULL;
	LaunchConfigPrivate *priv;
	const gchar *expect;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(self), FALSE);

	priv = PRIV(self);
	if (priv->save_path == NULL)
		priv->save_path = launch_config_get_user_path();
	text = launch_config_to_yaml(self, error);
	if (text == NULL)
		return FALSE;
	expect = g_strcmp0(priv->path, priv->save_path) == 0 ? priv->loaded_hash : NULL;
	if (!write_document(priv->save_path, text, expect, error))
		return FALSE;

	/* the file is now ours: later saves check against what we wrote */
	g_free(priv->path);
	priv->path = g_strdup(priv->save_path);
	g_free(priv->loaded_hash);
	priv->loaded_hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, text, -1);
	return TRUE;
}

typedef struct
{
	gchar *path;
	gchar *text;
	gchar *expect;
} SaveJob;

static void
save_job_free(
	gpointer data
){
	SaveJob *job;

	job = data;
	g_free(job->path);
	g_free(job->text);
	g_free(job->expect);
	g_free(job);
}

static void
save_thread(
	GTask        *task,
	gpointer      source,
	gpointer      data,
	GCancellable *cancellable
){
	SaveJob *job;
	GError *error;

	(void)source;
	(void)cancellable;
	job = data;
	error = NULL;
	if (!write_document(job->path, job->text, job->expect, &error))
		g_task_return_error(task, error);
	else
		g_task_return_boolean(task, TRUE);
}

/**
 * launch_config_save_async:
 * @self: a #LaunchConfig
 * @cancellable: (nullable): a #GCancellable
 * @callback: (scope async) (nullable): called when the file is written
 * @user_data: data for @callback
 *
 * launch_config_save() without blocking: the document is rendered here,
 * the conflict check and the write run on a worker thread.
 */
void
launch_config_save_async(
	LaunchConfig        *self,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autoptr(GTask) task = NULL;
	g_autoptr(GError) error = NULL;
	LaunchConfigPrivate *priv;
	SaveJob *job;
	gchar *text;

	g_return_if_fail(LAUNCH_IS_CONFIG(self));

	priv = PRIV(self);
	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, launch_config_save_async);
	if (priv->save_path == NULL)
		priv->save_path = launch_config_get_user_path();
	text = launch_config_to_yaml(self, &error);
	if (text == NULL)
	{
		g_task_return_error(task, g_steal_pointer(&error));
		return;
	}
	job = g_new0(SaveJob, 1);
	job->path = g_strdup(priv->save_path);
	job->text = text;
	job->expect = g_strcmp0(priv->path, priv->save_path) == 0 ? g_strdup(priv->loaded_hash) : NULL;

	/* record the new state now: a second save queued behind this one
	 * must compare against what this one writes */
	g_free(priv->path);
	priv->path = g_strdup(priv->save_path);
	g_free(priv->loaded_hash);
	priv->loaded_hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, text, -1);

	g_task_set_task_data(task, job, save_job_free);
	g_task_run_in_thread(task, save_thread);
}

/**
 * launch_config_save_finish:
 * @self: a #LaunchConfig
 * @result: the #GAsyncResult
 * @error: return location for a #GError
 *
 * Returns: %TRUE if the file was written
 */
gboolean
launch_config_save_finish(
	LaunchConfig  *self,
	GAsyncResult  *result,
	GError       **error
){
	g_return_val_if_fail(LAUNCH_IS_CONFIG(self), FALSE);
	g_return_val_if_fail(g_task_is_valid(result, self), FALSE);
	return g_task_propagate_boolean(G_TASK(result), error);
}

/**
 * launch_config_expand_path:
 * @path: (nullable): a path from the configuration
 *
 * Expands a leading `~/` (or a lone `~`) to the home directory.
 *
 * Returns: (transfer full) (nullable): the expanded path
 */
gchar *
launch_config_expand_path(
	const gchar *path
){
	if (path == NULL)
		return NULL;
	if (g_strcmp0(path, "~") == 0)
		return g_strdup(g_get_home_dir());
	if (g_str_has_prefix(path, "~/"))
		return g_build_filename(g_get_home_dir(), path + 2, NULL);
	return g_strdup(path);
}
