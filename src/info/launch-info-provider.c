/* launch-info-provider.c - online and local metadata sources
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include <string.h>

#include "librelaunch.h"

/* -- the query ------------------------------------------------------------- */

G_DEFINE_BOXED_TYPE(LaunchInfoQuery, launch_info_query, launch_info_query_copy, launch_info_query_free)

/**
 * launch_info_query_new:
 * @item: the item
 * @language: (nullable): the preferred language; %NULL for "en"
 *
 * Returns: (transfer full): a snapshot of @item for the sources
 */
LaunchInfoQuery *
launch_info_query_new(
	LaunchItem  *item,
	const gchar *language
){
	LaunchInfoQuery *query;
	const gchar *ref;
	const gchar *provider;

	g_return_val_if_fail(LAUNCH_IS_ITEM(item), NULL);
	query = g_new0(LaunchInfoQuery, 1);
	query->item_id = g_strdup(launch_item_get_id(item));
	query->title = g_strdup(launch_item_get_title(item));
	query->kind = launch_item_get_kind(item);
	provider = launch_item_get_provider(item);
	ref = launch_item_get_provider_ref(item);
	query->provider = g_strdup(provider);
	query->provider_ref = g_strdup(ref);
	query->language = g_strdup(language != NULL && *language != '\0' ? language : "en");

	/* the files behind ROMs and programs, for sources that match by file */
	if (g_strcmp0(provider, LAUNCH_PROVIDER_EMULATOR) == 0 && ref != NULL && strchr(ref, ':') != NULL)
	{
		const gchar *colon = strchr(ref, ':');

		query->system = g_strndup(ref, (gsize)(colon - ref));
		query->file = g_strdup(colon + 1);
	}
	else if (ref != NULL && (g_strcmp0(provider, LAUNCH_PROVIDER_PATH) == 0 ||
	                         g_strcmp0(provider, LAUNCH_PROVIDER_APPIMAGE) == 0 ||
	                         g_strcmp0(provider, LAUNCH_PROVIDER_WINE) == 0))
		query->file = launch_config_expand_path(ref);
	return query;
}

/**
 * launch_info_query_copy:
 * @query: a query
 *
 * Returns: (transfer full): a copy
 */
LaunchInfoQuery *
launch_info_query_copy(
	const LaunchInfoQuery *query
){
	LaunchInfoQuery *copy;

	g_return_val_if_fail(query != NULL, NULL);
	copy = g_new0(LaunchInfoQuery, 1);
	copy->item_id = g_strdup(query->item_id);
	copy->title = g_strdup(query->title);
	copy->kind = query->kind;
	copy->provider = g_strdup(query->provider);
	copy->provider_ref = g_strdup(query->provider_ref);
	copy->system = g_strdup(query->system);
	copy->file = g_strdup(query->file);
	copy->language = g_strdup(query->language);
	return copy;
}

/**
 * launch_info_query_free:
 * @query: (nullable): a query
 */
void
launch_info_query_free(
	LaunchInfoQuery *query
){
	if (query == NULL)
		return;
	g_free(query->item_id);
	g_free(query->title);
	g_free(query->provider);
	g_free(query->provider_ref);
	g_free(query->system);
	g_free(query->file);
	g_free(query->language);
	g_free(query);
}

/* -- the record ------------------------------------------------------------ */

G_DEFINE_BOXED_TYPE(LaunchMetadataRecord, launch_metadata_record, launch_metadata_record_copy,
                    launch_metadata_record_free)

/**
 * launch_metadata_record_new:
 * @source: the source's id
 *
 * Returns: (transfer full): an empty record
 */
LaunchMetadataRecord *
launch_metadata_record_new(
	const gchar *source
){
	LaunchMetadataRecord *record;

	record = g_new0(LaunchMetadataRecord, 1);
	record->source = g_strdup(source);
	record->fields = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	record->screenshots = g_new0(gchar *, 1);
	record->links = g_new0(gchar *, 1);
	return record;
}

/**
 * launch_metadata_record_copy:
 * @record: a record
 *
 * Returns: (transfer full): a copy
 */
