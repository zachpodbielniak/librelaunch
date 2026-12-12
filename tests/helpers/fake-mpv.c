/* fake-mpv.c - a stand-in for mpv that plays a script over JSON IPC
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Test-only.  Run as `mpv` (a symlink named mpv), it does what librelaunch
 * expects of mpv's IPC and nothing else:
 *
 * - writes its arguments to $FAKE_MPV_LOG, one per line ("arg: ..."), and
 *   the option file of --include: its mode ("include-mode: 600") and lines
 *   ("include: ...");
 * - listens on --input-ipc-server=PATH and accepts one client;
 * - answers the client's four observe_property commands;
 * - plays $FAKE_MPV_SCRIPT, steps separated by ';':
 *     file N    playlist-pos becomes N
 *     pos S     time-pos becomes S seconds
 *     dur S     duration becomes S seconds
 *     pause     pause becomes true      resume   pause becomes false
 *     seek      a "seek" event          wait MS  sleeps
 *     end       exits (as mpv does at the end of its playlist)
 * - logs every command the client sends ("cmd: ...").
 *
 * Without --input-ipc-server it only logs its arguments and exits 0.
 */

#include <string.h>
#include <stdio.h>
#include <gio/gio.h>
#include <gio/gunixsocketaddress.h>
#include <glib/gstdio.h>

static FILE *log_file;

static void
log_line(
	const gchar *kind,
	const gchar *text
){
	if (log_file == NULL)
		return;
	fprintf(log_file, "%s: %s\n", kind, text);
	fflush(log_file);
}

/* logs what the client sent so far (non-blocking) */
static void
drain(
	GSocket *client
){
	gchar buffer[4096];
	gssize got;

	g_socket_set_blocking(client, FALSE);
	while ((got = g_socket_receive(client, buffer, sizeof(buffer) - 1, NULL, NULL)) > 0)
	{
		g_auto(GStrv) lines = NULL;
		guint i;

		buffer[got] = '\0';
		lines = g_strsplit(buffer, "\n", -1);
		for (i = 0; lines[i] != NULL; i++)
			if (*lines[i] != '\0')
				log_line("cmd", lines[i]);
	}
	g_socket_set_blocking(client, TRUE);
}

static void
send_line(
	GSocket     *client,
	const gchar *line
){
	g_autofree gchar *text = g_strconcat(line, "\n", NULL);

	g_socket_send(client, text, strlen(text), NULL, NULL);
}

/* reads until @n observe_property commands arrived (answering each) */
static gboolean
await_observers(
	GSocket *client,
	guint    n
){
	g_autoptr(GString) pending = g_string_new(NULL);
	guint seen = 0;

	g_socket_set_timeout(client, 10);
	while (seen < n)
	{
		gchar buffer[1024];
		gssize got = g_socket_receive(client, buffer, sizeof(buffer), NULL, NULL);
		gchar *newline;

		if (got <= 0)
			return FALSE;
		g_string_append_len(pending, buffer, got);
		while ((newline = strchr(pending->str, '\n')) != NULL)
		{
			g_autofree gchar *line = g_strndup(pending->str, (gsize)(newline - pending->str));

			g_string_erase(pending, 0, newline - pending->str + 1);
			log_line("cmd", line);
			if (strstr(line, "observe_property") != NULL)
				seen++;
			send_line(client, "{\"request_id\":0,\"error\":\"success\"}");
		}
	}
	g_socket_set_timeout(client, 0);
	return TRUE;
}

static void
property(
	GSocket     *client,
	const gchar *name,
	const gchar *value
){
	g_autofree gchar *line = g_strdup_printf("{\"event\":\"property-change\",\"id\":1,\"name\":\"%s\",\"data\":%s}",
	                                         name, value);

	send_line(client, line);
}

static void
play(
	GSocket     *client,
	const gchar *script
){
	g_auto(GStrv) steps = g_strsplit(script != NULL ? script : "", ";", -1);
	guint i;

	for (i = 0; steps[i] != NULL; i++)
	{
		g_auto(GStrv) words = g_strsplit(g_strstrip(steps[i]), " ", 2);

		if (words[0] == NULL || *words[0] == '\0')
			continue;
		if (g_strcmp0(words[0], "file") == 0)
			property(client, "playlist-pos", words[1]);
		else if (g_strcmp0(words[0], "pos") == 0)
			property(client, "time-pos", words[1]);
		else if (g_strcmp0(words[0], "dur") == 0)
			property(client, "duration", words[1]);
		else if (g_strcmp0(words[0], "pause") == 0)
			property(client, "pause", "true");
		else if (g_strcmp0(words[0], "resume") == 0)
			property(client, "pause", "false");
		else if (g_strcmp0(words[0], "seek") == 0)
			send_line(client, "{\"event\":\"seek\"}");
		else if (g_strcmp0(words[0], "wait") == 0)
			g_usleep((gulong)g_ascii_strtoull(words[1], NULL, 10) * 1000);
		else if (g_strcmp0(words[0], "end") == 0)
			break;
		/* the client reads in order; a pause keeps the steps apart in time */
		g_usleep(40 * 1000);
		drain(client);
	}
	g_usleep(100 * 1000);
	drain(client);
}

int
main(
	int    argc,
	char **argv
){
	g_autoptr(GSocket) listener = NULL;
	g_autoptr(GSocket) client = NULL;
	g_autoptr(GSocketAddress) address = NULL;
	const gchar *ipc = NULL;
	const gchar *log_path = g_getenv("FAKE_MPV_LOG");
	gint i;

	if (log_path != NULL)
		log_file = fopen(log_path, "a");
	for (i = 1; i < argc; i++)
	{
		log_line("arg", argv[i]);
		if (g_str_has_prefix(argv[i], "--include="))
		{
			const gchar *path = argv[i] + strlen("--include=");
			g_autofree gchar *text = NULL;
			g_autofree gchar *mode = NULL;
			GStatBuf st;

			if (g_stat(path, &st) == 0)
			{
				mode = g_strdup_printf("%o", (guint)(st.st_mode & 0777));
				log_line("include-mode", mode);
			}
			if (g_file_get_contents(path, &text, NULL, NULL))
			{
				g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
				guint l;

				for (l = 0; lines[l] != NULL; l++)
					if (*lines[l] != '\0')
						log_line("include", lines[l]);
			}
		}
		if (g_str_has_prefix(argv[i], "--input-ipc-server="))
			ipc = argv[i] + strlen("--input-ipc-server=");
	}
	if (ipc == NULL)
		return 0;

	listener = g_socket_new(G_SOCKET_FAMILY_UNIX, G_SOCKET_TYPE_STREAM, G_SOCKET_PROTOCOL_DEFAULT, NULL);
	address = g_unix_socket_address_new(ipc);
	g_unlink(ipc);
	if (listener == NULL || !g_socket_bind(listener, address, TRUE, NULL) || !g_socket_listen(listener, NULL))
		return 2;
	g_socket_set_timeout(listener, 10);
	client = g_socket_accept(listener, NULL, NULL);
	if (client == NULL)
		return 3;
	log_line("event", "connected");
	if (await_observers(client, 4))
		play(client, g_getenv("FAKE_MPV_SCRIPT"));
	g_socket_close(client, NULL);
	g_socket_close(listener, NULL);
	g_unlink(ipc);
	log_line("event", "exit");
	if (log_file != NULL)
		fclose(log_file);
	return 0;
}
