/* launch-config-schema.h - the single source of truth for every option
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_CONFIG_SCHEMA_H
#define LAUNCH_CONFIG_SCHEMA_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <glib-object.h>

G_BEGIN_DECLS

/**
 * LaunchConfigType:
 * @LAUNCH_CONFIG_TYPE_SECTION: a mapping that groups options
 * @LAUNCH_CONFIG_TYPE_BOOLEAN: `true` or `false` (a #gboolean member)
 * @LAUNCH_CONFIG_TYPE_INT: an integer within the option's bounds (a #gint
 *   member)
 * @LAUNCH_CONFIG_TYPE_STRING: free text (a `gchar *` member)
 * @LAUNCH_CONFIG_TYPE_ENUM: one of the option's choices (a `gchar *`
 *   member holding the choice)
 * @LAUNCH_CONFIG_TYPE_STRING_LIST: a list of strings (a #GStrv member,
 *   never %NULL)
 *
 * The kind of a configuration option.  Append-only.
 */
typedef enum
{
	LAUNCH_CONFIG_TYPE_SECTION,
	LAUNCH_CONFIG_TYPE_BOOLEAN,
	LAUNCH_CONFIG_TYPE_INT,
	LAUNCH_CONFIG_TYPE_STRING,
	LAUNCH_CONFIG_TYPE_ENUM,
	LAUNCH_CONFIG_TYPE_STRING_LIST
} LaunchConfigType;

/**
 * LaunchConfigFlags:
 * @LAUNCH_CONFIG_FLAG_NONE: no flags
 * @LAUNCH_CONFIG_FLAG_RESTART: a change takes effect after a restart
 * @LAUNCH_CONFIG_FLAG_SECURITY: a change widens what runs or what is
 *   trusted; a frontend asks for confirmation before setting it
 * @LAUNCH_CONFIG_FLAG_PATH: the value is a path; `~/` is expanded when it
 *   is used
 *
 * Properties of an option.  Append-only.
 */
typedef enum /*< flags >*/
{
	LAUNCH_CONFIG_FLAG_NONE     = 0,
	LAUNCH_CONFIG_FLAG_RESTART  = 1 << 0,
	LAUNCH_CONFIG_FLAG_SECURITY = 1 << 1,
	LAUNCH_CONFIG_FLAG_PATH     = 1 << 2
} LaunchConfigFlags;

/**
 * LaunchConfigOption:
 * @key: the dotted key ("ui.theme")
 * @type: the option's #LaunchConfigType
 * @flags: #LaunchConfigFlags
 * @offset: byte offset of the member inside #LaunchConfig, or -1 for a
 *   section
 * @default_value: the default as text; for lists the elements separated
 *   by commas, "" for an empty list
 * @choices: (nullable): for enums the choices separated by '|'
 * @min: lower bound of an integer option
 * @max: upper bound of an integer option
 * @doc: documentation, one or more lines; becomes the YAML comment, the
 *   C template comment and the reference text
 *
 * One row of the schema.  Rows are static data owned by the library.
 */
typedef struct
{
	const gchar       *key;
	LaunchConfigType   type;
	LaunchConfigFlags  flags;
	gssize             offset;
	const gchar       *default_value;
	const gchar       *choices;
	gint               min;
	gint               max;
	const gchar       *doc;
} LaunchConfigOption;

#define LAUNCH_TYPE_CONFIG_TYPE (launch_config_type_get_type ())
GType
launch_config_type_get_type(
	void
) G_GNUC_CONST;

#define LAUNCH_TYPE_CONFIG_FLAGS (launch_config_flags_get_type ())
GType
launch_config_flags_get_type(
	void
) G_GNUC_CONST;

const LaunchConfigOption *
launch_config_schema_get_options(
	guint *n_options
);

const LaunchConfigOption *
launch_config_schema_lookup(
	const gchar *key
);

gchar **
launch_config_schema_list_keys(
	void
);

gboolean
launch_config_option_validate(
	const LaunchConfigOption  *option,
	const gchar               *text,
	GError                   **error
);

gchar *
launch_config_schema_render_yaml(
	void
);

gchar *
launch_config_schema_render_c(
	void
);

gchar *
launch_config_schema_render_org(
	void
);

G_END_DECLS

#endif /* LAUNCH_CONFIG_SCHEMA_H */