LaunchMetadataRecord *
launch_metadata_record_copy(
	const LaunchMetadataRecord *record
){
	LaunchMetadataRecord *copy;
	GHashTableIter iter;
	gpointer key;
	gpointer value;

	g_return_val_if_fail(record != NULL, NULL);
	copy = launch_metadata_record_new(record->source);
	copy->title = g_strdup(record->title);
	copy->description = g_strdup(record->description);
	g_hash_table_iter_init(&iter, record->fields);
	while (g_hash_table_iter_next(&iter, &key, &value))
		g_hash_table_replace(copy->fields, g_strdup(key), g_strdup(value));
	copy->cover = g_strdup(record->cover);
	copy->hero = g_strdup(record->hero);
	copy->logo = g_strdup(record->logo);
	copy->icon = g_strdup(record->icon);
	g_strfreev(copy->screenshots);
	copy->screenshots = g_strdupv(record->screenshots);
	g_strfreev(copy->links);
	copy->links = g_strdupv(record->links);
	return copy;
}

/**
 * launch_metadata_record_free:
 * @record: (nullable): a record
 */
void
launch_metadata_record_free(
	LaunchMetadataRecord *record
){
	if (record == NULL)
		return;
	g_free(record->source);
	g_free(record->title);
	g_free(record->description);
	g_hash_table_unref(record->fields);
	g_free(record->cover);
	g_free(record->hero);
	g_free(record->logo);
	g_free(record->icon);
	g_strfreev(record->screenshots);
	g_strfreev(record->links);
	g_free(record);
}

/**
 * launch_metadata_record_set_field:
 * @record: a record
 * @key: the field (developer, genres, ...)
 * @value: (nullable): its value; %NULL or "" does nothing
 */
void
launch_metadata_record_set_field(
	LaunchMetadataRecord *record,
	const gchar          *key,
	const gchar          *value
){
	g_return_if_fail(record != NULL && key != NULL);
	if (value == NULL || *value == '\0')
		return;
	g_hash_table_replace(record->fields, g_strdup(key), g_strstrip(g_strdup(value)));
}

static gchar **
strv_append(
	gchar       **strv,
	const gchar  *value
){
	guint n = g_strv_length(strv);

	strv = g_renew(gchar *, strv, n + 2);
	strv[n] = g_strdup(value);
	strv[n + 1] = NULL;
	return strv;
}

/**
 * launch_metadata_record_add_link:
 * @record: a record
 * @label: a label ("Homepage")
 * @url: the URL; an http(s) URL already present is not added twice
 */
void
launch_metadata_record_add_link(
	LaunchMetadataRecord *record,
	const gchar          *label,
	const gchar          *url
){
	g_autofree gchar *line = NULL;
	guint i;

	g_return_if_fail(record != NULL);
	if (url == NULL || (!g_str_has_prefix(url, "https://") && !g_str_has_prefix(url, "http://")))
		return;
	for (i = 0; record->links[i] != NULL; i++)
	{
		const gchar *tab = strchr(record->links[i], '\t');

		if (tab != NULL && g_strcmp0(tab + 1, url) == 0)
			return;
	}
	line = g_strdup_printf("%s\t%s", label != NULL ? label : url, url);
	record->links = strv_append(record->links, line);
}

/**
 * launch_metadata_record_add_screenshot:
 * @record: a record
 * @url: an image URL or path
 */
void
launch_metadata_record_add_screenshot(
	LaunchMetadataRecord *record,
	const gchar          *url
){
	g_return_if_fail(record != NULL);
	if (url == NULL || *url == '\0' || g_strv_contains((const gchar * const *)record->screenshots, url))
		return;
	record->screenshots = strv_append(record->screenshots, url);
}

/**
 * launch_metadata_record_is_empty:
 * @record: a record
 *
 * Returns: whether it holds nothing worth applying
 */
gboolean
launch_metadata_record_is_empty(
	const LaunchMetadataRecord *record
){
	g_return_val_if_fail(record != NULL, TRUE);
	return record->description == NULL && g_hash_table_size(record->fields) == 0 && record->cover == NULL &&
	       record->hero == NULL && record->logo == NULL && record->icon == NULL && record->screenshots[0] == NULL &&
	       record->links[0] == NULL;
}

/* a value from @from fills an empty one in @into */
static void
fill(
	gchar       **into,
	const gchar  *from
){
	if ((*into == NULL || **into == '\0') && from != NULL && *from != '\0')
	{
		g_free(*into);
		*into = g_strdup(from);
	}
}

/**
 * launch_metadata_record_merge:
 * @into: the record so far (higher priority)
 * @from: a lower-priority record
 *
 * Fills what @into lacks from @from: the first source to know a field
 * wins; screenshots and links are collected from all.
 */
