/* launch-metadata.c - fetching and applying metadata
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A fetch asks the sources of `metadata.sources`, in that order, on a
 * worker thread with its own HTTP session: each source that handles the
 * item (and has its secrets) adds what it knows, the first to know a
 * field winning; then the artwork is downloaded into the art cache.
 * Applying writes the result to the library on the main thread, never
 * over what you set yourself (descriptions you edited, "user" metadata
 * and artwork) unless forced, and then still not over "user" choices.
 */

#include <string.h>

#include "info/launch-http-private.h"
#include "model/launch-model-private.h"

#define ARTWORK_URL_PREFIX "artwork_url."

struct _LaunchMetadataFetcher
{
	GObject       parent_instance;

	LaunchConfig *config;
	GPtrArray    *providers;    /* LaunchInfoProvider, registration order */
};

G_DEFINE_FINAL_TYPE(LaunchMetadataFetcher, launch_metadata_fetcher, G_TYPE_OBJECT)

static void
launch_metadata_fetcher_finalize(
	GObject *object
){
	LaunchMetadataFetcher *self = LAUNCH_METADATA_FETCHER(object);

	g_clear_object(&self->config);
	g_ptr_array_unref(self->providers);
	G_OBJECT_CLASS(launch_metadata_fetcher_parent_class)->finalize(object);
}

static void
launch_metadata_fetcher_class_init(
	LaunchMetadataFetcherClass *klass
){
	G_OBJECT_CLASS(klass)->finalize = launch_metadata_fetcher_finalize;
}

static void
launch_metadata_fetcher_init(
	LaunchMetadataFetcher *self
){
	self->providers = g_ptr_array_new_with_free_func(g_object_unref);
}

/**
 * launch_metadata_fetcher_new:
 * @config: the configuration (`metadata.*`)
 *
 * A fetcher with the built-in sources: steamgriddb, steam, igdb,
 * screenscraper, libretro-thumbnails, appstream, wikipedia, protondb and
 * steam-compat (Deck, SteamOS, Machine, Frame).
 *
 * Returns: (transfer full): the fetcher
 */
LaunchMetadataFetcher *
launch_metadata_fetcher_new(
	LaunchConfig *config
){
	LaunchMetadataFetcher *self;
	LaunchInfoProvider *builtins[9];
	guint i;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(config), NULL);
	self = g_object_new(LAUNCH_TYPE_METADATA_FETCHER, NULL);
	self->config = g_object_ref(config);
	builtins[0] = launch_info_steamgriddb_new();
	builtins[1] = launch_info_steam_new();
	builtins[2] = launch_info_igdb_new();
	builtins[3] = launch_info_screenscraper_new();
	builtins[4] = launch_info_libretro_new();
	builtins[5] = launch_info_appstream_new();
	builtins[6] = launch_info_wikipedia_new();
	builtins[7] = launch_info_protondb_new();
	builtins[8] = launch_info_steam_compat_new();
	for (i = 0; i < G_N_ELEMENTS(builtins); i++)
	{
		launch_metadata_fetcher_register(self, builtins[i], NULL);
		g_object_unref(builtins[i]);
	}
	return self;
}

/**
 * launch_metadata_fetcher_register:
 * @self: a #LaunchMetadataFetcher
 * @provider: a source (plugins add their own)
 * @error: return location for a #GError
 *
 * Returns: %TRUE, or %FALSE (%LAUNCH_ERROR_CONFLICT) when the id is taken
 */
gboolean
launch_metadata_fetcher_register(
	LaunchMetadataFetcher  *self,
	LaunchInfoProvider     *provider,
	GError                **error
){
	g_return_val_if_fail(LAUNCH_IS_METADATA_FETCHER(self), FALSE);
	g_return_val_if_fail(LAUNCH_IS_INFO_PROVIDER(provider), FALSE);
	if (launch_metadata_fetcher_lookup(self, launch_info_provider_get_id(provider)) != NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFLICT, "a metadata source \"%s\" exists",
		            launch_info_provider_get_id(provider));
		return FALSE;
	}
	g_ptr_array_add(self->providers, g_object_ref(provider));
	return TRUE;
}

