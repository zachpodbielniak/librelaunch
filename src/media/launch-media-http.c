/* launch-media-http.c - the HTTP and JSON helpers the backends share
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Media servers answer with status codes that matter (401 for a token
 * that stopped working, 503 while Plex is starting), so these helpers
 * look at the status before the body, unlike launch_http_request().
 * Everything here is synchronous and thread-safe: the manager calls the
 * backends from worker threads, each with its own session.
 */

#include <string.h>
#include "media/launch-media-private.h"

#define MEDIA_HTTP_TIMEOUT   (20)
#define MEDIA_HTTP_RETRIES   (3)
#define MEDIA_HTTP_MAX_WAIT  (30)
#define MEDIA_HTTP_MAX_BYTES (64 * 1024 * 1024)

/* "media-<id>": the secret-store name of a server's token */
gchar *
launch_media_secret_name(
	const gchar *server_id
){
	return g_strdup_printf("media-%s", server_id);
}

/* a synchronous session for one server; insecure only when asked */
SoupSession *
launch_media_http_session(
	const LaunchMediaServer *server
){
	g_autofree gchar *agent = g_strdup_printf("librelaunch/%s", launch_get_version_string());
	SoupSession *session;

	session = soup_session_new_with_options("user-agent", agent, "timeout", MEDIA_HTTP_TIMEOUT, "idle-timeout", 30,
	                                        NULL);
	if (server != NULL && !server->verify_tls)
		g_object_set_data(G_OBJECT(session), LAUNCH_HTTP_INSECURE, GINT_TO_POINTER(1));
	return session;
}

/* SoupMessage::accept-certificate on an insecure session */
static gboolean
accept_any(
	SoupMessage          *message,
	GTlsCertificate      *certificate,
	GTlsCertificateFlags  errors,
	gpointer              user_data
){
	(void)message;
	(void)certificate;
	(void)errors;
	(void)user_data;
	return TRUE;
}

/* the first line of a body, for error messages (bodies can be HTML) */
static gchar *
body_excerpt(
	GBytes *bytes
){
	gsize size;
	const gchar *data;
	g_autofree gchar *text = NULL;
	gchar *newline;

	if (bytes == NULL)
		return g_strdup("");
	data = g_bytes_get_data(bytes, &size);
	if (data == NULL || size == 0)
		return g_strdup("");
	text = g_strndup(data, MIN(size, 200));
	if (!g_utf8_validate(text, -1, NULL))
		return g_strdup("");
	newline = strchr(text, '\n');
	if (newline != NULL)
		*newline = '\0';
	return g_strdup(g_strstrip(text));
}

/* sleeps @seconds unless cancelled first; FALSE when cancelled */
static gboolean
wait_cancellable(
	gint           seconds,
	GCancellable  *cancellable
){
	gint i;

	for (i = 0; i < seconds * 10; i++)
	{
		if (g_cancellable_is_cancelled(cancellable))
			return FALSE;
		g_usleep(G_USEC_PER_SEC / 10);
	}
	return TRUE;
}

gboolean
launch_media_http_call(
	SoupSession           *session,
	const gchar           *method,
	const gchar           *url,
	const gchar * const   *headers,
	const gchar           *body,
	JsonNode             **json,
	SoupMessageHeaders   **response_headers,
	GCancellable          *cancellable,
	GError               **error
){
	guint attempt;

	if (json != NULL)
		*json = NULL;
	if (response_headers != NULL)
		*response_headers = NULL;

	for (attempt = 0; ; attempt++)
	{
		g_autoptr(SoupMessage) message = NULL;
		g_autoptr(GBytes) bytes = NULL;
		g_autoptr(GError) local = NULL;
		g_autofree gchar *excerpt = NULL;
		SoupMessageHeaders *request_headers;
		const gchar *retry_after;
		guint status;
		guint i;

		message = soup_message_new(method, url);
		if (message == NULL)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "not a valid URL: %s", url);
			return FALSE;
		}
		if (g_object_get_data(G_OBJECT(session), LAUNCH_HTTP_INSECURE) != NULL)
			g_signal_connect(message, "accept-certificate", G_CALLBACK(accept_any), NULL);

		/* every server speaks JSON when asked (Plex defaults to XML) */
		request_headers = soup_message_get_request_headers(message);
		soup_message_headers_replace(request_headers, "Accept", "application/json");
		for (i = 0; headers != NULL && headers[i] != NULL; i++)
		{
			g_auto(GStrv) pair = g_strsplit(headers[i], ":", 2);

			if (pair[0] != NULL && pair[1] != NULL)
				soup_message_headers_replace(request_headers, g_strstrip(pair[0]), g_strstrip(pair[1]));
		}
		if (body != NULL)
		{
			g_autoptr(GBytes) payload = g_bytes_new(body, strlen(body));

			soup_message_set_request_body_from_bytes(message, "application/json", payload);
		}

		bytes = soup_session_send_and_read(session, message, cancellable, &local);
		if (bytes == NULL)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NETWORK, "%s: %s", url, local->message);
			return FALSE;
		}
		status = soup_message_get_status(message);

		/* starting up or migrating: wait as told, a few times */
		retry_after = soup_message_headers_get_one(soup_message_get_response_headers(message), "Retry-After");
		if (status == SOUP_STATUS_SERVICE_UNAVAILABLE && attempt + 1 < MEDIA_HTTP_RETRIES)
		{
			gint wait = retry_after != NULL ? (gint)g_ascii_strtoll(retry_after, NULL, 10) : 2;

			if (wait < 1)
				wait = 1;
			if (wait <= MEDIA_HTTP_MAX_WAIT)
			{
				if (!wait_cancellable(wait, cancellable))
				{
					g_set_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED, "cancelled");
					return FALSE;
				}
				continue;
			}
		}

		excerpt = body_excerpt(bytes);
		if (status == SOUP_STATUS_UNAUTHORIZED || status == SOUP_STATUS_FORBIDDEN)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_AUTH, "%s refused the credentials (HTTP %u)%s%s; sign in again",
			            url, status, *excerpt != '\0' ? ": " : "", excerpt);
			return FALSE;
		}
		if (status == SOUP_STATUS_NOT_FOUND)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "%s: not found", url);
			return FALSE;
		}
		if (status < 200 || status >= 300)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NETWORK, "%s: HTTP %u %s%s%s", url, status,
			            soup_message_get_reason_phrase(message) != NULL ? soup_message_get_reason_phrase(message) : "",
			            *excerpt != '\0' ? ": " : "", excerpt);
			return FALSE;
		}
		if (g_bytes_get_size(bytes) > MEDIA_HTTP_MAX_BYTES)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NETWORK, "%s: larger than %d MiB", url,
			            MEDIA_HTTP_MAX_BYTES / (1024 * 1024));
			return FALSE;
		}
		if (response_headers != NULL)
			*response_headers = soup_message_headers_ref(soup_message_get_response_headers(message));

		/* an empty answer (204) is success without a body */
		if (json != NULL && g_bytes_get_size(bytes) > 0)
		{
			g_autoptr(JsonParser) parser = json_parser_new();
			gsize size;
			const gchar *data = g_bytes_get_data(bytes, &size);

			if (!json_parser_load_from_data(parser, data, (gssize)size, &local))
			{
				if (response_headers != NULL)
					g_clear_pointer(response_headers, soup_message_headers_unref);
				g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NETWORK, "%s: not JSON: %s", url, local->message);
				return FALSE;
			}
			*json = json_node_copy(json_parser_get_root(parser));
		}
		return TRUE;
	}
}

