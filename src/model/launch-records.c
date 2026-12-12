/* launch-records.c - notes, links, artwork and collections
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "librelaunch.h"
#include "model/launch-model-private.h"

/* -- boxed records: plain copy/free ----------------------------------------- */

G_DEFINE_BOXED_TYPE(LaunchNote, launch_note, launch_note_copy, launch_note_free)
G_DEFINE_BOXED_TYPE(LaunchSaveBackup, launch_save_backup, launch_save_backup_copy, launch_save_backup_free)
G_DEFINE_BOXED_TYPE(LaunchLink, launch_link, launch_link_copy, launch_link_free)
G_DEFINE_BOXED_TYPE(LaunchArtwork, launch_artwork, launch_artwork_copy, launch_artwork_free)
G_DEFINE_BOXED_TYPE(LaunchMetadataEntry, launch_metadata_entry, launch_metadata_entry_copy,
                    launch_metadata_entry_free)

/**
 * launch_note_copy:
 * @note: a #LaunchNote
 *
 * Returns: (transfer full): an independent copy
 */
LaunchNote *
launch_note_copy(
	const LaunchNote *note
){
	LaunchNote *copy;

	g_return_val_if_fail(note != NULL, NULL);
	copy = g_new0(LaunchNote, 1);
	copy->id = note->id;
	copy->item_id = g_strdup(note->item_id);
	copy->text = g_strdup(note->text);
	copy->created = note->created;
	copy->updated = note->updated;
	return copy;
}

/**
 * launch_note_free:
 * @note: (nullable): a #LaunchNote
 */
void
launch_note_free(
	LaunchNote *note
){
	if (note == NULL)
		return;
	g_free(note->item_id);
	g_free(note->text);
	g_free(note);
}

/**
 * launch_link_copy:
 * @link: a #LaunchLink
 *
 * Returns: (transfer full): an independent copy
 */
LaunchLink *
launch_link_copy(
	const LaunchLink *link
){
	LaunchLink *copy;

	g_return_val_if_fail(link != NULL, NULL);
	copy = g_new0(LaunchLink, 1);
	copy->id = link->id;
	copy->item_id = g_strdup(link->item_id);
	copy->url = g_strdup(link->url);
	copy->label = g_strdup(link->label);
	copy->kind = g_strdup(link->kind);
	copy->position = link->position;
	return copy;
}

/**
 * launch_link_free:
 * @link: (nullable): a #LaunchLink
 */
void
launch_link_free(
	LaunchLink *link
){
	if (link == NULL)
		return;
	g_free(link->item_id);
	g_free(link->url);
	g_free(link->label);
	g_free(link->kind);
	g_free(link);
}

/**
 * launch_artwork_copy:
 * @artwork: a #LaunchArtwork
 *
 * Returns: (transfer full): an independent copy
 */
LaunchArtwork *
launch_artwork_copy(
	const LaunchArtwork *artwork
){
	LaunchArtwork *copy;

	g_return_val_if_fail(artwork != NULL, NULL);
	copy = g_new0(LaunchArtwork, 1);
	copy->item_id = g_strdup(artwork->item_id);
	copy->kind = artwork->kind;
	copy->path = g_strdup(artwork->path);
	copy->url = g_strdup(artwork->url);
	copy->source = g_strdup(artwork->source);
	copy->updated = artwork->updated;
	return copy;
}

/**
 * launch_artwork_free:
 * @artwork: (nullable): a #LaunchArtwork
 */
void
launch_artwork_free(
	LaunchArtwork *artwork
){
	if (artwork == NULL)
		return;
	g_free(artwork->item_id);
	g_free(artwork->path);
	g_free(artwork->url);
	g_free(artwork->source);
	g_free(artwork);
}

/**
 * launch_metadata_entry_copy:
 * @entry: a #LaunchMetadataEntry
 *
 * Returns: (transfer full): an independent copy
 */
LaunchMetadataEntry *
launch_metadata_entry_copy(
	const LaunchMetadataEntry *entry
){
	LaunchMetadataEntry *copy;

	g_return_val_if_fail(entry != NULL, NULL);
	copy = g_new0(LaunchMetadataEntry, 1);
	copy->key = g_strdup(entry->key);
	copy->value = g_strdup(entry->value);
	copy->source = g_strdup(entry->source);
	copy->updated = entry->updated;
	return copy;
}

