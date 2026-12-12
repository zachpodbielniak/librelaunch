/* launch-http.c - the metadata sources' HTTP helpers
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include <string.h>

#include "info/launch-http-private.h"

/* a session for one worker thread: our User-Agent, bounded waits */
SoupSession *
launch_http_session_new(
	void
){
	g_autofree gchar *agent = g_strdup_printf("librelaunch/%s", launch_get_version_string());

	return soup_session_new_with_options("user-agent", agent, "timeout", 20, "idle-timeout", 30, NULL);
}

/*
 * The URL of @path at a source: @real_base + @path, or, when
 * $LAUNCH_INFO_BASE_URL is set, that + "/" + @source_id + @path.
 */
gchar *
launch_http_url(
	const gchar *source_id,
	const gchar *real_base,
	const gchar *path
){
	const gchar *override = g_getenv("LAUNCH_INFO_BASE_URL");

	if (override != NULL && *override != '\0')
		return g_strdup_printf("%s/%s%s", override, source_id, path);
	return g_strdup_printf("%s%s", real_base, path);
}

/* percent-escapes a path segment or query value */
gchar *
launch_http_escape(
	const gchar *text
){
	return g_uri_escape_string(text != NULL ? text : "", NULL, FALSE);
}

/* the handler of SoupMessage::accept-certificate on an insecure session */
static gboolean
accept_any_certificate(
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

/*
 * Sends a request and reads the whole body (at most LAUNCH_HTTP_MAX_BYTES).
 * 404 is LAUNCH_ERROR_NOT_FOUND; other failures LAUNCH_ERROR_NETWORK.
 */
GBytes *
launch_http_request(
	SoupSession          *session,
	const gchar          *method,
	const gchar          *url,
	const gchar * const  *headers,
	const gchar          *content_type,
	const gchar          *body,
	gchar               **response_type,
	GCancellable         *cancellable,
	GError              **error
){
	g_autoptr(SoupMessage) message = NULL;
	g_autoptr(GInputStream) stream = NULL;
	g_autoptr(GOutputStream) sink = NULL;
	g_autoptr(GError) local = NULL;
	SoupMessageHeaders *request_headers;
	guint status;
	gssize copied;
	guint i;

	if (response_type != NULL)
		*response_type = NULL;
	message = soup_message_new(method, url);
	if (message == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "not a valid URL: %s", url);
		return NULL;
	}
	/* a session marked insecure (a media server you trust with a
	 * self-signed certificate) accepts any certificate */
	if (g_object_get_data(G_OBJECT(session), LAUNCH_HTTP_INSECURE) != NULL)
		g_signal_connect(message, "accept-certificate", G_CALLBACK(accept_any_certificate), NULL);
	request_headers = soup_message_get_request_headers(message);
	for (i = 0; headers != NULL && headers[i] != NULL; i++)
	{
		g_auto(GStrv) pair = g_strsplit(headers[i], ":", 2);

		if (pair[0] != NULL && pair[1] != NULL)
			soup_message_headers_replace(request_headers, g_strstrip(pair[0]), g_strstrip(pair[1]));
	}
	if (body != NULL)
	{
		g_autoptr(GBytes) bytes = g_bytes_new(body, strlen(body));

		soup_message_set_request_body_from_bytes(message, content_type != NULL ? content_type : "text/plain", bytes);
	}
	stream = soup_session_send(session, message, cancellable, &local);
	if (stream == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NETWORK, "%s: %s", url, local->message);
		return NULL;
	}
	status = soup_message_get_status(message);
	if (status == SOUP_STATUS_NOT_FOUND)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "%s: not found", url);
		return NULL;
	}
	if (status < 200 || status >= 300)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NETWORK, "%s: HTTP %u %s", url, status,
		            soup_message_get_reason_phrase(message) != NULL ? soup_message_get_reason_phrase(message) : "");
		return NULL;
	}
	if (response_type != NULL)
		*response_type = g_strdup(soup_message_headers_get_content_type(soup_message_get_response_headers(message), NULL));

	/* read, refusing anything larger than the cap */
	sink = g_memory_output_stream_new_resizable();
	copied = 0;
	for (;;)
	{
		guint8 buffer[16384];
		gssize got = g_input_stream_read(stream, buffer, sizeof(buffer), cancellable, &local);

		if (got < 0)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NETWORK, "%s: %s", url, local->message);
			return NULL;
		}
		if (got == 0)
			break;
		copied += got;
		if (copied > LAUNCH_HTTP_MAX_BYTES)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NETWORK, "%s: larger than %d MiB", url,
			            LAUNCH_HTTP_MAX_BYTES / (1024 * 1024));
			return NULL;
		}
		if (!g_output_stream_write_all(sink, buffer, (gsize)got, NULL, cancellable, &local))
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "%s", local->message);
			return NULL;
		}
	}
	g_output_stream_close(sink, NULL, NULL);
	return g_memory_output_stream_steal_as_bytes(G_MEMORY_OUTPUT_STREAM(sink));
}

