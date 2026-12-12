/* launch-log.c - logging.level and logging.file
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * One structured-log writer for the process: messages less severe than
 * `logging.level` are dropped (G_MESSAGES_DEBUG still shows debug output
 * for the domains it names), the rest go to stderr as GLib formats them
 * and, with `logging.file`, are appended to that file (mode 0600) with a
 * timestamp.  Changing either option applies at once.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <glib/gstdio.h>

#include "librelaunch.h"

static GMutex          log_lock;
static GLogLevelFlags  log_threshold = G_LOG_LEVEL_WARNING;
static FILE           *log_file = NULL;
static gchar          *log_path = NULL;

/**
 * launch_log_level_from_name:
 * @name: error, warning, message, info or debug
 *
 * Returns: the least severe #GLogLevelFlags shown; warning for an unknown
 *   name
 */
GLogLevelFlags
launch_log_level_from_name(
	const gchar *name
){
	if (g_strcmp0(name, "error") == 0)
		return G_LOG_LEVEL_CRITICAL;
	if (g_strcmp0(name, "message") == 0)
		return G_LOG_LEVEL_MESSAGE;
	if (g_strcmp0(name, "info") == 0)
		return G_LOG_LEVEL_INFO;
	if (g_strcmp0(name, "debug") == 0)
		return G_LOG_LEVEL_DEBUG;
	return G_LOG_LEVEL_WARNING;
}

/* GLib's levels are bits, most severe lowest */
static gboolean
severe_enough(
	GLogLevelFlags level
){
	GLogLevelFlags bit = level & G_LOG_LEVEL_MASK;

	return bit != 0 && bit <= log_threshold;
}

static GLogWriterOutput
writer(
	GLogLevelFlags   level,
	const GLogField *fields,
	gsize            n_fields,
	gpointer         user_data
){
	g_autofree gchar *line = NULL;

	(void)user_data;
	/* debug output asked for with G_MESSAGES_DEBUG keeps GLib's own rules */
	if (!severe_enough(level) && !((level & G_LOG_LEVEL_DEBUG) && g_getenv("G_MESSAGES_DEBUG") != NULL))
		return G_LOG_WRITER_HANDLED;
	g_mutex_lock(&log_lock);
	if (log_file != NULL)
	{
		g_autoptr(GDateTime) now = g_date_time_new_now_local();
		g_autofree gchar *stamp = g_date_time_format_iso8601(now);

		line = g_log_writer_format_fields(level, fields, n_fields, FALSE);
		fprintf(log_file, "%s %s\n", stamp, line);
		fflush(log_file);
	}
	g_mutex_unlock(&log_lock);
	return g_log_writer_standard_streams(level, fields, n_fields, NULL);
}

static void
apply(
	LaunchConfig *config
){
	g_autofree gchar *path = NULL;

	g_mutex_lock(&log_lock);
	log_threshold = launch_log_level_from_name(config->logging.level);
	if (config->logging.file != NULL && *config->logging.file != '\0')
		path = launch_config_expand_path(config->logging.file);
	if (g_strcmp0(path, log_path) != 0)
	{
		if (log_file != NULL)
			fclose(log_file);
		log_file = NULL;
		g_free(log_path);
		log_path = g_steal_pointer(&path);
		if (log_path != NULL)
		{
			g_autofree gchar *dir = g_path_get_dirname(log_path);
			gint fd;

			g_mkdir_with_parents(dir, 0700);
			fd = g_open(log_path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
			log_file = fd >= 0 ? fdopen(fd, "a") : NULL;
			if (log_file == NULL)
			{
				g_mutex_unlock(&log_lock);
				g_printerr("librelaunch: cannot open the log file %s: %s\n", log_path, g_strerror(errno));
				return;
			}
		}
	}
	g_mutex_unlock(&log_lock);
}

static void
on_changed(
	LaunchConfig *config,
	const gchar  *key,
	gpointer      user_data
){
	(void)user_data;
	if (g_str_has_prefix(key, "logging."))
		apply(config);
}

/**
 * launch_log_setup:
 * @config: the configuration
 *
 * Installs the process's log writer for `logging.level` and
 * `logging.file`, following later changes.  Call once, early.
 */
void
launch_log_setup(
	LaunchConfig *config
){
	static gboolean installed = FALSE;

	g_return_if_fail(LAUNCH_IS_CONFIG(config));
	apply(config);
	g_signal_connect(config, "changed", G_CALLBACK(on_changed), NULL);
	if (!installed)
	{
		installed = TRUE;
		g_log_set_writer_func(writer, NULL, NULL);
	}
}