/**
 * launch_metadata_fetcher_lookup:
 * @self: a #LaunchMetadataFetcher
 * @id: a source id
 *
 * Returns: (transfer none) (nullable): the source
 */
LaunchInfoProvider *
launch_metadata_fetcher_lookup(
	LaunchMetadataFetcher *self,
	const gchar           *id
){
	guint i;

	g_return_val_if_fail(LAUNCH_IS_METADATA_FETCHER(self), NULL);
	for (i = 0; i < self->providers->len; i++)
	{
		LaunchInfoProvider *provider = g_ptr_array_index(self->providers, i);

		if (g_strcmp0(launch_info_provider_get_id(provider), id) == 0)
			return provider;
	}
	return NULL;
}

/**
 * launch_metadata_fetcher_list:
 * @self: a #LaunchMetadataFetcher
 *
 * Returns: (transfer container) (element-type LaunchInfoProvider): the
 *   sources, in registration order
 */
GPtrArray *
launch_metadata_fetcher_list(
	LaunchMetadataFetcher *self
){
	GPtrArray *out;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_METADATA_FETCHER(self), NULL);
	out = g_ptr_array_new_with_free_func(g_object_unref);
	for (i = 0; i < self->providers->len; i++)
		g_ptr_array_add(out, g_object_ref(g_ptr_array_index(self->providers, i)));
	return out;
}

/* -- fetching ----------------------------------------------------------------- */

typedef struct
{
	LaunchInfoQuery *query;
	GPtrArray       *sources;       /* LaunchInfoProvider to ask, in order */
	gboolean         explicit;      /* the caller named the sources */
	GPtrArray       *warnings;      /* gchar* */
} FetchData;

static void
fetch_data_free(
	gpointer data
){
	FetchData *fetch = data;

	launch_info_query_free(fetch->query);
	g_ptr_array_unref(fetch->sources);
	g_ptr_array_unref(fetch->warnings);
	g_free(fetch);
}

/* downloads one artwork URL into the cache and points the record at the file */
static void
cache_art(
	gchar        **slot,
	const gchar   *kind,
	SoupSession   *session,
	GCancellable  *cancellable,
	GPtrArray     *warnings
){
	g_autoptr(GError) error = NULL;
	gchar *path;

	if (*slot == NULL)
		return;
	path = launch_art_cache_fetch(G_OBJECT(session), *slot, cancellable, &error);
	g_free(*slot);
	*slot = path;
	if (path == NULL)
		g_ptr_array_add(warnings, g_strdup_printf("%s art: %s", kind, error->message));
}