/**
 * launch_metadata_entry_free:
 * @entry: (nullable): a #LaunchMetadataEntry
 */
void
launch_metadata_entry_free(
	LaunchMetadataEntry *entry
){
	if (entry == NULL)
		return;
	g_free(entry->key);
	g_free(entry->value);
	g_free(entry->source);
	g_free(entry);
}

G_DEFINE_BOXED_TYPE(LaunchSessionRecord, launch_session_record, launch_session_record_copy,
                    launch_session_record_free)

/**
 * launch_session_record_copy:
 * @record: a #LaunchSessionRecord
 *
 * Returns: (transfer full): an independent copy
 */
LaunchSessionRecord *
launch_session_record_copy(
	const LaunchSessionRecord *record
){
	LaunchSessionRecord *copy;

	g_return_val_if_fail(record != NULL, NULL);
	copy = g_new0(LaunchSessionRecord, 1);
	*copy = *record;
	copy->item_id = g_strdup(record->item_id);
	copy->profile_id = g_strdup(record->profile_id);
	copy->scope = g_strdup(record->scope);
	copy->log_path = g_strdup(record->log_path);
	return copy;
}

/**
 * launch_session_record_free:
 * @record: (nullable): a #LaunchSessionRecord
 */
void
launch_session_record_free(
	LaunchSessionRecord *record
){
	if (record == NULL)
		return;
	g_free(record->item_id);
	g_free(record->profile_id);
	g_free(record->scope);
	g_free(record->log_path);
	g_free(record);
}

/* -- LaunchCollection ---------------------------------------------------------- */

/**
 * LaunchCollection:
 *
 * A named group of items.  A *manual* collection lists its members; a
 * *smart* collection has an LQL query and contains whatever the query
 * returns (`items | filter "rpg" in tags and playtime_h < 1`).  Persist
 * changes with launch_library_save_collection().
 */
struct _LaunchCollection
{
	GObject  parent_instance;

	gchar   *id;
	gchar   *name;
	gchar   *description;
	gchar   *icon;
	gchar   *query;
	gint     position;
};

G_DEFINE_FINAL_TYPE(LaunchCollection, launch_collection, G_TYPE_OBJECT)

enum
{
	COL_PROP_0,
	COL_PROP_ID,
	COL_PROP_NAME,
	COL_PROP_DESCRIPTION,
	COL_PROP_ICON,
	COL_PROP_QUERY,
	COL_PROP_POSITION,
	COL_N_PROPS
};

static GParamSpec *col_props[COL_N_PROPS];

static void
launch_collection_finalize(
	GObject *object
){
	LaunchCollection *self;

	self = LAUNCH_COLLECTION(object);
	g_free(self->id);
	g_free(self->name);
	g_free(self->description);
	g_free(self->icon);
	g_free(self->query);
	G_OBJECT_CLASS(launch_collection_parent_class)->finalize(object);
}

static void
launch_collection_get_property(
	GObject    *object,
	guint       prop_id,
	GValue     *value,
	GParamSpec *pspec
){
	LaunchCollection *self;

	self = LAUNCH_COLLECTION(object);
	switch (prop_id)
	{
	case COL_PROP_ID:          g_value_set_string(value, self->id); break;
	case COL_PROP_NAME:        g_value_set_string(value, self->name); break;
	case COL_PROP_DESCRIPTION: g_value_set_string(value, self->description); break;
	case COL_PROP_ICON:        g_value_set_string(value, self->icon); break;
	case COL_PROP_QUERY:       g_value_set_string(value, self->query); break;
	case COL_PROP_POSITION:    g_value_set_int(value, self->position); break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
	}
}

static void
launch_collection_set_property(
	GObject      *object,
	guint         prop_id,
	const GValue *value,
	GParamSpec   *pspec
){
	LaunchCollection *self;

	self = LAUNCH_COLLECTION(object);
	switch (prop_id)
	{
	case COL_PROP_NAME:        launch_collection_set_name(self, g_value_get_string(value)); break;
	case COL_PROP_DESCRIPTION: launch_collection_set_description(self, g_value_get_string(value)); break;
	case COL_PROP_ICON:        launch_collection_set_icon(self, g_value_get_string(value)); break;
	case COL_PROP_QUERY:       launch_collection_set_query(self, g_value_get_string(value)); break;
	case COL_PROP_POSITION:    launch_collection_set_position(self, g_value_get_int(value)); break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
	}
}