void
launch_metadata_record_merge(
	LaunchMetadataRecord       *into,
	const LaunchMetadataRecord *from
){
	GHashTableIter iter;
	gpointer key;
	gpointer value;
	guint i;

	g_return_if_fail(into != NULL && from != NULL);
	fill(&into->title, from->title);
	fill(&into->description, from->description);
	fill(&into->cover, from->cover);
	fill(&into->hero, from->hero);
	fill(&into->logo, from->logo);
	fill(&into->icon, from->icon);
	g_hash_table_iter_init(&iter, from->fields);
	while (g_hash_table_iter_next(&iter, &key, &value))
	{
		if (!g_hash_table_contains(into->fields, key))
			g_hash_table_replace(into->fields, g_strdup(key), g_strdup(value));
	}
	for (i = 0; from->screenshots[i] != NULL; i++)
		launch_metadata_record_add_screenshot(into, from->screenshots[i]);
	for (i = 0; from->links[i] != NULL; i++)
	{
		g_auto(GStrv) parts = g_strsplit(from->links[i], "\t", 2);

		if (parts[0] != NULL && parts[1] != NULL)
			launch_metadata_record_add_link(into, parts[0], parts[1]);
	}
}

/* -- the interface --------------------------------------------------------- */

G_DEFINE_INTERFACE(LaunchInfoProvider, launch_info_provider, G_TYPE_OBJECT)

static void
launch_info_provider_default_init(
	LaunchInfoProviderInterface *iface
){
	(void)iface;
}

/**
 * launch_info_provider_get_id:
 * @self: a #LaunchInfoProvider
 *
 * Returns: the source's id
 */
const gchar *
launch_info_provider_get_id(
	LaunchInfoProvider *self
){
	g_return_val_if_fail(LAUNCH_IS_INFO_PROVIDER(self), NULL);
	g_return_val_if_fail(LAUNCH_INFO_PROVIDER_GET_IFACE(self)->get_id != NULL, NULL);
	return LAUNCH_INFO_PROVIDER_GET_IFACE(self)->get_id(self);
}

/**
 * launch_info_provider_get_name:
 * @self: a #LaunchInfoProvider
 *
 * Returns: a display name
 */
const gchar *
launch_info_provider_get_name(
	LaunchInfoProvider *self
){
	LaunchInfoProviderInterface *iface;

	g_return_val_if_fail(LAUNCH_IS_INFO_PROVIDER(self), NULL);
	iface = LAUNCH_INFO_PROVIDER_GET_IFACE(self);
	return iface->get_name != NULL ? iface->get_name(self) : launch_info_provider_get_id(self);
}

/**
 * launch_info_provider_get_secrets:
 * @self: a #LaunchInfoProvider
 *
 * Returns: (array zero-terminated=1) (nullable): the secret names it needs
 */
const gchar * const *
launch_info_provider_get_secrets(
	LaunchInfoProvider *self
){
	LaunchInfoProviderInterface *iface;

	g_return_val_if_fail(LAUNCH_IS_INFO_PROVIDER(self), NULL);
	iface = LAUNCH_INFO_PROVIDER_GET_IFACE(self);
	return iface->get_secrets != NULL ? iface->get_secrets(self) : NULL;
}

/**
 * launch_info_provider_handles:
 * @self: a #LaunchInfoProvider
 * @query: an item
 *
 * Returns: whether the source can say something about @query
 */
gboolean
launch_info_provider_handles(
	LaunchInfoProvider    *self,
	const LaunchInfoQuery *query
){
	LaunchInfoProviderInterface *iface;

	g_return_val_if_fail(LAUNCH_IS_INFO_PROVIDER(self), FALSE);
	g_return_val_if_fail(query != NULL, FALSE);
	iface = LAUNCH_INFO_PROVIDER_GET_IFACE(self);
	return iface->handles != NULL ? iface->handles(self, query) : TRUE;
}

/**
 * launch_info_provider_is_configured:
 * @self: a #LaunchInfoProvider
 * @error: return location for a #GError
 *
 * Returns: whether every secret the source needs is available; else
 *   %LAUNCH_ERROR_CONFIG naming the missing one
 */
gboolean
launch_info_provider_is_configured(
	LaunchInfoProvider  *self,
	GError             **error
){
	const gchar * const *secrets;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_INFO_PROVIDER(self), FALSE);
	secrets = launch_info_provider_get_secrets(self);
	for (i = 0; secrets != NULL && secrets[i] != NULL; i++)
	{
		g_autofree gchar *value = launch_secret_lookup(secrets[i], NULL);

		if (value == NULL)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG,
			            "%s needs the secret \"%s\" (librelaunch secret set %s)", launch_info_provider_get_id(self),
			            secrets[i], secrets[i]);
			return FALSE;
		}
	}
	return TRUE;
}