static void
fetch_thread(
	GTask        *task,
	gpointer      source_object,
	gpointer      task_data,
	GCancellable *cancellable
){
	FetchData *fetch = task_data;
	g_autoptr(SoupSession) session = launch_http_session_new();
	g_autoptr(LaunchMetadataRecord) merged = launch_metadata_record_new("metadata");
	GString *sources_used;
	guint i;

	(void)source_object;
	sources_used = g_string_new(NULL);
	for (i = 0; i < fetch->sources->len; i++)
	{
		LaunchInfoProvider *provider = g_ptr_array_index(fetch->sources, i);
		g_autoptr(LaunchMetadataRecord) record = NULL;
		g_autoptr(GError) error = NULL;

		if (g_cancellable_is_cancelled(cancellable))
			break;
		if (!launch_info_provider_handles(provider, fetch->query))
			continue;
		if (!launch_info_provider_is_configured(provider, &error))
		{
			/* a source without its key is only worth a word when named */
			if (fetch->explicit)
				g_ptr_array_add(fetch->warnings, g_strdup(error->message));
			continue;
		}
		record = launch_info_provider_fetch(provider, fetch->query, G_OBJECT(session), cancellable, &error);
		if (record == NULL)
		{
			if (error != NULL)
				g_ptr_array_add(fetch->warnings, g_strdup_printf("%s: %s", launch_info_provider_get_id(provider),
				                                                 error->message));
			continue;
		}
		/* remember which source gave which artwork */
		{
			static const gchar *kinds[] = { "cover", "hero", "logo", "icon" };
			gchar *urls[4];
			guint k;

			urls[0] = record->cover;
			urls[1] = record->hero;
			urls[2] = record->logo;
			urls[3] = record->icon;
			for (k = 0; k < G_N_ELEMENTS(kinds); k++)
			{
				g_autofree gchar *key = g_strconcat(ARTWORK_URL_PREFIX, kinds[k], NULL);
				g_autofree gchar *source_key = g_strconcat("artwork_source.", kinds[k], NULL);

				if (urls[k] != NULL && !g_hash_table_contains(merged->fields, key))
				{
					launch_metadata_record_set_field(merged, key, urls[k]);
					launch_metadata_record_set_field(merged, source_key, launch_info_provider_get_id(provider));
				}
			}
		}
		if (g_hash_table_size(record->fields) > 0 || record->description != NULL)
		{
			GHashTableIter iter;
			gpointer key;

			/* fields remember their source too, for the library */
			g_hash_table_iter_init(&iter, record->fields);
			while (g_hash_table_iter_next(&iter, &key, NULL))
			{
				g_autofree gchar *source_key = g_strconcat("field_source.", (const gchar *)key, NULL);

				if (!g_hash_table_contains(merged->fields, source_key) && !g_hash_table_contains(merged->fields, key))
					launch_metadata_record_set_field(merged, source_key, launch_info_provider_get_id(provider));
			}
			if (record->description != NULL && merged->description == NULL)
				launch_metadata_record_set_field(merged, "field_source.description", launch_info_provider_get_id(provider));
		}
		launch_metadata_record_merge(merged, record);
		g_string_append_printf(sources_used, "%s%s", sources_used->len > 0 ? "," : "",
		                       launch_info_provider_get_id(provider));
	}
	if (g_task_return_error_if_cancelled(task))
	{
		g_string_free(sources_used, TRUE);
		return;
	}
	g_free(merged->source);
	merged->source = g_string_free(sources_used, FALSE);

	/* artwork into the cache, so the library holds local files */
	cache_art(&merged->cover, "cover", session, cancellable, fetch->warnings);
	cache_art(&merged->hero, "hero", session, cancellable, fetch->warnings);
	cache_art(&merged->logo, "logo", session, cancellable, fetch->warnings);
	cache_art(&merged->icon, "icon", session, cancellable, fetch->warnings);
	g_task_return_pointer(task, g_steal_pointer(&merged), (GDestroyNotify)launch_metadata_record_free);
}

/**
 * launch_metadata_fetcher_fetch_async:
 * @self: a #LaunchMetadataFetcher
 * @item: the item
 * @sources: (nullable) (array zero-terminated=1): the sources to ask, in
 *   order; %NULL for `metadata.sources`
 * @cancellable: (nullable): a #GCancellable
 * @callback: called with the result
 * @user_data: data for @callback
 *
 * Asks the sources about @item on a worker thread and downloads the
 * artwork found.  Nothing is written to the library: see
 * launch_metadata_apply().
 */
void
launch_metadata_fetcher_fetch_async(
	LaunchMetadataFetcher *self,
	LaunchItem            *item,
	const gchar * const   *sources,
	GCancellable          *cancellable,
	GAsyncReadyCallback    callback,
	gpointer               user_data
){
	g_autoptr(GTask) task = NULL;
	const gchar * const *order;
	FetchData *fetch;
	guint i;

	g_return_if_fail(LAUNCH_IS_METADATA_FETCHER(self));
	g_return_if_fail(LAUNCH_IS_ITEM(item));
	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, launch_metadata_fetcher_fetch_async);
	fetch = g_new0(FetchData, 1);
	fetch->query = launch_info_query_new(item, self->config->metadata.language);
	fetch->sources = g_ptr_array_new_with_free_func(g_object_unref);
	fetch->warnings = g_ptr_array_new_with_free_func(g_free);
	fetch->explicit = sources != NULL;
	order = sources != NULL ? sources : (const gchar * const *)self->config->metadata.sources;
	for (i = 0; order != NULL && order[i] != NULL; i++)
	{
		LaunchInfoProvider *provider = launch_metadata_fetcher_lookup(self, order[i]);

		if (provider != NULL)
			g_ptr_array_add(fetch->sources, g_object_ref(provider));
		else
			g_ptr_array_add(fetch->warnings, g_strdup_printf("no metadata source \"%s\"", order[i]));
	}
	g_task_set_task_data(task, fetch, fetch_data_free);
	if (!self->config->metadata.enabled && sources == NULL)
	{
		g_task_return_new_error(task, LAUNCH_ERROR, LAUNCH_ERROR_NOT_SUPPORTED,
		                        "metadata sources are turned off (metadata.enabled)");
		return;
	}
	g_task_run_in_thread(task, fetch_thread);
}

