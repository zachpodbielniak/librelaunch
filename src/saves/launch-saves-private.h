/* launch-saves-private.h - the save-game engine's internals
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Not installed.  The manifest reader, path resolution and the archive
 * writer/reader are pure (no library or main-loop access), so they run on
 * worker threads.
 */

#ifndef LAUNCH_SAVES_PRIVATE_H
#define LAUNCH_SAVES_PRIVATE_H

#include "librelaunch.h"

G_BEGIN_DECLS

/* the operating systems a manifest rule is for (none set: any) */
typedef enum
{
	SAVE_OS_ANY     = 0,
	SAVE_OS_LINUX   = 1 << 0,
	SAVE_OS_WINDOWS = 1 << 1,
	SAVE_OS_MAC     = 1 << 2
} SaveOs;

/* one "files" entry of a manifest game */
typedef struct
{
	gchar   *pattern;   /* "<winAppData>/Game/Saves" (globs allowed) */
	gboolean save;      /* tagged save */
	gboolean config;    /* tagged config */
	guint    os;        /* SaveOs flags; 0 = any */
} SaveRule;

/* the part of a manifest game librelaunch uses */
typedef struct
{
	gchar     *name;
	gint64     steam_id;
	GPtrArray *rules;          /* SaveRule */
	gchar    **install_dirs;   /* installDir names */
} SaveGame;

void
launch_save_game_free(
	SaveGame *game
);

/* what to look for: a title (normalised by the reader) and a Steam id */
typedef struct
{
	gchar  *title;
	gint64  steam_id;
} SaveWanted;

/*
 * launch_save_manifest_find:
 *
 * Streams the Ludusavi manifest at @path and returns, for each element of
 * @wanted (SaveWanted), the SaveGame that matches it by Steam id first,
 * then by normalised title, or NULL: a GPtrArray of the same length.
 */
GPtrArray *
launch_save_manifest_find(
	const gchar  *path,
	GPtrArray    *wanted,
	GError      **error
);

/* where an item's paths resolve */
typedef struct
{
	gchar *home;
	gchar *xdg_data;
	gchar *xdg_config;
	gchar *user_name;
	gchar *root;        /* <root>: the store's library folder */
	gchar *game;        /* <game>: the install folder name */
	gchar *base;        /* <base>: the full install directory */
	gchar *prefix;      /* a Wine prefix for Windows paths, or NULL */
	gchar *prefix_user; /* the user name inside it */
} SaveContext;

void
launch_save_context_clear(
	SaveContext *context
);

/*
 * launch_save_expand:
 *
 * The existing files and directories a manifest rule (or a user path)
 * names in @context: placeholders replaced, `*`, `?` and `**` globbed.
 * With @windows the path is a Windows one: <home> and the win*
 * placeholders are inside @context's Wine prefix, and names match without
 * regard to case.  Rules that need what @context lacks (a Windows path
 * without a prefix, <base> without an install directory) give nothing.
 */
void
launch_save_expand(
	const gchar       *pattern,
	const SaveContext *context,
	gboolean           windows,
	GPtrArray         *out
);

/* drops duplicates and paths inside another path of @paths */
void
launch_save_paths_normalize(
	GPtrArray *paths
);

/* sha256 of every file under @paths: path, size, modification and change times */
gchar *
launch_save_fingerprint(
	GPtrArray *paths,
	guint     *n_files
);

/* -- archives -- */

gboolean
launch_save_archive_write(
	const gchar  *archive,
	const gchar  *format,
	gint          level,
	const gchar  *item_id,
	const gchar  *title,
	GPtrArray    *paths,
	guint        *n_files,
	GError      **error
);

gboolean
launch_save_archive_restore(
	const gchar  *archive,
	gboolean      dry_run,
	GPtrArray    *restored,
	GError      **error
);

const gchar *
launch_save_format_extension(
	const gchar *format
);

G_END_DECLS

#endif /* LAUNCH_SAVES_PRIVATE_H */
