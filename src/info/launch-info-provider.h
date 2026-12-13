/* launch-info-provider.h - online and local metadata sources
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_INFO_PROVIDER_H
#define LAUNCH_INFO_PROVIDER_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <gio/gio.h>
#include "core/launch-types.h"
#include "model/launch-item.h"
#include "model/launch-records.h"

G_BEGIN_DECLS

/**
 * LaunchInfoQuery:
 * @item_id: the item's id
 * @title: its title
 * @kind: its kind
 * @provider: its provider id
 * @provider_ref: its provider reference (a Steam app id, SYSTEM:PATH, ...)
 * @system: for ROMs the emulator system ("snes"), else %NULL
 * @file: for ROMs and programs the local file, else %NULL
 * @language: the preferred language (`metadata.language`)
 *
 * What a source may know about an item: a copy, safe to read on a worker
 * thread while the library keeps changing.
 */
typedef struct
{
	gchar          *item_id;
	gchar          *title;
	LaunchItemKind  kind;
	gchar          *provider;
	gchar          *provider_ref;
	gchar          *system;
	gchar          *file;
	gchar          *language;
} LaunchInfoQuery;

#define LAUNCH_TYPE_INFO_QUERY (launch_info_query_get_type ())
GType
launch_info_query_get_type(
	void
) G_GNUC_CONST;

LaunchInfoQuery *
launch_info_query_new(
	LaunchItem  *item,
	const gchar *language
);

LaunchInfoQuery *
launch_info_query_copy(
	const LaunchInfoQuery *query
);

void
launch_info_query_free(
	LaunchInfoQuery *query
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchInfoQuery, launch_info_query_free)

/**
 * LaunchMetadataRecord:
 * @source: the source's id
 * @title: the title the source knows the item by, or %NULL
 * @description: a description, or %NULL
 * @fields: (element-type utf8 utf8): metadata: developer, publisher,
 *   genres, release_date, players, ...
 * @cover: cover art: a URL from a source, a local path once cached
 * @hero: a hero/banner image
 * @logo: a logo
 * @icon: an icon
 * @screenshots: (array zero-terminated=1): screenshots
 * @links: (array zero-terminated=1): related links as "LABEL\tURL"
 *
 * What one source (or several, merged) found about an item.
 */
typedef struct
{
	gchar       *source;
	gchar       *title;
	gchar       *description;
	GHashTable  *fields;
	gchar       *cover;
	gchar       *hero;
	gchar       *logo;
	gchar       *icon;
	gchar      **screenshots;
	gchar      **links;
} LaunchMetadataRecord;

#define LAUNCH_TYPE_METADATA_RECORD (launch_metadata_record_get_type ())
GType
launch_metadata_record_get_type(
	void
) G_GNUC_CONST;

LaunchMetadataRecord *
launch_metadata_record_new(
	const gchar *source
);

LaunchMetadataRecord *
launch_metadata_record_copy(
	const LaunchMetadataRecord *record
);

void
launch_metadata_record_free(
	LaunchMetadataRecord *record
);

void
launch_metadata_record_set_field(
	LaunchMetadataRecord *record,
	const gchar          *key,
	const gchar          *value
);

void
launch_metadata_record_add_link(
	LaunchMetadataRecord *record,
	const gchar          *label,
	const gchar          *url
);

void
launch_metadata_record_add_screenshot(
	LaunchMetadataRecord *record,
	const gchar          *url
);

gboolean
launch_metadata_record_is_empty(
	const LaunchMetadataRecord *record
);

void
launch_metadata_record_merge(
	LaunchMetadataRecord       *into,
	const LaunchMetadataRecord *from
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchMetadataRecord, launch_metadata_record_free)

/**
 * LaunchArtworkChoice:
 * @url: the full image
 * @thumb: (nullable): a small version for a picker (@url when %NULL)
 * @width: its width in pixels (0 when unknown)
 * @height: its height in pixels (0 when unknown)
 * @source: the source's id ("steamgriddb", "steam")
 * @label: (nullable): who made it, a style ("by alice · alternate")
 *
 * One image a source offers for an item (launch_info_provider_list_artwork()).
 */