JsonNode *
launch_media_http_get(
	SoupSession          *session,
	const gchar          *url,
	const gchar * const  *headers,
	GCancellable         *cancellable,
	GError              **error
){
	JsonNode *json;

	if (!launch_media_http_call(session, "GET", url, headers, NULL, &json, NULL, cancellable, error))
		return NULL;
	if (json == NULL)
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NETWORK, "%s: empty answer", url);
	return json;
}

/* -- JSON --------------------------------------------------------------------- */

const gchar *
launch_media_json_string(
	JsonObject  *object,
	const gchar *member
){
	JsonNode *node;

	if (object == NULL || !json_object_has_member(object, member))
		return NULL;
	node = json_object_get_member(object, member);
	if (node == NULL || JSON_NODE_TYPE(node) != JSON_NODE_VALUE || json_node_get_value_type(node) != G_TYPE_STRING)
		return NULL;
	return json_node_get_string(node);
}

gint64
launch_media_json_int(
	JsonObject  *object,
	const gchar *member
){
	JsonNode *node;
	GType type;

	if (object == NULL || !json_object_has_member(object, member))
		return 0;
	node = json_object_get_member(object, member);
	if (node == NULL || JSON_NODE_TYPE(node) != JSON_NODE_VALUE)
		return 0;
	type = json_node_get_value_type(node);
	if (type == G_TYPE_INT64)
		return json_node_get_int(node);
	if (type == G_TYPE_DOUBLE)
		return (gint64)json_node_get_double(node);
	if (type == G_TYPE_BOOLEAN)
		return json_node_get_boolean(node) ? 1 : 0;
	/* Plex sends some numbers as strings ("ratingKey", "index") */
	if (type == G_TYPE_STRING)
		return g_ascii_strtoll(json_node_get_string(node), NULL, 10);
	return 0;
}

gboolean
launch_media_json_bool(
	JsonObject  *object,
	const gchar *member
){
	JsonNode *node;

	if (object == NULL || !json_object_has_member(object, member))
		return FALSE;
	node = json_object_get_member(object, member);
	if (node == NULL || JSON_NODE_TYPE(node) != JSON_NODE_VALUE)
		return FALSE;
	if (json_node_get_value_type(node) == G_TYPE_BOOLEAN)
		return json_node_get_boolean(node);
	return launch_media_json_int(object, member) != 0;
}

gint64
launch_media_parse_date(
	const gchar *iso
){
	g_autoptr(GDateTime) date = NULL;
	g_autoptr(GTimeZone) utc = NULL;

	if (iso == NULL || *iso == '\0')
		return 0;
	utc = g_time_zone_new_utc();
	date = g_date_time_new_from_iso8601(iso, utc);
	return date != NULL ? g_date_time_to_unix(date) : 0;
}

gchar *
launch_media_random_hex(
	guint digits
){
	GString *out = g_string_sized_new(digits);
	guint i;

	for (i = 0; i < digits; i++)
		g_string_append_c(out, "0123456789abcdef"[g_random_int_range(0, 16)]);
	return g_string_free(out, FALSE);
}