/**
 * launch_info_provider_fetch:
 * @self: a #LaunchInfoProvider
 * @query: the item
 * @session: a synchronous #SoupSession of the calling thread
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * Returns: (transfer full) (nullable): what the source found, or %NULL
 *   (with @error set on a failure, unset when it found nothing)
 */
LaunchMetadataRecord *
launch_info_provider_fetch(
	LaunchInfoProvider     *self,
	const LaunchInfoQuery  *query,
	GObject                *session,
	GCancellable           *cancellable,
	GError                **error
){
	g_return_val_if_fail(LAUNCH_IS_INFO_PROVIDER(self), NULL);
	g_return_val_if_fail(query != NULL, NULL);
	g_return_val_if_fail(LAUNCH_INFO_PROVIDER_GET_IFACE(self)->fetch != NULL, NULL);
	return LAUNCH_INFO_PROVIDER_GET_IFACE(self)->fetch(self, query, session, cancellable, error);
}

/* -- artwork choices ------------------------------------------------------------ */

G_DEFINE_BOXED_TYPE(LaunchArtworkChoice, launch_artwork_choice, launch_artwork_choice_copy, launch_artwork_choice_free)

/**
 * launch_artwork_choice_new:
 * @source: the source's id
 * @url: the full image
 * @thumb: (nullable): a small version
 * @width: its width (0 when unknown)
 * @height: its height (0 when unknown)
 * @label: (nullable): who made it, a style
 *
 * Returns: (transfer full): a new choice
 */
LaunchArtworkChoice *
launch_artwork_choice_new(
	const gchar *source,
	const gchar *url,
	const gchar *thumb,
	gint         width,
	gint         height,
	const gchar *label
){
	LaunchArtworkChoice *choice = g_new0(LaunchArtworkChoice, 1);

	choice->source = g_strdup(source);
	choice->url = g_strdup(url);
	choice->thumb = g_strdup(thumb);
	choice->width = width;
	choice->height = height;
	choice->label = g_strdup(label);
	return choice;
}

/**
 * launch_artwork_choice_copy:
 * @choice: a choice
 *
 * Returns: (transfer full): a copy
 */
LaunchArtworkChoice *
launch_artwork_choice_copy(
	const LaunchArtworkChoice *choice
){
	g_return_val_if_fail(choice != NULL, NULL);
	return launch_artwork_choice_new(choice->source, choice->url, choice->thumb, choice->width, choice->height,
	                                 choice->label);
}

/**
 * launch_artwork_choice_free:
 * @choice: (nullable): a choice
 */
void
launch_artwork_choice_free(
	LaunchArtworkChoice *choice
){
	if (choice == NULL)
		return;
	g_free(choice->source);
	g_free(choice->url);
	g_free(choice->thumb);
	g_free(choice->label);
	g_free(choice);
}

/**
 * launch_info_provider_list_artwork:
 * @self: a #LaunchInfoProvider
 * @query: the item
 * @kind: which artwork (cover, hero, logo, icon)
 * @session: a synchronous #SoupSession, as a #GObject
 * @cancellable: (nullable): a #GCancellable
 * @error: return location for a #GError
 *
 * Every image of @kind the source has for @query, best first.  A source
 * without @list_artwork offers none (an empty array, no error).
 *
 * Returns: (transfer container) (element-type LaunchArtworkChoice)
 *   (nullable): the choices, or %NULL with @error set
 */
GPtrArray *
launch_info_provider_list_artwork(
	LaunchInfoProvider     *self,
	const LaunchInfoQuery  *query,
	LaunchArtworkKind       kind,
	GObject                *session,
	GCancellable           *cancellable,
	GError                **error
){
	LaunchInfoProviderInterface *iface;

	g_return_val_if_fail(LAUNCH_IS_INFO_PROVIDER(self), NULL);
	g_return_val_if_fail(query != NULL, NULL);
	iface = LAUNCH_INFO_PROVIDER_GET_IFACE(self);
	if (iface->list_artwork == NULL)
		return g_ptr_array_new_with_free_func((GDestroyNotify)launch_artwork_choice_free);
	return iface->list_artwork(self, query, kind, session, cancellable, error);
}
