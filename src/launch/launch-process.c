/* launch-process.c - finding processes a launcher started indirectly
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include <signal.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include "librelaunch.h"

/**
 * launch_process_get_cmdline:
 * @pid: a process id
 *
 * The process's command line with its arguments joined by spaces, as
 * /proc/PID/cmdline holds it.
 *
 * Returns: (transfer full) (nullable): the command line, or %NULL when the
 *   process is gone or unreadable
 */
gchar *
launch_process_get_cmdline(
	gint pid
){
	g_autofree gchar *path = NULL;
	gchar *contents;
	gsize length;
	gsize i;

	path = g_strdup_printf("/proc/%d/cmdline", pid);
	if (!g_file_get_contents(path, &contents, &length, NULL))
		return NULL;
	/* arguments are NUL separated; the last NUL ends the string */
	for (i = 0; i + 1 < length; i++)
	{
		if (contents[i] == '\0')
			contents[i] = ' ';
	}
	return contents;
}

/**
 * launch_process_find:
 * @pattern: text the command line must contain ("AppId=620")
 *
 * Every process of this user whose command line contains @pattern,
 * except this process.
 *
 * Returns: (transfer full) (element-type gint): the matching pids
 */
GArray *
launch_process_find(
	const gchar *pattern
){
	g_autoptr(GDir) proc = NULL;
	GArray *pids;
	const gchar *name;
	gint self;

	pids = g_array_new(FALSE, FALSE, sizeof(gint));
	g_return_val_if_fail(pattern != NULL && *pattern != '\0', pids);
	proc = g_dir_open("/proc", 0, NULL);
	if (proc == NULL)
		return pids;
	self = (gint)getpid();
	while ((name = g_dir_read_name(proc)) != NULL)
	{
		g_autofree gchar *cmdline = NULL;
		g_autofree gchar *status_path = NULL;
		gchar *end;
		gint64 pid;
		struct stat st;

		pid = g_ascii_strtoll(name, &end, 10);
		if (*end != '\0' || pid <= 0 || pid == self)
			continue;
		/* only our own processes */
		status_path = g_strdup_printf("/proc/%s", name);
		if (stat(status_path, &st) != 0 || st.st_uid != getuid())
			continue;
		cmdline = launch_process_get_cmdline((gint)pid);
		if (cmdline != NULL && strstr(cmdline, pattern) != NULL)
		{
			gint value = (gint)pid;

			g_array_append_val(pids, value);
		}
	}
	return pids;
}

/**
 * launch_process_signal_all:
 * @pids: (element-type gint): process ids
 * @signum: the signal
 *
 * Returns: how many processes were signalled
 */
guint
launch_process_signal_all(
	GArray *pids,
	gint    signum
){
	guint sent;
	guint i;

	sent = 0;
	for (i = 0; pids != NULL && i < pids->len; i++)
	{
		if (kill(g_array_index(pids, gint, i), signum) == 0)
			sent++;
	}
	return sent;
}
