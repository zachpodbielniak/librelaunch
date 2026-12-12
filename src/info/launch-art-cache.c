/* launch-art-cache.c - downloaded artwork, stored by URL hash
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * $XDG_CACHE_HOME/librelaunch/art/SHA256(URL).EXT: one file per URL,
 * downloaded once, written atomically (two fetches of the same URL at
 * once both end with the same complete file).  Only http(s) URLs are
 * downloaded and only images are kept; a local path is used as it is.
 */

#include <string.h>

#include "info/launch-http-private.h"

/**
 * launch_art_cache_get_dir:
 *
 * Returns: (transfer full): the cache directory
 */
gchar *
launch_art_cache_get_dir(
	void
){
	return g_build_filename(g_get_user_cache_dir(), "librelaunch", "art", NULL);
}

/* the extension for an image type, or one guessed from the URL */
static const gchar *
extension_for(
	const gchar *content_type,
	const gchar *url
){
	if (content_type != NULL)
	{
		if (g_str_has_prefix(content_type, "image/png"))
			return "png";
		if (g_str_has_prefix(content_type, "image/jpeg"))
			return "jpg";
		if (g_str_has_prefix(content_type, "image/webp"))
			return "webp";
		if (g_str_has_prefix(content_type, "image/gif"))
			return "gif";
	}
	if (url != NULL && (g_str_has_suffix(url, ".png") || strstr(url, ".png?") != NULL))
		return "png";
	return "jpg";
}

/**
 * launch_art_cache_get_path:
 * @url: an image URL
 *
 * Returns: (transfer full) (nullable): the cached file for @url if it was
 *   downloaded before, else %NULL
 */
gchar *
launch_art_cache_get_path(
	const gchar *url
){
	static const gchar *extensions[] = { "jpg", "png", "webp", "gif", NULL };
	g_autofree gchar *dir = launch_art_cache_get_dir();
	g_autofree gchar *hash = NULL;
	guint i;

	g_return_val_if_fail(url != NULL, NULL);
	hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, url, -1);
	for (i = 0; extensions[i] != NULL; i++)
	{
		g_autofree gchar *file = g_strdup_printf("%s.%s", hash, extensions[i]);
		g_autofree gchar *path = g_build_filename(dir, file, NULL);

		if (g_file_test(path, G_FILE_TEST_IS_REGULAR))
			return g_steal_pointer(&path);
	}
	return NULL;
}

/**
 * launch_art_cache_fetch:
 * @session: a synchronous #SoupSession of the calling thread
 * @url: an image URL, or a local path
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * Downloads @url into the cache unless it is there already.  Thread-safe.
 *
 * Returns: (transfer full) (nullable): the local file
 */
gchar *
launch_art_cache_fetch(
	GObject       *session,
	const gchar   *url,
	GCancellable  *cancellable,
	GError       **error
){
	return launch_art_cache_fetch_full(session, url, NULL, NULL, cancellable, error);
}

/**
 * launch_art_cache_fetch_full:
 * @session: a synchronous #SoupSession of the calling thread
 * @url: an image URL, or a local path
 * @headers: (nullable) (array zero-terminated=1): request headers, each
 *   "Name: value" (a media server's token)
 * @cache_key: (nullable): what the file is cached under instead of @url;
 *   give a URL without its token so a new token does not download every
 *   image again
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * Like launch_art_cache_fetch(), for images that need authentication.
 * Thread-safe.
 *
 * Returns: (transfer full) (nullable): the local file
 */
gchar *
launch_art_cache_fetch_full(
	GObject              *session,
	const gchar          *url,
	const gchar * const  *headers,
	const gchar          *cache_key,
	GCancellable         *cancellable,
	GError              **error
){
	g_autoptr(GBytes) bytes = NULL;
	g_autofree gchar *content_type = NULL;
	g_autofree gchar *dir = NULL;
	g_autofree gchar *hash = NULL;
	g_autofree gchar *file = NULL;
	gchar *path;

	g_return_val_if_fail(url != NULL, NULL);
	if (cache_key == NULL)
		cache_key = url;
	if (g_path_is_absolute(url))
	{
		if (g_file_test(url, G_FILE_TEST_IS_REGULAR))
			return g_strdup(url);
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "%s does not exist", url);
		return NULL;
	}
	if (!g_str_has_prefix(url, "https://") && !g_str_has_prefix(url, "http://"))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "only http(s) artwork is downloaded: %s", url);
		return NULL;
	}
	/* cached already (under the key, which never holds a token) */
	path = launch_art_cache_get_path(cache_key);
	if (path != NULL)
		return path;
	g_return_val_if_fail(SOUP_IS_SESSION(session), NULL);

	bytes = launch_http_request(SOUP_SESSION(session), "GET", url, headers, NULL, NULL, &content_type, cancellable,
	                            error);
	if (bytes == NULL)
		return NULL;
	if (content_type != NULL && !g_str_has_prefix(content_type, "image/"))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NETWORK, "%s is %s, not an image", cache_key, content_type);
		return NULL;
	}
	dir = launch_art_cache_get_dir();
	if (g_mkdir_with_parents(dir, 0700) != 0)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "cannot create %s", dir);
		return NULL;
	}
	hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, cache_key, -1);
	file = g_strdup_printf("%s.%s", hash, extension_for(content_type, cache_key));
	path = g_build_filename(dir, file, NULL);
	if (!g_file_set_contents_full(path, g_bytes_get_data(bytes, NULL), (gssize)g_bytes_get_size(bytes),
	                              G_FILE_SET_CONTENTS_CONSISTENT, 0644, error))
	{
		g_free(path);
		return NULL;
	}
	return path;
}