/**
 * launch_metadata_fetcher_fetch_finish:
 * @self: a #LaunchMetadataFetcher
 * @result: the result
 * @warnings: (out) (optional) (transfer full) (array zero-terminated=1):
 *   what went wrong with single sources (the fetch itself succeeds)
 * @error: return location for a #GError
 *
 * Returns: (transfer full) (nullable): the merged record (its artwork are
 *   local files; @source lists the sources that answered)
 */
LaunchMetadataRecord *
launch_metadata_fetcher_fetch_finish(
	LaunchMetadataFetcher   *self,
	GAsyncResult            *result,
	gchar                 ***warnings,
	GError                 **error
){
	FetchData *fetch;

	g_return_val_if_fail(g_task_is_valid(result, self), NULL);
	fetch = g_task_get_task_data(G_TASK(result));
	if (warnings != NULL)
	{
		GPtrArray *copy = g_ptr_array_new();
		guint i;

		for (i = 0; fetch != NULL && i < fetch->warnings->len; i++)
			g_ptr_array_add(copy, g_strdup(g_ptr_array_index(fetch->warnings, i)));
		g_ptr_array_add(copy, NULL);
		*warnings = (gchar **)g_ptr_array_free(copy, FALSE);
	}
	return g_task_propagate_pointer(G_TASK(result), error);
}

/* -- applying ------------------------------------------------------------------- */

/* the source a merged field came from */
static const gchar *
source_of(
	const LaunchMetadataRecord *record,
	const gchar                *prefix,
	const gchar                *key
){
	g_autofree gchar *source_key = g_strconcat(prefix, key, NULL);
	const gchar *source = g_hash_table_lookup(record->fields, source_key);

	return source != NULL ? source : "metadata";
}

/* bookkeeping keys of a merged record, not metadata */
static gboolean
is_internal(
	const gchar *key
){
	return g_str_has_prefix(key, ARTWORK_URL_PREFIX) || g_str_has_prefix(key, "artwork_source.") ||
	       g_str_has_prefix(key, "field_source.");
}

/* -- artwork choices ------------------------------------------------------------- */

typedef struct
{
	LaunchInfoQuery   *query;
	LaunchArtworkKind  kind;
	GPtrArray         *sources;    /* LaunchInfoProvider */
	GPtrArray         *warnings;   /* gchar* */
	gchar             *url;        /* for a download */
} ArtData;

static void
art_data_free(
	gpointer data
){
	ArtData *art = data;

	g_clear_pointer(&art->query, launch_info_query_free);
	g_clear_pointer(&art->sources, g_ptr_array_unref);
	g_clear_pointer(&art->warnings, g_ptr_array_unref);
	g_free(art->url);
	g_free(art);
}

