/* launch-genconfig.c - render the generated configuration files
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * `make config-files` runs this to write data/default-config.yaml,
 * data/default-config.c and docs/configuration/options.org from the option
 * schema.  The /config/no-drift test compares the checked-in files with
 * the same renderers, so they cannot silently fall behind the schema.
 */

#include <stdlib.h>
#include "librelaunch.h"

static gchar *opt_yaml = NULL;
static gchar *opt_c = NULL;
static gchar *opt_org = NULL;

static GOptionEntry entries[] = {
	{ "yaml", 0, 0, G_OPTION_ARG_FILENAME, &opt_yaml, "Write the default YAML configuration to FILE", "FILE" },
	{ "c", 0, 0, G_OPTION_ARG_FILENAME, &opt_c, "Write the C configuration template to FILE", "FILE" },
	{ "org", 0, 0, G_OPTION_ARG_FILENAME, &opt_org, "Write the options reference to FILE", "FILE" },
	{ NULL }
};

/* writes @text to @path unless @path is NULL; exits on failure */
static void
write_file(
	const gchar *path,
	gchar       *text
){
	g_autoptr(GError) error = NULL;

	if (path != NULL && !g_file_set_contents(path, text, -1, &error))
	{
		g_printerr("launch-genconfig: %s\n", error->message);
		exit(EXIT_FAILURE);
	}
	g_free(text);
}

gint
main(
	gint    argc,
	gchar **argv
){
	g_autoptr(GOptionContext) context = NULL;
	g_autoptr(GError) error = NULL;

	context = g_option_context_new(NULL);
	g_option_context_set_summary(context, "Render librelaunch's generated configuration files from its schema.");
	g_option_context_set_description(context,
		"Example:\n"
		"  launch-genconfig --yaml data/default-config.yaml --c data/default-config.c \\\n"
		"                   --org docs/configuration/options.org\n"
		"\n"
		"License: AGPL-3.0-or-later");
	g_option_context_add_main_entries(context, entries, NULL);
	if (!g_option_context_parse(context, &argc, &argv, &error))
	{
		g_printerr("launch-genconfig: %s\n", error->message);
		return 2;
	}
	write_file(opt_yaml, launch_config_schema_render_yaml());
	write_file(opt_c, launch_config_schema_render_c());
	write_file(opt_org, launch_config_schema_render_org());
	return EXIT_SUCCESS;
}
