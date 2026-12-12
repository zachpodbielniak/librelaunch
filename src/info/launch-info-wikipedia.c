/* launch-info-wikipedia.c - Wikipedia page summaries
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The REST summary of LANG.wikipedia.org/wiki/TITLE: an introduction and
 * the page link.  Games try "TITLE (video game)" first; disambiguation
 * pages are skipped.  No key needed.
 */

#include <string.h>

#include "info/launch-http-private.h"

#define LAUNCH_TYPE_INFO_WIKIPEDIA (launch_info_wikipedia_get_type ())
G_DECLARE_FINAL_TYPE(LaunchInfoWikipedia, launch_info_wikipedia, LAUNCH, INFO_WIKIPEDIA, GObject)

struct _LaunchInfoWikipedia
{
	GObject parent_instance;
};

static void launch_info_wikipedia_iface_init(LaunchInfoProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(LaunchInfoWikipedia, launch_info_wikipedia, G_TYPE_OBJECT,
                              G_IMPLEMENT_INTERFACE(LAUNCH_TYPE_INFO_PROVIDER, launch_info_wikipedia_iface_init))

static const gchar *
wiki_get_id(
	LaunchInfoProvider *self
){
	(void)self;
	return "wikipedia";
}

static const gchar *
wiki_get_name(
	LaunchInfoProvider *self
){
	(void)self;
	return "Wikipedia";
}

/* the summary of @title, or NULL when missing or a disambiguation page */
static JsonNode *
summary(
	SoupSession   *session,
	const gchar   *language,
	const gchar   *title,
	GCancellable  *cancellable,
	GError       **error
){
	g_autofree gchar *page = g_strdup(title);
	g_autofree gchar *escaped = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *base = NULL;
	g_autofree gchar *url = NULL;
	g_autoptr(GError) local = NULL;
	JsonNode *root;

	g_strdelimit(page, " ", '_');
	escaped = launch_http_escape(page);
	path = g_strdup_printf("/api/rest_v1/page/summary/%s", escaped);
	base = g_strdup_printf("https://%s.wikipedia.org", language);
	url = launch_http_url("wikipedia", base, path);
	root = launch_http_get_json(session, url, NULL, cancellable, &local);
	if (root == NULL)
	{
		if (!g_error_matches(local, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND))
			g_propagate_error(error, g_steal_pointer(&local));
		return NULL;
	}
	if (g_strcmp0(launch_json_string(root, "type"), "disambiguation") == 0 || launch_json_string(root, "extract") == NULL)
	{
		json_node_unref(root);
		return NULL;
	}
	return root;
}

static LaunchMetadataRecord *
wiki_fetch(
	LaunchInfoProvider     *self,
	const LaunchInfoQuery  *query,
	GObject                *session,
	GCancellable           *cancellable,
	GError                **error
){
	g_autoptr(LaunchMetadataRecord) record = NULL;
	g_autoptr(JsonNode) root = NULL;
	g_autofree gchar *language = NULL;
	SoupSession *soup = SOUP_SESSION(session);

	(void)self;
	/* "en-GB" -> "en" */
	language = g_strndup(query->language, strcspn(query->language, "-_"));
	if (query->kind == LAUNCH_ITEM_KIND_GAME || query->kind == LAUNCH_ITEM_KIND_ROM)
	{
		g_autofree gchar *game = g_strdup_printf("%s (video game)", query->title);

		root = summary(soup, language, game, cancellable, error);
		if (root == NULL && error != NULL && *error != NULL)
			return NULL;
	}
	if (root == NULL)
		root = summary(soup, language, query->title, cancellable, error);
	if (root == NULL)
		return NULL;

	record = launch_metadata_record_new("wikipedia");
	record->title = g_strdup(launch_json_string(root, "title"));
	record->description = g_strdup(launch_json_string(root, "extract"));
	launch_metadata_record_set_field(record, "summary", launch_json_string(root, "description"));
	launch_metadata_record_add_link(record, "Wikipedia", launch_json_string(root, "content_urls/desktop/page"));
	return g_steal_pointer(&record);
}

static void
launch_info_wikipedia_iface_init(
	LaunchInfoProviderInterface *iface
){
	iface->get_id = wiki_get_id;
	iface->get_name = wiki_get_name;
	iface->fetch = wiki_fetch;
}

static void
launch_info_wikipedia_class_init(
	LaunchInfoWikipediaClass *klass
){
	(void)klass;
}

static void
launch_info_wikipedia_init(
	LaunchInfoWikipedia *self
){
	(void)self;
}

LaunchInfoProvider *
launch_info_wikipedia_new(
	void
){
	return g_object_new(LAUNCH_TYPE_INFO_WIKIPEDIA, NULL);
}