/* every configured source that handles the item, in turn; choices in source order */
static void
list_artwork_thread(
	GTask        *task,
	gpointer      source_object,
	gpointer      task_data,
	GCancellable *cancellable
){
	ArtData *art = task_data;
	g_autoptr(SoupSession) session = launch_http_session_new();
	GPtrArray *choices = g_ptr_array_new_with_free_func((GDestroyNotify)launch_artwork_choice_free);
	guint i;

	(void)source_object;
	for (i = 0; i < art->sources->len && !g_cancellable_is_cancelled(cancellable); i++)
	{
		LaunchInfoProvider *provider = g_ptr_array_index(art->sources, i);
		g_autoptr(GPtrArray) found = NULL;
		g_autoptr(GError) error = NULL;
		guint j;

		/* only sources that list artwork, and know this item */
		if (LAUNCH_INFO_PROVIDER_GET_IFACE(provider)->list_artwork == NULL ||
		    !launch_info_provider_handles(provider, art->query))
			continue;
		if (!launch_info_provider_is_configured(provider, &error))
		{
			g_ptr_array_add(art->warnings, g_strdup(error->message));
			continue;
		}
		found = launch_info_provider_list_artwork(provider, art->query, art->kind, G_OBJECT(session), cancellable,
		                                          &error);
		if (found == NULL)
		{
			g_ptr_array_add(art->warnings, g_strdup_printf("%s: %s", launch_info_provider_get_id(provider),
			                                               error != NULL ? error->message : "failed"));
			continue;
		}
		for (j = 0; j < found->len; j++)
			g_ptr_array_add(choices, launch_artwork_choice_copy(g_ptr_array_index(found, j)));
	}
	if (g_task_return_error_if_cancelled(task))
	{
		g_ptr_array_unref(choices);
		return;
	}
	g_task_return_pointer(task, choices, (GDestroyNotify)g_ptr_array_unref);
}

/**
 * launch_metadata_fetcher_list_artwork_async:
 * @self: a #LaunchMetadataFetcher
 * @item: the item
 * @kind: which artwork (cover, hero, logo, icon)
 * @search: (nullable): look up this title instead of the item's (a
 *   game the sources know by another name); a Steam item is then no
 *   longer matched by its app id
 * @cancellable: (nullable): a #GCancellable
 * @callback: called with the result
 * @user_data: data for @callback
 *
 * Asks every source of `metadata.sources` that can list artwork for all
 * its images of @kind, on a worker thread.  Nothing is downloaded or
 * written: show the choices, then launch_metadata_fetcher_download_async()
 * the one picked.
 */
void
launch_metadata_fetcher_list_artwork_async(
	LaunchMetadataFetcher *self,
	LaunchItem            *item,
	LaunchArtworkKind      kind,
	const gchar           *search,
	GCancellable          *cancellable,
	GAsyncReadyCallback    callback,
	gpointer               user_data
){
	g_autoptr(GTask) task = NULL;
	ArtData *art;
	guint i;

	g_return_if_fail(LAUNCH_IS_METADATA_FETCHER(self));
	g_return_if_fail(LAUNCH_IS_ITEM(item));
	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, launch_metadata_fetcher_list_artwork_async);
	art = g_new0(ArtData, 1);
	art->query = launch_info_query_new(item, self->config->metadata.language);
	art->kind = kind;
	art->warnings = g_ptr_array_new_with_free_func(g_free);
	art->sources = g_ptr_array_new_with_free_func(g_object_unref);
	if (search != NULL && *search != '\0')
	{
		g_free(art->query->title);
		art->query->title = g_strdup(search);
		g_free(art->query->provider);
		art->query->provider = g_strdup("");
	}
	for (i = 0; self->config->metadata.sources != NULL && self->config->metadata.sources[i] != NULL; i++)
	{
		LaunchInfoProvider *provider = launch_metadata_fetcher_lookup(self, self->config->metadata.sources[i]);

		if (provider != NULL)
			g_ptr_array_add(art->sources, g_object_ref(provider));
	}
	g_task_set_task_data(task, art, art_data_free);
	g_task_run_in_thread(task, list_artwork_thread);
}

/**
 * launch_metadata_fetcher_list_artwork_finish:
 * @self: a #LaunchMetadataFetcher
 * @result: the result
 * @warnings: (out) (optional) (transfer full) (array zero-terminated=1):
 *   sources that could not answer (no key, a network error)
 * @error: return location for a #GError
 *
 * Returns: (transfer container) (element-type LaunchArtworkChoice)
 *   (nullable): the choices, best of each source first; %NULL only when
 *   cancelled
 */