typedef struct
{
	gchar *url;
	gchar *thumb;
	gint   width;
	gint   height;
	gchar *source;
	gchar *label;
} LaunchArtworkChoice;

#define LAUNCH_TYPE_ARTWORK_CHOICE (launch_artwork_choice_get_type ())
GType
launch_artwork_choice_get_type(
	void
) G_GNUC_CONST;

LaunchArtworkChoice *
launch_artwork_choice_new(
	const gchar *source,
	const gchar *url,
	const gchar *thumb,
	gint         width,
	gint         height,
	const gchar *label
);

LaunchArtworkChoice *
launch_artwork_choice_copy(
	const LaunchArtworkChoice *choice
);

void
launch_artwork_choice_free(
	LaunchArtworkChoice *choice
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchArtworkChoice, launch_artwork_choice_free)

#define LAUNCH_TYPE_INFO_PROVIDER (launch_info_provider_get_type ())
G_DECLARE_INTERFACE(LaunchInfoProvider, launch_info_provider, LAUNCH, INFO_PROVIDER, GObject)

/**
 * LaunchInfoProviderInterface:
 * @parent_iface: the parent interface
 * @get_id: the source's id ("steam", "wikipedia"); required
 * @get_name: a display name; optional, defaults to the id
 * @get_secrets: (nullable): the secret names it needs (see
 *   launch_secret_lookup()), %NULL-terminated; optional, defaults to none
 * @handles: whether it can say something about @query (a Steam store
 *   source only knows Steam items); optional, defaults to %TRUE
 * @fetch: looks @query up.  Runs on a worker thread: use @session (a
 *   synchronous #SoupSession of that thread, as a #GObject) and only
 *   thread-safe calls.  Returns %NULL without an error when it found
 *   nothing; required
 * @list_artwork: every image of one kind it has for @query (all its
 *   covers, say), for you to choose from; on a worker thread like
 *   @fetch.  Optional: without it the source offers no choices
 *
 * A source of descriptions, facts, artwork and links.
 */
struct _LaunchInfoProviderInterface
{
	GTypeInterface parent_iface;

	const gchar *          (*get_id)(LaunchInfoProvider *self);
	const gchar *          (*get_name)(LaunchInfoProvider *self);
	const gchar * const *  (*get_secrets)(LaunchInfoProvider *self);
	gboolean               (*handles)(LaunchInfoProvider *self, const LaunchInfoQuery *query);
	LaunchMetadataRecord * (*fetch)(LaunchInfoProvider *self, const LaunchInfoQuery *query, GObject *session,
	                                GCancellable *cancellable, GError **error);
	GPtrArray *            (*list_artwork)(LaunchInfoProvider *self, const LaunchInfoQuery *query,
	                                       LaunchArtworkKind kind, GObject *session, GCancellable *cancellable,
	                                       GError **error);

	/*< private >*/
	gpointer padding[7];
};

const gchar *
launch_info_provider_get_id(
	LaunchInfoProvider *self
);

const gchar *
launch_info_provider_get_name(
	LaunchInfoProvider *self
);

const gchar * const *
launch_info_provider_get_secrets(
	LaunchInfoProvider *self
);

gboolean
launch_info_provider_handles(
	LaunchInfoProvider    *self,
	const LaunchInfoQuery *query
);

gboolean
launch_info_provider_is_configured(
	LaunchInfoProvider  *self,
	GError             **error
);

LaunchMetadataRecord *
launch_info_provider_fetch(
	LaunchInfoProvider     *self,
	const LaunchInfoQuery  *query,
	GObject                *session,
	GCancellable           *cancellable,
	GError                **error
);

GPtrArray *
launch_info_provider_list_artwork(
	LaunchInfoProvider     *self,
	const LaunchInfoQuery  *query,
	LaunchArtworkKind       kind,
	GObject                *session,
	GCancellable           *cancellable,
	GError                **error
);

G_END_DECLS

#endif /* LAUNCH_INFO_PROVIDER_H */