static void
launch_collection_class_init(
	LaunchCollectionClass *klass
){
	GObjectClass *object_class;
	const GParamFlags rw = G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS;

	object_class = G_OBJECT_CLASS(klass);
	object_class->finalize = launch_collection_finalize;
	object_class->get_property = launch_collection_get_property;
	object_class->set_property = launch_collection_set_property;

	/**
	 * LaunchCollection:id:
	 *
	 * The stable identifier, assigned when first saved.
	 */
	col_props[COL_PROP_ID] = g_param_spec_string("id", NULL, NULL, NULL,
	                                             G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
	/**
	 * LaunchCollection:name:
	 *
	 * The collection's unique name.
	 */
	col_props[COL_PROP_NAME] = g_param_spec_string("name", NULL, NULL, "", rw);
	/**
	 * LaunchCollection:description:
	 *
	 * A description.
	 */
	col_props[COL_PROP_DESCRIPTION] = g_param_spec_string("description", NULL, NULL, "", rw);
	/**
	 * LaunchCollection:icon:
	 *
	 * An icon name.
	 */
	col_props[COL_PROP_ICON] = g_param_spec_string("icon", NULL, NULL, "", rw);
	/**
	 * LaunchCollection:query:
	 *
	 * The LQL query of a smart collection; empty for a manual one.
	 */
	col_props[COL_PROP_QUERY] = g_param_spec_string("query", NULL, NULL, "", rw);
	/**
	 * LaunchCollection:position:
	 *
	 * The order in the sidebar.
	 */
	col_props[COL_PROP_POSITION] = g_param_spec_int("position", NULL, NULL, 0, G_MAXINT, 0, rw);
	g_object_class_install_properties(object_class, COL_N_PROPS, col_props);
}

static void
launch_collection_init(
	LaunchCollection *self
){
	self->name = g_strdup("");
	self->description = g_strdup("");
	self->icon = g_strdup("");
	self->query = g_strdup("");
}

/* replaces a string field and notifies when it changed */
static void
collection_set(
	LaunchCollection *self,
	gchar           **field,
	const gchar      *value,
	guint             prop
){
	if (value == NULL)
		value = "";
	if (g_strcmp0(*field, value) == 0)
		return;
	g_free(*field);
	*field = g_strdup(value);
	g_object_notify_by_pspec(G_OBJECT(self), col_props[prop]);
}

/* library-private: identity from storage */
void
launch_collection_load_id(
	LaunchCollection *self,
	const gchar      *id
){
	collection_set(self, &self->id, id, COL_PROP_ID);
}

/**
 * launch_collection_new:
 * @name: the collection's name
 * @query: (nullable): an LQL query for a smart collection, %NULL or empty
 *   for a manual one
 *
 * Returns: (transfer full): a new, unsaved collection
 */
LaunchCollection *
launch_collection_new(
	const gchar *name,
	const gchar *query
){
	LaunchCollection *self;

	g_return_val_if_fail(name != NULL, NULL);
	self = g_object_new(LAUNCH_TYPE_COLLECTION, NULL);
	launch_collection_set_name(self, name);
	launch_collection_set_query(self, query);
	return self;
}

/**
 * launch_collection_get_id:
 * @self: a #LaunchCollection
 *
 * Returns: (transfer none) (nullable): the id, %NULL until saved
 */
const gchar *
launch_collection_get_id(
	LaunchCollection *self
){
	g_return_val_if_fail(LAUNCH_IS_COLLECTION(self), NULL);
	return self->id;
}

/**
 * launch_collection_get_name:
 * @self: a #LaunchCollection
 *
 * Returns: (transfer none): the name
 */
const gchar *
launch_collection_get_name(
	LaunchCollection *self
){
	g_return_val_if_fail(LAUNCH_IS_COLLECTION(self), NULL);
	return self->name;
}

/**
 * launch_collection_set_name:
 * @self: a #LaunchCollection
 * @name: the new name
 */
void
launch_collection_set_name(
	LaunchCollection *self,
	const gchar      *name
){
	g_return_if_fail(LAUNCH_IS_COLLECTION(self));
	collection_set(self, &self->name, name, COL_PROP_NAME);
}

/**
 * launch_collection_get_description:
 * @self: a #LaunchCollection
 *
 * Returns: (transfer none): the description
 */
const gchar *
launch_collection_get_description(
	LaunchCollection *self
){
	g_return_val_if_fail(LAUNCH_IS_COLLECTION(self), NULL);
	return self->description;
}

/**
 * launch_collection_set_description:
 * @self: a #LaunchCollection
 * @description: the description
 */
void
launch_collection_set_description(
	LaunchCollection *self,
	const gchar      *description
){
	g_return_if_fail(LAUNCH_IS_COLLECTION(self));
	collection_set(self, &self->description, description, COL_PROP_DESCRIPTION);
}

/**
 * launch_collection_get_icon:
 * @self: a #LaunchCollection
 *
 * Returns: (transfer none): the icon name
 */
const gchar *
launch_collection_get_icon(
	LaunchCollection *self
){
	g_return_val_if_fail(LAUNCH_IS_COLLECTION(self), NULL);
	return self->icon;
}

/**
 * launch_collection_set_icon:
 * @self: a #LaunchCollection
 * @icon: an icon name
 */
void
launch_collection_set_icon(
	LaunchCollection *self,
	const gchar      *icon
){
	g_return_if_fail(LAUNCH_IS_COLLECTION(self));
	collection_set(self, &self->icon, icon, COL_PROP_ICON);
}

/**
 * launch_collection_get_query:
 * @self: a #LaunchCollection
 *
 * Returns: (transfer none): the LQL query (empty for a manual collection)
 */
const gchar *
launch_collection_get_query(
	LaunchCollection *self
){
	g_return_val_if_fail(LAUNCH_IS_COLLECTION(self), NULL);
	return self->query;
}

/**
 * launch_collection_set_query:
 * @self: a #LaunchCollection
 * @query: (nullable): an LQL query, or empty for a manual collection
 */
void
launch_collection_set_query(
	LaunchCollection *self,
	const gchar      *query
){
	g_return_if_fail(LAUNCH_IS_COLLECTION(self));
	collection_set(self, &self->query, query, COL_PROP_QUERY);
}

/**
 * launch_collection_is_smart:
 * @self: a #LaunchCollection
 *
 * Returns: %TRUE if the collection is defined by a query
 */
gboolean
launch_collection_is_smart(
	LaunchCollection *self
){
	g_return_val_if_fail(LAUNCH_IS_COLLECTION(self), FALSE);
	return *self->query != '\0';
}

/**
 * launch_collection_get_position:
 * @self: a #LaunchCollection
 *
 * Returns: the order in the sidebar
 */
gint
launch_collection_get_position(
	LaunchCollection *self
){
	g_return_val_if_fail(LAUNCH_IS_COLLECTION(self), 0);
	return self->position;
}

/**
 * launch_collection_set_position:
 * @self: a #LaunchCollection
 * @position: the order in the sidebar
 */
void
launch_collection_set_position(
	LaunchCollection *self,
	gint              position
){
	g_return_if_fail(LAUNCH_IS_COLLECTION(self));
	position = MAX(position, 0);
	if (self->position == position)
		return;
	self->position = position;
	g_object_notify_by_pspec(G_OBJECT(self), col_props[COL_PROP_POSITION]);
}

/**
 * launch_save_backup_copy:
 * @backup: a #LaunchSaveBackup
 *
 * Returns: (transfer full): an independent copy
 */
LaunchSaveBackup *
launch_save_backup_copy(
	const LaunchSaveBackup *backup
){
	LaunchSaveBackup *copy;

	g_return_val_if_fail(backup != NULL, NULL);
	copy = g_new0(LaunchSaveBackup, 1);
	copy->id = backup->id;
	copy->item_id = g_strdup(backup->item_id);
	copy->path = g_strdup(backup->path);
	copy->created = backup->created;
	copy->size = backup->size;
	copy->files = backup->files;
	copy->format = g_strdup(backup->format);
	copy->reason = g_strdup(backup->reason);
	copy->fingerprint = g_strdup(backup->fingerprint);
	return copy;
}

/**
 * launch_save_backup_free:
 * @backup: (nullable): a #LaunchSaveBackup
 */
void
launch_save_backup_free(
	LaunchSaveBackup *backup
){
	if (backup == NULL)
		return;
	g_free(backup->item_id);
	g_free(backup->path);
	g_free(backup->format);
	g_free(backup->reason);
	g_free(backup->fingerprint);
	g_free(backup);
}