GPtrArray *
launch_metadata_fetcher_list_artwork_finish(
	LaunchMetadataFetcher   *self,
	GAsyncResult            *result,
	gchar                 ***warnings,
	GError                 **error
){
	ArtData *art;

	g_return_val_if_fail(g_task_is_valid(result, self), NULL);
	art = g_task_get_task_data(G_TASK(result));
	if (warnings != NULL)
	{
		GPtrArray *copy = g_ptr_array_new();
		guint i;

		for (i = 0; art != NULL && i < art->warnings->len; i++)
			g_ptr_array_add(copy, g_strdup(g_ptr_array_index(art->warnings, i)));
		g_ptr_array_add(copy, NULL);
		*warnings = (gchar **)g_ptr_array_free(copy, FALSE);
	}
	return g_task_propagate_pointer(G_TASK(result), error);
}

static void
download_thread(
	GTask        *task,
	gpointer      source_object,
	gpointer      task_data,
	GCancellable *cancellable
){
	ArtData *art = task_data;
	g_autoptr(SoupSession) session = launch_http_session_new();
	GError *error = NULL;
	gchar *path;

	(void)source_object;
	path = launch_art_cache_fetch(G_OBJECT(session), art->url, cancellable, &error);
	if (path == NULL)
		g_task_return_error(task, error);
	else
		g_task_return_pointer(task, path, g_free);
}

/**
 * launch_metadata_fetcher_download_async:
 * @self: a #LaunchMetadataFetcher
 * @url: an image (a #LaunchArtworkChoice's url or thumb)
 * @cancellable: (nullable): a #GCancellable
 * @callback: called with the result
 * @user_data: data for @callback
 *
 * Downloads @url into the artwork cache on a worker thread (a URL already
 * there is not fetched again).
 */
void
launch_metadata_fetcher_download_async(
	LaunchMetadataFetcher *self,
	const gchar           *url,
	GCancellable          *cancellable,
	GAsyncReadyCallback    callback,
	gpointer               user_data
){
	g_autoptr(GTask) task = NULL;
	ArtData *art;

	g_return_if_fail(LAUNCH_IS_METADATA_FETCHER(self));
	g_return_if_fail(url != NULL);
	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, launch_metadata_fetcher_download_async);
	art = g_new0(ArtData, 1);
	art->url = g_strdup(url);
	g_task_set_task_data(task, art, art_data_free);
	g_task_run_in_thread(task, download_thread);
}

/**
 * launch_metadata_fetcher_download_finish:
 * @self: a #LaunchMetadataFetcher
 * @result: the result
 * @error: return location for a #GError
 *
 * Returns: (transfer full) (nullable): the local file
 */
gchar *
launch_metadata_fetcher_download_finish(
	LaunchMetadataFetcher  *self,
	GAsyncResult           *result,
	GError                **error
){
	g_return_val_if_fail(g_task_is_valid(result, self), NULL);
	return g_task_propagate_pointer(G_TASK(result), error);
}

/**
 * launch_metadata_apply:
 * @library: the library
 * @item: the item the record is about
 * @record: a fetched record
 * @force: replace values sources set before (never your own)
 * @error: return location for a #GError
 *
 * Writes @record to the library: the description when the item has none
 * (with @force, unless you edited it), metadata fields, artwork the item
 * lacks (with @force, any not chosen by you), new links, and screenshots
 * as links.
 *
 * Returns: how many things changed, or 0 with @error set
 */
