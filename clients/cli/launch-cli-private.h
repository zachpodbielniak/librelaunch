/* launch-cli-private.h - the CLI frontend's shared state and helpers
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Private to clients/cli/.  The CLI is presentation only: every verb
 * reads or writes through LaunchLibrary and LaunchService.
 */

#ifndef LAUNCH_CLI_PRIVATE_H
#define LAUNCH_CLI_PRIVATE_H

#include <librelaunch.h>
#include <json-glib/json-glib.h>

G_BEGIN_DECLS

/* exit statuses shared with librelaunchctl */
#define CLI_OK        (0)
#define CLI_ERROR     (1)
#define CLI_USAGE     (2)
#define CLI_NOT_FOUND (3)
#define CLI_CONFLICT  (4)

typedef enum
{
	CLI_FORMAT_TABLE,
	CLI_FORMAT_TSV,
	CLI_FORMAT_FZF,
	CLI_FORMAT_JSON,
	CLI_FORMAT_YAML,
	CLI_FORMAT_CSV
} CliFormat;

typedef struct
{
	LaunchApp     *app;
	LaunchConfig  *config;
	LaunchLibrary *library;
	LaunchService *service;
	const gchar   *program;   /* argv[0], for messages and fzf previews */
} CliContext;

typedef gint (*CliVerbFunc)(CliContext *cli, gint argc, gchar **argv);

typedef struct
{
	const gchar *name;
	const gchar *args;        /* parameter string for --help */
	const gchar *summary;
	CliVerbFunc  func;
} CliVerb;

/* the verb table, NULL-terminated (launch-cli-verbs.c) */
extern const CliVerb launch_cli_verbs[];

/* -- helpers (launch-cli.c) -- */

gint
cli_report(
	GError *error
);

gboolean
cli_parse(
	const CliVerb  *verb,
	GOptionEntry   *entries,
	const gchar    *description,
	gint           *argc,
	gchar        ***argv
);

gboolean
cli_parse_format(
	const gchar *text,
	CliFormat   *format,
	gboolean     allow_fzf
);

LaunchItem *
cli_lookup(
	CliContext  *cli,
	const gchar *what,
	gint        *status
);

JsonNode *
cli_item_to_json(
	CliContext *cli,
	LaunchItem *item
);

void
cli_print_items(
	CliContext *cli,
	GListModel *items,
	CliFormat   format
);

void
cli_print_json(
	JsonNode *node
);

void
cli_print_yaml(
	JsonNode *node
);

gchar *
cli_format_duration(
	gint64 seconds
);

gchar *
cli_format_time(
	gint64 seconds
);

const CliVerb *
cli_find_verb(
	const gchar *name
);

/* -- the media verb (launch-cli-media.c) -- */
gint
cli_verb_media(
	CliContext  *cli,
	gint         argc,
	gchar      **argv
);

G_END_DECLS

#endif /* LAUNCH_CLI_PRIVATE_H */
