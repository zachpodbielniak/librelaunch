/* launch-http-private.h - the metadata sources' HTTP helpers
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Synchronous libsoup calls for the worker thread a fetch runs on.  Every
 * source builds its URLs with launch_http_url(), so $LAUNCH_INFO_BASE_URL
 * can point all of them at a local server (the tests do).
 */

#ifndef LAUNCH_HTTP_PRIVATE_H
#define LAUNCH_HTTP_PRIVATE_H

#include <libsoup/soup.h>
#include <json-glib/json-glib.h>

#include "librelaunch.h"

G_BEGIN_DECLS

/* the largest response read: an image or a JSON document */
#define LAUNCH_HTTP_MAX_BYTES (25 * 1024 * 1024)

/* object data on a SoupSession: accept any TLS certificate (set only for
 * a media server whose `verify_tls` you turned off) */
#define LAUNCH_HTTP_INSECURE "launch-http-insecure"

SoupSession *
launch_http_session_new(
	void
);

gchar *
launch_http_url(
	const gchar *source_id,
	const gchar *real_base,
	const gchar *path
);

gchar *
launch_http_escape(
	const gchar *text
);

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
);

JsonNode *
launch_http_get_json(
	SoupSession          *session,
	const gchar          *url,
	const gchar * const  *headers,
	GCancellable         *cancellable,
	GError              **error
);

JsonNode *
launch_http_post_json(
	SoupSession          *session,
	const gchar          *url,
	const gchar * const  *headers,
	const gchar          *content_type,
	const gchar          *body,
	GCancellable         *cancellable,
	GError              **error
);

gboolean
launch_http_exists(
	SoupSession  *session,
	const gchar  *url,
	GCancellable *cancellable
);

/* JSON walking that tolerates missing members and wrong types */
const gchar *
launch_json_string(
	JsonNode    *node,
	const gchar *path
);

JsonNode *
launch_json_member(
	JsonNode    *node,
	const gchar *path
);

gchar *
launch_json_join(
	JsonNode    *array,
	const gchar *member,
	const gchar *separator
);

/* the built-in sources */
LaunchInfoProvider *launch_info_steam_new(void);
LaunchInfoProvider *launch_info_steamgriddb_new(void);
LaunchInfoProvider *launch_info_igdb_new(void);
LaunchInfoProvider *launch_info_screenscraper_new(void);
LaunchInfoProvider *launch_info_libretro_new(void);
LaunchInfoProvider *launch_info_appstream_new(void);
LaunchInfoProvider *launch_info_wikipedia_new(void);
LaunchInfoProvider *launch_info_protondb_new(void);
LaunchInfoProvider *launch_info_steam_compat_new(void);

G_END_DECLS

#endif /* LAUNCH_HTTP_PRIVATE_H */
