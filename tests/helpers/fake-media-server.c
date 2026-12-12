/* fake-media-server.c - the test servers, run around a command
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * For the screenshot demo (`make screenshots`): starts the fake Jellyfin,
 * Plex and plex.tv servers of media-fakes.h on 127.0.0.1:$FAKE_MEDIA_PORT,
 * runs COMMAND with $LAUNCH_INFO_BASE_URL and $FAKE_MEDIA_BASE set, and
 * stops when it exits (with its exit status).  Nothing listens beyond the
 * loopback address; every title it serves is invented.
 *
 * Usage: FAKE_MEDIA_PORT=47826 fake-media-server COMMAND [ARGS...]
 */

#include "media-fakes.h"

int
main(
	int    argc,
	char **argv
){
	g_autoptr(GError) error = NULL;
	gint status = 1;

	if (argc < 2)
	{
		g_printerr("usage: FAKE_MEDIA_PORT=PORT fake-media-server COMMAND [ARGS...]\n");
		return 2;
	}
	g_setenv("GIO_USE_PROXY_RESOLVER", "dummy", TRUE);
	fakes_start();
	g_setenv("FAKE_MEDIA_BASE", fake.base, TRUE);
	if (!g_spawn_sync(NULL, argv + 1, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_CHILD_INHERITS_STDIN, NULL, NULL, NULL, NULL,
	                  &status, &error))
	{
		g_printerr("fake-media-server: %s\n", error->message);
		status = 127 << 8;
	}
	fakes_stop();
	return g_spawn_check_wait_status(status, NULL) ? 0 : (WIFEXITED(status) ? WEXITSTATUS(status) : 1);
}