static JsonNode *
parse_json(
	GBytes       *bytes,
	const gchar  *url,
	GError      **error
){
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autoptr(GError) local = NULL;
	gsize size;
	const gchar *data = g_bytes_get_data(bytes, &size);

	if (!json_parser_load_from_data(parser, data, (gssize)size, &local))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NETWORK, "%s: not JSON: %s", url, local->message);
		return NULL;
	}
	return json_node_copy(json_parser_get_root(parser));
}

JsonNode *
launch_http_get_json(
	SoupSession          *session,
	const gchar          *url,
	const gchar * const  *headers,
	GCancellable         *cancellable,
	GError              **error
){
	g_autoptr(GBytes) bytes = launch_http_request(session, "GET", url, headers, NULL, NULL, NULL, cancellable, error);

	return bytes != NULL ? parse_json(bytes, url, error) : NULL;
}

JsonNode *
launch_http_post_json(
	SoupSession          *session,
	const gchar          *url,
	const gchar * const  *headers,
	const gchar          *content_type,
	const gchar          *body,
	GCancellable         *cancellable,
	GError              **error
){
	g_autoptr(GBytes) bytes = launch_http_request(session, "POST", url, headers, content_type, body, NULL,
	                                              cancellable, error);

	return bytes != NULL ? parse_json(bytes, url, error) : NULL;
}

/* whether @url answers a HEAD with success */
gboolean
launch_http_exists(
	SoupSession  *session,
	const gchar  *url,
	GCancellable *cancellable
){
	g_autoptr(SoupMessage) message = soup_message_new("HEAD", url);
	g_autoptr(GInputStream) stream = NULL;

	if (message == NULL)
		return FALSE;
	stream = soup_session_send(session, message, cancellable, NULL);
	return stream != NULL && SOUP_STATUS_IS_SUCCESSFUL(soup_message_get_status(message));
}

/* the node at "a/b/0/c" (numbers index arrays), or NULL */
JsonNode *
launch_json_member(
	JsonNode    *node,
	const gchar *path
){
	g_auto(GStrv) parts = g_strsplit(path, "/", -1);
	guint i;

	for (i = 0; parts[i] != NULL && node != NULL; i++)
	{
		if (JSON_NODE_HOLDS_OBJECT(node))
			node = json_object_get_member(json_node_get_object(node), parts[i]);
		else if (JSON_NODE_HOLDS_ARRAY(node) && g_ascii_isdigit(*parts[i]))
		{
			JsonArray *array = json_node_get_array(node);
			guint index = (guint)g_ascii_strtoull(parts[i], NULL, 10);

			node = index < json_array_get_length(array) ? json_array_get_element(array, index) : NULL;
		}
		else
			node = NULL;
	}
	return node;
}

/* the string at @path, or NULL (also for numbers: their text is not kept) */
const gchar *
launch_json_string(
	JsonNode    *node,
	const gchar *path
){
	JsonNode *found = launch_json_member(node, path);

	if (found == NULL || !JSON_NODE_HOLDS_VALUE(found) || json_node_get_value_type(found) != G_TYPE_STRING)
		return NULL;
	return json_node_get_string(found);
}

/* the @member strings of an array of objects (or its strings), joined */
gchar *
launch_json_join(
	JsonNode    *array,
	const gchar *member,
	const gchar *separator
){
	g_autoptr(GString) out = g_string_new(NULL);
	JsonArray *items;
	guint i;

	if (array == NULL || !JSON_NODE_HOLDS_ARRAY(array))
		return NULL;
	items = json_node_get_array(array);
	for (i = 0; i < json_array_get_length(items); i++)
	{
		JsonNode *element = json_array_get_element(items, i);
		const gchar *text = member != NULL ? launch_json_string(element, member)
		                                   : (JSON_NODE_HOLDS_VALUE(element) &&
		                                      json_node_get_value_type(element) == G_TYPE_STRING
		                                      ? json_node_get_string(element) : NULL);

		if (text == NULL || *text == '\0')
			continue;
		if (out->len > 0)
			g_string_append(out, separator);
		g_string_append(out, text);
	}
	return out->len > 0 ? g_string_free(g_steal_pointer(&out), FALSE) : NULL;
}