guint
launch_metadata_apply(
	LaunchLibrary               *library,
	LaunchItem                  *item,
	const LaunchMetadataRecord  *record,
	gboolean                     force,
	GError                     **error
){
	static const struct { const gchar *name; LaunchArtworkKind kind; gsize offset; } art[] = {
		{ "cover", LAUNCH_ARTWORK_COVER, G_STRUCT_OFFSET(LaunchMetadataRecord, cover) },
		{ "hero", LAUNCH_ARTWORK_HERO, G_STRUCT_OFFSET(LaunchMetadataRecord, hero) },
		{ "logo", LAUNCH_ARTWORK_LOGO, G_STRUCT_OFFSET(LaunchMetadataRecord, logo) },
		{ "icon", LAUNCH_ARTWORK_ICON, G_STRUCT_OFFSET(LaunchMetadataRecord, icon) },
	};
	g_autoptr(GPtrArray) links = NULL;
	GHashTableIter iter;
	gpointer key;
	gpointer value;
	const gchar *id;
	guint changes;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(library), 0);
	g_return_val_if_fail(LAUNCH_IS_ITEM(item), 0);
	g_return_val_if_fail(record != NULL, 0);
	id = launch_item_get_id(item);
	changes = 0;

	/* the description */
	if (record->description != NULL &&
	    (*launch_item_get_description(item) == '\0' ||
	     (force && !launch_item_is_user_field(item, "description") &&
	      g_strcmp0(launch_item_get_description(item), record->description) != 0)))
	{
		g_autoptr(LaunchItem) copy = launch_item_copy(item);

		launch_item_set_description(copy, record->description);
		/* set by a source, not by you: drop the edit mark the setter made,
		 * so a later fetch (or rescan) may replace it */
		g_strfreev(launch_item_take_edited(copy));
		if (!launch_library_save_item(library, copy, error))
			return 0;
		changes++;
	}

	/* facts */
	g_hash_table_iter_init(&iter, record->fields);
	while (g_hash_table_iter_next(&iter, &key, &value))
	{
		g_autofree gchar *current = NULL;
		g_autoptr(GError) local = NULL;

		if (is_internal(key))
			continue;
		current = launch_library_get_metadata(library, id, key);
		if (current != NULL && (!force || g_strcmp0(current, value) == 0))
			continue;
		/* the library keeps a "user" value whatever we say */
		if (launch_library_set_metadata(library, id, key, value, source_of(record, "field_source.", key), &local))
			changes++;
	}

	/* artwork the item lacks (or, forced, any but yours) */
	for (i = 0; i < G_N_ELEMENTS(art); i++)
	{
		const gchar *path = G_STRUCT_MEMBER(const gchar *, record, art[i].offset);
		g_autoptr(LaunchArtwork) existing = NULL;
		g_autofree gchar *url_key = g_strconcat(ARTWORK_URL_PREFIX, art[i].name, NULL);

		if (path == NULL)
			continue;
		existing = launch_library_get_artwork(library, id, art[i].kind);
		if (existing != NULL && *existing->path != '\0' && g_file_test(existing->path, G_FILE_TEST_IS_REGULAR) &&
		    (!force || g_strcmp0(existing->source, "user") == 0 || g_strcmp0(existing->path, path) == 0))
			continue;
		if (launch_library_set_artwork(library, id, art[i].kind, path, g_hash_table_lookup(record->fields, url_key),
		                               source_of(record, "artwork_source.", art[i].name), NULL))
			changes++;
	}

	/* links and screenshots the item does not have yet */
	links = launch_library_list_links(library, id);
	for (i = 0; record->links[i] != NULL; i++)
	{
		g_auto(GStrv) parts = g_strsplit(record->links[i], "\t", 2);
		gboolean known = FALSE;
		guint j;

		if (parts[0] == NULL || parts[1] == NULL)
			continue;
		for (j = 0; j < links->len && !known; j++)
			known = g_strcmp0(((LaunchLink *)g_ptr_array_index(links, j))->url, parts[1]) == 0;
		if (!known)
		{
			g_autoptr(LaunchLink) link = launch_library_add_link(library, id, parts[1], parts[0], "metadata", NULL);

			if (link != NULL)
				changes++;
		}
	}
	for (i = 0; record->screenshots[i] != NULL; i++)
	{
		gboolean known = FALSE;
		guint j;

		if (!g_str_has_prefix(record->screenshots[i], "http"))
			continue;
		for (j = 0; j < links->len && !known; j++)
			known = g_strcmp0(((LaunchLink *)g_ptr_array_index(links, j))->url, record->screenshots[i]) == 0;
		if (!known)
		{
			g_autofree gchar *label = g_strdup_printf("Screenshot %u", i + 1);
			g_autoptr(LaunchLink) link = launch_library_add_link(library, id, record->screenshots[i], label,
			                                                     "screenshot", NULL);

			if (link != NULL)
				changes++;
		}
	}
	return changes;
}
