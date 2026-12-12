/* launch-library.c - the library: items, the model, tags and search
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include <string.h>
#include <json-glib/json-glib.h>
#include "store/launch-library-private.h"

/**
 * LaunchLibrary:
 *
 * Every item and its records, backed by an SQLite database (WAL, so the
 * CLI and a running GUI share it).  The library is the one write boundary
 * for records: adding, editing and removing items, profiles, tags, notes,
 * links, metadata, artwork and collections all go through it, inside a
 * transaction, with validation, an optimistic version check where two
 * processes may edit the same row, and a signal afterwards.
 *
 * The library is a #GListModel of #LaunchItem sorted by sort title.  Its
 * items are the canonical objects: every view shares them.
 */

static void launch_library_list_model_init(GListModelInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(LaunchLibrary, launch_library, G_TYPE_OBJECT,
                              G_IMPLEMENT_INTERFACE(G_TYPE_LIST_MODEL, launch_library_list_model_init))

guint launch_library_signals[LAUNCH_LIBRARY_N_SIGNALS];

/* the item columns, in the order item_from_row() reads them */
#define ITEM_COLUMNS \
	"i.id, i.title, i.sort_title, i.kind, i.provider, i.provider_ref, i.icon, i.description, i.favorite," \
	" i.hidden, i.rating, i.status, i.added_at, i.updated_at, i.last_played, i.playtime, i.launch_count," \
	" i.version, i.user_fields," \
	" (SELECT group_concat(name, char(31)) FROM (SELECT t.name FROM item_tags it JOIN tags t" \
	"   ON t.id = it.tag_id WHERE it.item_id = i.id ORDER BY t.name COLLATE NOCASE))"

/* -- GListModel ---------------------------------------------------------- */

static GType
launch_library_get_item_type(
	GListModel *model
){
	(void)model;
	return LAUNCH_TYPE_ITEM;
}

static guint
launch_library_get_n_items(
	GListModel *model
){
	return LAUNCH_LIBRARY(model)->items->len;
}

static gpointer
launch_library_get_list_item(
	GListModel *model,
	guint       position
){
	LaunchLibrary *self;

	self = LAUNCH_LIBRARY(model);
	if (position >= self->items->len)
		return NULL;
	return g_object_ref(g_ptr_array_index(self->items, position));
}

static void
launch_library_list_model_init(
	GListModelInterface *iface
){
	iface->get_item_type = launch_library_get_item_type;
	iface->get_n_items = launch_library_get_n_items;
	iface->get_item = launch_library_get_list_item;
}

/* -- ordering ---------------------------------------------------------------- */

/* sort title, then title, then id: a total, stable order */
static gint
compare_items(
	LaunchItem *a,
	LaunchItem *b
){
	gint cmp;

	cmp = g_utf8_collate(launch_item_get_sort_title(a), launch_item_get_sort_title(b));
	if (cmp != 0)
		return cmp;
	cmp = g_utf8_collate(launch_item_get_title(a), launch_item_get_title(b));
	if (cmp != 0)
		return cmp;
	return g_strcmp0(launch_item_get_id(a), launch_item_get_id(b));
}

static gint
compare_item_ptrs(
	gconstpointer a,
	gconstpointer b
){
	return compare_items(*(LaunchItem **)a, *(LaunchItem **)b);
}

/* the position where @item belongs (binary search) */
static guint
insertion_point(
	LaunchLibrary *self,
	LaunchItem    *item
){
	guint lo;
	guint hi;

	lo = 0;
	hi = self->items->len;
	while (lo < hi)
	{
		guint mid = lo + (hi - lo) / 2;

		if (compare_items(g_ptr_array_index(self->items, mid), item) < 0)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo;
}

static guint
position_of(
	LaunchLibrary *self,
	LaunchItem    *item
){
	guint i;

	if (g_ptr_array_find(self->items, item, &i))
		return i;
	return G_MAXUINT;
}

static gchar *alias_key(const gchar *provider, const gchar *provider_ref);

/* the provider index: launch_library_find_item() without a scan (a sync
 * looks up every item it lists) */
static void
index_add(
	LaunchLibrary *self,
	LaunchItem    *item
){
	g_hash_table_replace(self->by_ref, alias_key(launch_item_get_provider(item), launch_item_get_provider_ref(item)),
	                     item);
}

static void
index_remove(
	LaunchLibrary *self,
	LaunchItem    *item
){
	g_autofree gchar *key = alias_key(launch_item_get_provider(item), launch_item_get_provider_ref(item));

	/* only its own entry (another item may hold the key after a reload) */
	if (g_hash_table_lookup(self->by_ref, key) == item)
		g_hash_table_remove(self->by_ref, key);
}

/* the whole index again, from @items */
static void
index_rebuild(
	LaunchLibrary *self
){
	guint i;

	g_hash_table_remove_all(self->by_ref);
	for (i = 0; i < self->items->len; i++)
		index_add(self, g_ptr_array_index(self->items, i));
}

/* adds @item (a reference is taken) to the model and the index */
static void
model_insert(
	LaunchLibrary *self,
	LaunchItem    *item
){
	guint pos;

	pos = insertion_point(self, item);
	g_ptr_array_insert(self->items, pos, g_object_ref(item));
	g_hash_table_insert(self->by_id, g_strdup(launch_item_get_id(item)), item);
	index_add(self, item);
	g_list_model_items_changed(G_LIST_MODEL(self), pos, 0, 1);
}

/* moves @item if a rename changed its place; always signals a change */
static void
model_resort(
	LaunchLibrary *self,
	LaunchItem    *item
){
	guint old_pos;
	guint new_pos;

	old_pos = position_of(self, item);
	if (old_pos == G_MAXUINT)
		return;
	g_ptr_array_steal_index(self->items, old_pos);
	new_pos = insertion_point(self, item);
	g_ptr_array_insert(self->items, new_pos, item);
	if (old_pos == new_pos)
		g_list_model_items_changed(G_LIST_MODEL(self), old_pos, 1, 1);
	else
	{
		g_list_model_items_changed(G_LIST_MODEL(self), old_pos, 1, 0);
		g_list_model_items_changed(G_LIST_MODEL(self), new_pos, 0, 1);
	}
}

/* -- rows ---------------------------------------------------------------------- */

static gint
enum_from_text(
	GType        type,
	const gchar *text,
	gint         fallback
){
	gint value;

	return launch_enum_from_nick(type, text, &value) ? value : fallback;
}

/* fills @item (new or canonical) from a row selected with ITEM_COLUMNS;
 * TRUE when a field changed */
static gboolean
item_from_row(
	LaunchItem *item,
	OrmRow     *row
){
	g_auto(GStrv) user_fields = NULL;
	g_auto(GStrv) tags = NULL;
	const gchar *fields_text;
	const gchar *tags_text;
	gboolean changed;

	fields_text = orm_row_get_string(row, 18);
	user_fields = fields_text != NULL && *fields_text != '\0' ? g_strsplit(fields_text, ",", -1)
	                                                         : g_new0(gchar *, 1);
	changed = launch_item_load(item, orm_row_get_string(row, 0), orm_row_get_string(row, 1), orm_row_get_string(row, 2),
	                 enum_from_text(LAUNCH_TYPE_ITEM_KIND, orm_row_get_string(row, 3), LAUNCH_ITEM_KIND_APP),
	                 orm_row_get_string(row, 4), orm_row_get_string(row, 5), orm_row_get_string(row, 6),
	                 orm_row_get_string(row, 7), orm_row_get_integer(row, 8) != 0, orm_row_get_integer(row, 9) != 0,
	                 (guint)orm_row_get_integer(row, 10),
	                 enum_from_text(LAUNCH_TYPE_ITEM_STATUS, orm_row_get_string(row, 11), LAUNCH_ITEM_STATUS_NONE),
	                 orm_row_get_integer(row, 12), orm_row_get_integer(row, 13), orm_row_get_integer(row, 14),
	                 orm_row_get_integer(row, 15), (guint)orm_row_get_integer(row, 16), orm_row_get_integer(row, 17),
	                 (const gchar * const *)user_fields);

	tags_text = orm_row_is_null(row, 19) ? NULL : orm_row_get_string(row, 19);
	tags = tags_text != NULL && *tags_text != '\0' ? g_strsplit(tags_text, "\x1f", -1) : g_new0(gchar *, 1);
	if (launch_item_load_tags(item, (const gchar * const *)tags))
		changed = TRUE;
	return changed;
}

/* re-reads one item into its canonical object; FALSE if it is gone */
static gboolean
reload_item(
	LaunchLibrary  *self,
	LaunchItem     *item,
	GError        **error
){
	g_autoptr(OrmResult) result = NULL;

	result = launch_store_query(self->store, error, "SELECT " ITEM_COLUMNS " FROM items i WHERE i.id = ?",
	                            LS_STR(launch_item_get_id(item)), NULL);
	if (result == NULL)
		return FALSE;
	if (!orm_result_next(result))
		return FALSE;
	index_remove(self, item);
	item_from_row(item, orm_result_get_row(result));
	if (self->by_id != NULL && g_hash_table_lookup(self->by_id, launch_item_get_id(item)) == item)
		index_add(self, item);
	return TRUE;
}

/* -- helpers shared with launch-library-records.c --------------------------- */

gint64
launch_library_now(
	void
){
	return g_get_real_time() / G_USEC_PER_SEC;
}

gboolean
launch_library_require_item(
	LaunchLibrary  *self,
	const gchar    *item_id,
	GError        **error
){
	if (item_id != NULL && g_hash_table_contains(self->by_id, item_id))
		return TRUE;
	g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no item with id \"%s\"",
	            item_id != NULL ? item_id : "");
	return FALSE;
}

void
launch_library_emit_records(
	LaunchLibrary *self,
	const gchar   *item_id,
	const gchar   *what
){
	g_signal_emit(self, launch_library_signals[LAUNCH_LIBRARY_SIGNAL_RECORDS_CHANGED], g_quark_from_string(what),
	              item_id, what);
}

gchar *
launch_library_strv_to_json(
	const gchar * const *strv
){
	g_autoptr(JsonBuilder) builder = NULL;
	g_autoptr(JsonNode) root = NULL;
	guint i;

	builder = json_builder_new();
	json_builder_begin_array(builder);
	for (i = 0; strv != NULL && strv[i] != NULL; i++)
		json_builder_add_string_value(builder, strv[i]);
	json_builder_end_array(builder);
	root = json_builder_get_root(builder);
	return json_to_string(root, FALSE);
}

gchar **
launch_library_json_to_strv(
	const gchar *json
){
	g_autoptr(JsonParser) parser = NULL;
	GPtrArray *out;
	JsonArray *array;
	JsonNode *root;
	guint i;

	out = g_ptr_array_new();
	parser = json_parser_new();
	if (json != NULL && json_parser_load_from_data(parser, json, -1, NULL))
	{
		root = json_parser_get_root(parser);
		if (root != NULL && JSON_NODE_HOLDS_ARRAY(root))
		{
			array = json_node_get_array(root);
			for (i = 0; i < json_array_get_length(array); i++)
			{
				JsonNode *element = json_array_get_element(array, i);

				if (JSON_NODE_HOLDS_VALUE(element) && json_node_get_value_type(element) == G_TYPE_STRING)
					g_ptr_array_add(out, g_strdup(json_node_get_string(element)));
			}
		}
	}
	g_ptr_array_add(out, NULL);
	return (gchar **)g_ptr_array_free(out, FALSE);
}

/*
 * launch_library_refresh_fts:
 *
 * Re-indexes one item: title, description, tags and the text of its
 * notes.  Called inside the transaction of every write that changes any
 * of those.
 */
gboolean
launch_library_refresh_fts(
	LaunchLibrary  *self,
	const gchar    *item_id,
	GError        **error
){
	if (!launch_store_exec(self->store, error, "DELETE FROM items_fts WHERE item_id = ?", LS_STR(item_id), NULL))
		return FALSE;
	return launch_store_exec(self->store, error,
		"INSERT INTO items_fts(item_id, title, description, tags, notes)"
		" SELECT i.id, i.title, i.description,"
		"  coalesce((SELECT group_concat(t.name, ' ') FROM item_tags it JOIN tags t ON t.id = it.tag_id"
		"            WHERE it.item_id = i.id), ''),"
		"  coalesce((SELECT group_concat(n.text, ' ') FROM notes n WHERE n.item_id = i.id), '')"
		" FROM items i WHERE i.id = ?", LS_STR(item_id), NULL);
}

/* -- GObject ------------------------------------------------------------------ */

static void
launch_library_dispose(
	GObject *object
){
	LaunchLibrary *self;

	self = LAUNCH_LIBRARY(object);
	/* borrowed index first, then its owner */
	if (self->by_id != NULL)
		g_hash_table_remove_all(self->by_id);
	if (self->by_ref != NULL)
		g_hash_table_remove_all(self->by_ref);
	if (self->items != NULL)
		g_ptr_array_set_size(self->items, 0);
	g_clear_object(&self->collections);
	g_clear_object(&self->store);
	G_OBJECT_CLASS(launch_library_parent_class)->dispose(object);
}

static void
launch_library_finalize(
	GObject *object
){
	LaunchLibrary *self;

	self = LAUNCH_LIBRARY(object);
	g_hash_table_unref(self->by_id);
	g_hash_table_unref(self->by_ref);
	g_hash_table_unref(self->aliases);
	g_strfreev(self->default_wrappers);
	g_ptr_array_unref(self->items);
	G_OBJECT_CLASS(launch_library_parent_class)->finalize(object);
}

static void
launch_library_class_init(
	LaunchLibraryClass *klass
){
	GObjectClass *object_class;

	object_class = G_OBJECT_CLASS(klass);
	object_class->dispose = launch_library_dispose;
	object_class->finalize = launch_library_finalize;

	/**
	 * LaunchLibrary::item-added:
	 * @self: the library
	 * @item: the new item
	 *
	 * Emitted after an item was added and is in the model.
	 */
	launch_library_signals[LAUNCH_LIBRARY_SIGNAL_ITEM_ADDED] =
		g_signal_new("item-added", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
		             G_TYPE_NONE, 1, LAUNCH_TYPE_ITEM);
	/**
	 * LaunchLibrary::item-changed:
	 * @self: the library
	 * @item: the item
	 *
	 * Emitted after an item's row was saved or reloaded with new values.
	 */
	launch_library_signals[LAUNCH_LIBRARY_SIGNAL_ITEM_CHANGED] =
		g_signal_new("item-changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
		             G_TYPE_NONE, 1, LAUNCH_TYPE_ITEM);
	/**
	 * LaunchLibrary::item-removed:
	 * @self: the library
	 * @item: the item, already out of the model
	 *
	 * Emitted after an item was removed.
	 */
	launch_library_signals[LAUNCH_LIBRARY_SIGNAL_ITEM_REMOVED] =
		g_signal_new("item-removed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
		             G_TYPE_NONE, 1, LAUNCH_TYPE_ITEM);
	/**
	 * LaunchLibrary::records-changed:
	 * @self: the library
	 * @item_id: the item whose records changed
	 * @what: "profiles", "notes", "links", "metadata", "artwork" or
	 *   "collections" (also the signal detail)
	 *
	 * Emitted after a per-item record changed, so a detail view can
	 * refresh the part it shows.
	 */
	launch_library_signals[LAUNCH_LIBRARY_SIGNAL_RECORDS_CHANGED] =
		g_signal_new("records-changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST | G_SIGNAL_DETAILED, 0, NULL,
		             NULL, NULL, G_TYPE_NONE, 2, G_TYPE_STRING, G_TYPE_STRING);
	/**
	 * LaunchLibrary::collections-changed:
	 * @self: the library
	 *
	 * Emitted after a collection was added, edited or removed, or its
	 * membership changed.
	 */
	launch_library_signals[LAUNCH_LIBRARY_SIGNAL_COLLECTIONS_CHANGED] =
		g_signal_new("collections-changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
		             G_TYPE_NONE, 0);
}

static void
launch_library_init(
	LaunchLibrary *self
){
	self->items = g_ptr_array_new_with_free_func(g_object_unref);
	self->by_id = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	self->by_ref = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	self->aliases = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);   /* owns its keys: refreshing an item replaces its id string */
	self->collections = g_list_store_new(LAUNCH_TYPE_COLLECTION);
}

/* -- opening and reloading ------------------------------------------------------ */

/* whether the items kept by a reload are in the same order in @old and
 * @fresh (then the model can be told of the rows added and removed alone) */
static gboolean
same_kept_order(
	GPtrArray  *old,
	GPtrArray  *fresh,
	GHashTable *kept
){
	guint i = 0;
	guint j = 0;

	for (;;)
	{
		while (i < old->len && !g_hash_table_contains(kept, g_ptr_array_index(old, i)))
			i++;
		while (j < fresh->len && !g_hash_table_contains(kept, g_ptr_array_index(fresh, j)))
			j++;
		if (i >= old->len || j >= fresh->len)
			return i >= old->len && j >= fresh->len;
		if (g_ptr_array_index(old, i) != g_ptr_array_index(fresh, j))
			return FALSE;
		i++;
		j++;
	}
}

/*
 * load_all_items:
 *
 * Reads every item.  Objects already in the model are reused (and updated
 * in place) so references held by views stay valid; new rows become new
 * objects; rows that disappeared are removed.
 *
 * On a reload the model is told only what changed: the rows removed and
 * added (in runs), and each row whose fields changed, which also gets
 * ::item-changed.  Only when a changed row moved (a rename) is the whole
 * model announced as replaced.  Another process writing the library (a
 * CLI sync) therefore costs a view the rows it touched, not a re-sort of
 * everything.
 */
static gboolean
load_all_items(
	LaunchLibrary  *self,
	GError        **error
){
	g_autoptr(OrmResult) result = NULL;
	g_autoptr(GPtrArray) fresh = NULL;
	g_autoptr(GPtrArray) added = NULL;
	g_autoptr(GPtrArray) removed = NULL;
	g_autoptr(GPtrArray) changed = NULL;
	g_autoptr(GHashTable) kept = NULL;
	gboolean reloading;
	guint i;

	result = launch_store_query(self->store, error, "SELECT " ITEM_COLUMNS " FROM items i", NULL);
	if (result == NULL)
		return FALSE;

	/* read every row into the existing object, or a new one */
	reloading = self->store_loaded;
	fresh = g_ptr_array_new_with_free_func(g_object_unref);
	added = g_ptr_array_new_with_free_func(g_object_unref);
	removed = g_ptr_array_new_with_free_func(g_object_unref);
	changed = g_ptr_array_new();
	kept = g_hash_table_new(g_direct_hash, g_direct_equal);
	while (orm_result_next(result))
	{
		OrmRow *row;
		LaunchItem *item;

		row = orm_result_get_row(result);
		item = g_hash_table_lookup(self->by_id, orm_row_get_string(row, 0));
		if (item != NULL)
		{
			g_object_ref(item);
			g_hash_table_add(kept, item);
			if (item_from_row(item, row))
				g_ptr_array_add(changed, item);
		}
		else
		{
			item = g_object_new(LAUNCH_TYPE_ITEM, NULL);
			item_from_row(item, row);
			if (reloading)
				g_ptr_array_add(added, g_object_ref(item));
		}
		g_ptr_array_add(fresh, item);
	}
	g_ptr_array_sort(fresh, compare_item_ptrs);
	for (i = 0; i < self->items->len; i++)
	{
		LaunchItem *item = g_ptr_array_index(self->items, i);

		if (!g_hash_table_contains(kept, item))
			g_ptr_array_add(removed, g_object_ref(item));
	}

	if (reloading && same_kept_order(self->items, fresh, kept))
	{
		g_autoptr(GHashTable) positions = NULL;

		/* the rows that went, from the end, a run at a time */
		i = self->items->len;
		while (i > 0)
		{
			guint end;

			if (g_hash_table_contains(kept, g_ptr_array_index(self->items, i - 1)))
			{
				i--;
				continue;
			}
			end = i;
			while (i > 0 && !g_hash_table_contains(kept, g_ptr_array_index(self->items, i - 1)))
			{
				g_hash_table_remove(self->by_id, launch_item_get_id(g_ptr_array_index(self->items, i - 1)));
				i--;
			}
			g_ptr_array_remove_range(self->items, i, end - i);
			g_list_model_items_changed(G_LIST_MODEL(self), i, end - i, 0);
		}

		/* the rows that came, at their final places, a run at a time */
		i = 0;
		while (i < fresh->len)
		{
			guint start;

			if (g_hash_table_contains(kept, g_ptr_array_index(fresh, i)))
			{
				i++;
				continue;
			}
			start = i;
			while (i < fresh->len && !g_hash_table_contains(kept, g_ptr_array_index(fresh, i)))
			{
				LaunchItem *item = g_ptr_array_index(fresh, i);

				g_ptr_array_insert(self->items, i, g_object_ref(item));
				g_hash_table_insert(self->by_id, g_strdup(launch_item_get_id(item)), item);
				i++;
			}
			g_list_model_items_changed(G_LIST_MODEL(self), start, 0, i - start);
		}

		/* the rows whose fields changed, in place */
		if (changed->len > 0)
		{
			positions = g_hash_table_new(g_direct_hash, g_direct_equal);
			for (i = 0; i < self->items->len; i++)
				g_hash_table_insert(positions, g_ptr_array_index(self->items, i), GUINT_TO_POINTER(i));
			for (i = 0; i < changed->len; i++)
			{
				guint pos = GPOINTER_TO_UINT(g_hash_table_lookup(positions, g_ptr_array_index(changed, i)));

				g_list_model_items_changed(G_LIST_MODEL(self), pos, 1, 1);
			}
		}
	}
	else
	{
		g_autoptr(GPtrArray) old = NULL;
		guint old_len = self->items->len;

		/* the first load, or a row moved: swap in the new array whole */
		old = g_steal_pointer(&self->items);
		g_hash_table_remove_all(self->by_id);
		self->items = g_steal_pointer(&fresh);
		for (i = 0; i < self->items->len; i++)
		{
			LaunchItem *item = g_ptr_array_index(self->items, i);

			g_hash_table_insert(self->by_id, g_strdup(launch_item_get_id(item)), item);
		}
		if (old_len > 0 || self->items->len > 0)
			g_list_model_items_changed(G_LIST_MODEL(self), 0, old_len, self->items->len);
	}
	index_rebuild(self);
	self->store_loaded = TRUE;

	/* the per-item signals, so listeners (events, views) see the changes */
	if (reloading)
	{
		for (i = 0; i < removed->len; i++)
			g_signal_emit(self, launch_library_signals[LAUNCH_LIBRARY_SIGNAL_ITEM_REMOVED], 0,
			              g_ptr_array_index(removed, i));
		for (i = 0; i < added->len; i++)
			g_signal_emit(self, launch_library_signals[LAUNCH_LIBRARY_SIGNAL_ITEM_ADDED], 0,
			              g_ptr_array_index(added, i));
		for (i = 0; i < changed->len; i++)
			g_signal_emit(self, launch_library_signals[LAUNCH_LIBRARY_SIGNAL_ITEM_CHANGED], 0,
			              g_ptr_array_index(changed, i));
	}
	return TRUE;
}

/* "provider\x1fref", the aliases key */
static gchar *
alias_key(
	const gchar *provider,
	const gchar *provider_ref
){
	return g_strconcat(provider, "\x1f", provider_ref, NULL);
}

/* the alias table into memory */
static gboolean
load_aliases(
	LaunchLibrary  *self,
	GError        **error
){
	g_autoptr(OrmResult) result = NULL;

	result = launch_store_query(self->store, error, "SELECT provider, provider_ref, item_id FROM item_aliases", NULL);
	if (result == NULL)
		return FALSE;
	g_hash_table_remove_all(self->aliases);
	while (orm_result_next(result))
	{
		OrmRow *row = orm_result_get_row(result);

		g_hash_table_replace(self->aliases, alias_key(orm_row_get_string(row, 0), orm_row_get_string(row, 1)),
		                     g_strdup(orm_row_get_string(row, 2)));
	}
	return TRUE;
}

/**
 * launch_library_get_default_path:
 *
 * Returns: (transfer full): `$XDG_DATA_HOME/librelaunch/library.db`
 */
gchar *
launch_library_get_default_path(
	void
){
	return g_build_filename(g_get_user_data_dir(), "librelaunch", "library.db", NULL);
}

static gint64 records_stamp(LaunchLibrary *self);

/**
 * launch_library_open:
 * @path: (nullable): the database file, ":memory:" for a throwaway one,
 *   %NULL for launch_library_get_default_path()
 * @error: return location for a #GError
 *
 * Opens (creating and migrating) the database and loads every item.
 *
 * Returns: (transfer full) (nullable): the library
 */
LaunchLibrary *
launch_library_open(
	const gchar  *path,
	GError      **error
){
	g_autoptr(LaunchLibrary) self = NULL;
	g_autofree gchar *default_path = NULL;

	if (path == NULL || *path == '\0')
	{
		default_path = launch_library_get_default_path();
		path = default_path;
	}
	self = g_object_new(LAUNCH_TYPE_LIBRARY, NULL);
	self->store = launch_store_open(path, error);
	if (self->store == NULL)
		return NULL;
	if (!load_all_items(self, error) || !load_aliases(self, error) || !launch_library_load_collections(self, error))
		return NULL;
	self->records_stamp = records_stamp(self);
	self->data_version = launch_store_data_version(self->store);
	return g_steal_pointer(&self);
}

/**
 * launch_library_set_default_wrappers:
 * @self: a #LaunchLibrary
 * @wrappers: (nullable) (array zero-terminated=1): wrappers for the
 *   default profile of items added from now on (`launch.default_wrappers`)
 */
void
launch_library_set_default_wrappers(
	LaunchLibrary        *self,
	const gchar * const  *wrappers
){
	g_return_if_fail(LAUNCH_IS_LIBRARY(self));
	g_strfreev(self->default_wrappers);
	self->default_wrappers = wrappers != NULL && wrappers[0] != NULL ? g_strdupv((gchar **)wrappers) : NULL;
}

/**
 * launch_library_get_path:
 * @self: a #LaunchLibrary
 *
 * Returns: (transfer none): the database path
 */
const gchar *
launch_library_get_path(
	LaunchLibrary *self
){
	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);
	return launch_store_get_path(self->store);
}

/**
 * launch_library_reload:
 * @self: a #LaunchLibrary
 * @error: return location for a #GError
 *
 * Re-reads items and collections from the database, keeping the objects
 * views hold (they are updated in place).
 *
 * Returns: %TRUE on success
 */
/* the newest artwork or metadata change in the database */
static gint64
records_stamp(
	LaunchLibrary *self
){
	g_autoptr(OrmResult) result = launch_store_query(self->store, NULL,
	                                                 "SELECT max(coalesce((SELECT max(updated_at) FROM artwork), 0),"
	                                                 " coalesce((SELECT max(updated_at) FROM metadata), 0))", NULL);

	return result != NULL && orm_result_next(result) ? orm_row_get_integer(orm_result_get_row(result), 0) : 0;
}

/*
 * artwork and metadata another process wrote since the last load: their
 * rows are not item rows, so the item reload cannot see them.  Announced
 * as ::records-changed ("artwork", "metadata"), once per item, so a view
 * redraws a cover a CLI scan or sync attached.  Rows of the same second
 * as the last stamp are announced again (harmless; seconds are coarse).
 */
static void
announce_outside_records(
	LaunchLibrary *self
){
	static const gchar * const kinds[] = { "artwork", "metadata" };
	gint64 since = self->records_stamp;
	guint k;

	self->records_stamp = records_stamp(self);
	if (self->records_stamp < since)
		return;
	for (k = 0; k < G_N_ELEMENTS(kinds); k++)
	{
		g_autofree gchar *sql = g_strdup_printf("SELECT DISTINCT item_id FROM %s WHERE updated_at >= ?", kinds[k]);
		g_autoptr(OrmResult) result = launch_store_query(self->store, NULL, sql, LS_INT(since), NULL);

		while (result != NULL && orm_result_next(result))
		{
			const gchar *item_id = orm_row_get_string(orm_result_get_row(result), 0);

			if (g_hash_table_contains(self->by_id, item_id))
				launch_library_emit_records(self, item_id, kinds[k]);
		}
	}
}

gboolean
launch_library_reload(
	LaunchLibrary  *self,
	GError        **error
){
	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);

	if (!load_all_items(self, error) || !load_aliases(self, error) || !launch_library_load_collections(self, error))
		return FALSE;
	announce_outside_records(self);
	self->data_version = launch_store_data_version(self->store);
	g_signal_emit(self, launch_library_signals[LAUNCH_LIBRARY_SIGNAL_COLLECTIONS_CHANGED], 0);
	return TRUE;
}

/**
 * launch_library_reload_if_changed:
 * @self: a #LaunchLibrary
 * @error: return location for a #GError
 *
 * Reloads only when another process (the CLI, a second instance) wrote
 * the database since the last load: cheap enough to call on a timer.
 *
 * Returns: %TRUE on success (whether or not anything changed)
 */
gboolean
launch_library_reload_if_changed(
	LaunchLibrary  *self,
	GError        **error
){
	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);

	if (launch_store_data_version(self->store) == self->data_version)
		return TRUE;
	return launch_library_reload(self, error);
}

/**
 * launch_library_is_stale:
 * @self: a #LaunchLibrary
 * @version: (out) (optional): the database's change counter now; it moves
 *   with every write another process commits
 *
 * Whether another process wrote the database since the last load, without
 * reloading.  A caller polling for outside writes can wait until
 * @version stops moving (a CLI sync writing thousands of rows) and reload
 * once, instead of after every write.
 *
 * Returns: %TRUE when launch_library_reload_if_changed() would reload
 */
gboolean
launch_library_is_stale(
	LaunchLibrary *self,
	gint64        *version
){
	gint64 now;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);
	now = launch_store_data_version(self->store);
	if (version != NULL)
		*version = now;
	return now != self->data_version;
}

/* -- items ----------------------------------------------------------------------- */

/**
 * launch_library_get_item_by_id:
 * @self: a #LaunchLibrary
 * @id: (nullable): an item id
 *
 * Returns: (transfer none) (nullable): the canonical item
 */
LaunchItem *
launch_library_get_item_by_id(
	LaunchLibrary *self,
	const gchar   *id
){
	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);
	if (id == NULL)
		return NULL;
	return g_hash_table_lookup(self->by_id, id);
}

/**
 * launch_library_find_item:
 * @self: a #LaunchLibrary
 * @provider: a provider id
 * @provider_ref: the provider's reference
 *
 * Returns: (transfer none) (nullable): the item a provider knows by
 *   @provider_ref
 */
LaunchItem *
launch_library_find_item(
	LaunchLibrary *self,
	const gchar   *provider,
	const gchar   *provider_ref
){
	g_autofree gchar *key = NULL;
	LaunchItem *item;
	const gchar *id;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);
	if (provider == NULL || provider_ref == NULL || *provider_ref == '\0')
		return NULL;
	key = alias_key(provider, provider_ref);
	item = g_hash_table_lookup(self->by_ref, key);
	if (item != NULL)
		return item;
	/* the same title from another provider, folded into an item */
	id = g_hash_table_lookup(self->aliases, key);
	return id != NULL ? launch_library_get_item_by_id(self, id) : NULL;
}
/**
 * launch_library_set_merge_duplicates:
 * @self: a #LaunchLibrary
 * @merge: fold the same title found by another provider into the item
 *   already there (`library.merge_duplicates`)
 */
void
launch_library_set_merge_duplicates(
	LaunchLibrary *self,
	gboolean       merge
){
	g_return_if_fail(LAUNCH_IS_LIBRARY(self));
	self->merge_duplicates = merge;
}

/**
 * launch_library_normalize_title:
 * @title: a title
 *
 * "Half-Life 2: Episode One™" and "half life 2 episode one" are the same
 * title: letters and digits only, case-folded.
 *
 * Returns: (transfer full): the comparable form
 */
gchar *
launch_library_normalize_title(
	const gchar *title
){
	g_autofree gchar *folded = g_utf8_casefold(title != NULL ? title : "", -1);
	GString *out = g_string_new(NULL);
	const gchar *p;

	for (p = folded; *p != '\0'; p = g_utf8_next_char(p))
	{
		gunichar c = g_utf8_get_char(p);

		if (g_unichar_isalnum(c))
			g_string_append_unichar(out, c);
	}
	return g_string_free(out, FALSE);
}

/* whether @item already holds an alias from @provider */
static gboolean
has_alias_from(
	LaunchLibrary *self,
	LaunchItem    *item,
	const gchar   *provider
){
	g_autofree gchar *prefix = g_strconcat(provider, "\x1f", NULL);
	GHashTableIter iter;
	gpointer key;
	gpointer value;

	g_hash_table_iter_init(&iter, self->aliases);
	while (g_hash_table_iter_next(&iter, &key, &value))
	{
		if (g_strcmp0(value, launch_item_get_id(item)) == 0 && g_str_has_prefix(key, prefix))
			return TRUE;
	}
	return FALSE;
}

/* an item of another provider with the same title and kind */
static LaunchItem *
duplicate_of(
	LaunchLibrary  *self,
	const gchar    *provider,
	const gchar    *title,
	LaunchItemKind  kind
){
	g_autofree gchar *wanted = launch_library_normalize_title(title);
	guint i;

	if (*wanted == '\0')
		return NULL;
	for (i = 0; i < self->items->len; i++)
	{
		LaunchItem *item = g_ptr_array_index(self->items, i);
		g_autofree gchar *have = NULL;

		if (launch_item_get_kind(item) != kind || g_strcmp0(launch_item_get_provider(item), provider) == 0)
			continue;
		have = launch_library_normalize_title(launch_item_get_title(item));
		if (g_strcmp0(have, wanted) == 0 && !has_alias_from(self, item, provider))
			return item;
	}
	return NULL;
}

/* folds @provider's @provider_ref into @item: an alias, and a profile that
 * launches through that provider */
static gboolean
fold_duplicate(
	LaunchLibrary  *self,
	LaunchItem     *item,
	const gchar    *provider,
	const gchar    *provider_ref,
	GError        **error
){
	g_autoptr(LaunchProfile) profile = NULL;
	g_autofree gchar *name = NULL;
	g_autofree gchar *quoted_provider = g_shell_quote(provider);
	g_autofree gchar *quoted_ref = g_shell_quote(provider_ref);
	g_autofree gchar *data = NULL;

	if (!launch_store_exec(self->store, error,
	                       "INSERT OR REPLACE INTO item_aliases (provider, provider_ref, item_id) VALUES (?, ?, ?)",
	                       LS_STR(provider), LS_STR(provider_ref), LS_STR(launch_item_get_id(item)), NULL))
		return FALSE;
	g_hash_table_replace(self->aliases, alias_key(provider, provider_ref), g_strdup(launch_item_get_id(item)));

	/* "Steam" for steam: the profile names where this copy comes from */
	name = g_strdup(provider);
	name[0] = g_ascii_toupper(name[0]);
	data = g_strdup_printf("provider=%s ref=%s", quoted_provider, quoted_ref);
	profile = launch_profile_new(name);
	launch_profile_set_provider_data(profile, data);
	return launch_library_save_profile(self, launch_item_get_id(item), profile, error);
}


/**
 * launch_library_lookup:
 * @self: a #LaunchLibrary
 * @id_or_title: an id, an id prefix of at least 8 characters, or a title
 *   (case-insensitive)
 * @error: return location for a #GError
 *
 * Resolves what a person types (`librelaunch launch 'Half-Life 2'`).  An
 * ambiguous title is %LAUNCH_ERROR_CONFLICT naming the candidates.
 *
 * Returns: (transfer none) (nullable): the item
 */
LaunchItem *
launch_library_lookup(
	LaunchLibrary  *self,
	const gchar    *id_or_title,
	GError        **error
){
	g_autoptr(GPtrArray) matches = NULL;
	LaunchItem *item;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);

	if (id_or_title == NULL || *id_or_title == '\0')
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "no item given");
		return NULL;
	}
	item = launch_library_get_item_by_id(self, id_or_title);
	if (item != NULL)
		return item;

	matches = g_ptr_array_new();
	for (i = 0; i < self->items->len; i++)
	{
		LaunchItem *candidate = g_ptr_array_index(self->items, i);

		if ((strlen(id_or_title) >= 8 && g_str_has_prefix(launch_item_get_id(candidate), id_or_title)) ||
		    g_utf8_collate(launch_item_get_title(candidate), id_or_title) == 0 ||
		    g_ascii_strcasecmp(launch_item_get_title(candidate), id_or_title) == 0)
			g_ptr_array_add(matches, candidate);
	}
	if (matches->len == 1)
		return g_ptr_array_index(matches, 0);
	if (matches->len == 0)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no item \"%s\"", id_or_title);
		return NULL;
	}
	{
		GString *names = g_string_new(NULL);

		for (i = 0; i < matches->len; i++)
		{
			LaunchItem *candidate = g_ptr_array_index(matches, i);

			g_string_append_printf(names, "%s%s (%s, %s)", i > 0 ? ", " : "", launch_item_get_title(candidate),
			                       launch_item_get_provider(candidate), launch_item_get_id(candidate));
		}
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFLICT, "\"%s\" is ambiguous: %s", id_or_title, names->str);
		g_string_free(names, TRUE);
	}
	return NULL;
}

/* rejects items no frontend could show */
static gboolean
validate_item(
	LaunchItem  *item,
	GError     **error
){
	if (*launch_item_get_title(item) == '\0')
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "an item needs a title");
		return FALSE;
	}
	if (*launch_item_get_provider(item) == '\0')
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "item \"%s\" has no provider",
		            launch_item_get_title(item));
		return FALSE;
	}
	return TRUE;
}

/**
 * launch_library_add_item:
 * @self: a #LaunchLibrary
 * @item: a new item (not yet added)
 * @profile: (nullable): its first profile; %NULL creates "Default"
 * @error: return location for a #GError
 *
 * Adds @item with its first (default) profile in one transaction.  @item
 * gets its id, timestamps and version and becomes the canonical object in
 * the model.  Two items may not share (provider, provider_ref):
 * %LAUNCH_ERROR_CONFLICT.
 *
 * Returns: %TRUE on success
 */
gboolean
launch_library_add_item(
	LaunchLibrary  *self,
	LaunchItem     *item,
	LaunchProfile  *profile,
	GError        **error
){
	g_autoptr(LaunchProfile) fallback = NULL;
	g_autofree gchar *id = NULL;
	g_auto(GStrv) fields = NULL;
	g_autofree gchar *fields_text = NULL;
	gint64 now;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);
	g_return_val_if_fail(LAUNCH_IS_ITEM(item), FALSE);
	g_return_val_if_fail(profile == NULL || LAUNCH_IS_PROFILE(profile), FALSE);

	if (launch_item_get_id(item) != NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "item \"%s\" is already in a library",
		            launch_item_get_title(item));
		return FALSE;
	}
	if (!validate_item(item, error))
		return FALSE;

	id = g_uuid_string_random();
	now = launch_library_now();
	fields = launch_item_take_edited(item);
	fields_text = g_strjoinv(",", fields);
	if (profile == NULL)
	{
		profile = fallback = launch_profile_new("Default");
		/* launch.default_wrappers: every new item starts with them */
		if (self->default_wrappers != NULL)
			launch_profile_set_wrappers(fallback, (const gchar * const *)self->default_wrappers);
	}

	if (!launch_store_begin(self->store, error))
		return FALSE;
	if (!launch_store_exec(self->store, error,
	                       "INSERT INTO items (id, title, sort_title, kind, provider, provider_ref, icon, description,"
	                       " favorite, hidden, rating, status, added_at, updated_at, user_fields, version)"
	                       " VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, 1)",
	                       LS_STR(id), LS_STR(launch_item_get_title(item)), LS_STR(launch_item_get_sort_title(item)),
	                       LS_STR(launch_enum_to_nick(LAUNCH_TYPE_ITEM_KIND, launch_item_get_kind(item))),
	                       LS_STR(launch_item_get_provider(item)), LS_STR(launch_item_get_provider_ref(item)),
	                       LS_STR(launch_item_get_icon(item)), LS_STR(launch_item_get_description(item)),
	                       LS_INT(launch_item_get_favorite(item)), LS_INT(launch_item_get_hidden(item)),
	                       LS_INT(launch_item_get_rating(item)),
	                       LS_STR(launch_enum_to_nick(LAUNCH_TYPE_ITEM_STATUS, launch_item_get_status(item))),
	                       LS_INT(now), LS_INT(now), LS_STR(fields_text), NULL) ||
	    !launch_library_insert_profile_row(self, id, profile, TRUE, 0, error) ||
	    !launch_library_refresh_fts(self, id, error) ||
	    !launch_store_commit(self->store, error))
	{
		launch_store_rollback(self->store);
		if (error != NULL && *error != NULL && (*error)->code == LAUNCH_ERROR_CONFLICT)
		{
			g_clear_error(error);
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFLICT, "%s already has an item for \"%s\"",
			            launch_item_get_provider(item), launch_item_get_provider_ref(item));
		}
		return FALSE;
	}

	/* the row is committed: make @item the canonical object */
	launch_item_load(item, id, launch_item_get_title(item), launch_item_get_sort_title(item),
	                 launch_item_get_kind(item), launch_item_get_provider(item), launch_item_get_provider_ref(item),
	                 launch_item_get_icon(item), launch_item_get_description(item), launch_item_get_favorite(item),
	                 launch_item_get_hidden(item), launch_item_get_rating(item), launch_item_get_status(item), now,
	                 now, 0, 0, 0, 1, (const gchar * const *)fields);
	model_insert(self, item);
	g_signal_emit(self, launch_library_signals[LAUNCH_LIBRARY_SIGNAL_ITEM_ADDED], 0, item);
	return TRUE;
}

/**
 * launch_library_save_item:
 * @self: a #LaunchLibrary
 * @item: the canonical item, or a copy of it (launch_item_copy())
 * @error: return location for a #GError
 *
 * Writes the item's editable fields.  The write only succeeds if the
 * stored version is still the one @item was read at; otherwise it fails
 * with %LAUNCH_ERROR_CONFLICT and the canonical item is reloaded with the
 * other writer's values (an edit is never silently overwritten).  Fields
 * edited through the setters become user fields, which rescans keep.
 *
 * Returns: %TRUE on success
 */
gboolean
launch_library_save_item(
	LaunchLibrary  *self,
	LaunchItem     *item,
	GError        **error
){
	g_auto(GStrv) fields = NULL;
	g_autofree gchar *fields_text = NULL;
	LaunchItem *canonical;
	gint64 now;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);
	g_return_val_if_fail(LAUNCH_IS_ITEM(item), FALSE);

	canonical = launch_library_get_item_by_id(self, launch_item_get_id(item));
	if (canonical == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "item \"%s\" is not in the library",
		            launch_item_get_title(item));
		return FALSE;
	}
	if (!validate_item(item, error))
		return FALSE;

	now = launch_library_now();
	fields = launch_item_take_edited(item);
	fields_text = g_strjoinv(",", fields);
	if (!launch_store_begin(self->store, error))
		return FALSE;
	if (!launch_store_exec(self->store, error,
	                       "UPDATE items SET title = ?, sort_title = ?, kind = ?, icon = ?, description = ?,"
	                       " favorite = ?, hidden = ?, rating = ?, status = ?, updated_at = ?, user_fields = ?,"
	                       " version = version + 1 WHERE id = ? AND version = ?",
	                       LS_STR(launch_item_get_title(item)), LS_STR(launch_item_get_sort_title(item)),
	                       LS_STR(launch_enum_to_nick(LAUNCH_TYPE_ITEM_KIND, launch_item_get_kind(item))),
	                       LS_STR(launch_item_get_icon(item)), LS_STR(launch_item_get_description(item)),
	                       LS_INT(launch_item_get_favorite(item)), LS_INT(launch_item_get_hidden(item)),
	                       LS_INT(launch_item_get_rating(item)),
	                       LS_STR(launch_enum_to_nick(LAUNCH_TYPE_ITEM_STATUS, launch_item_get_status(item))),
	                       LS_INT(now), LS_STR(fields_text), LS_STR(launch_item_get_id(item)),
	                       LS_INT(launch_item_get_version(item)), NULL))
	{
		launch_store_rollback(self->store);
		return FALSE;
	}
	if (launch_store_changes(self->store) == 0)
	{
		/* someone else saved first: show their version, report it */
		launch_store_rollback(self->store);
		reload_item(self, canonical, NULL);
		model_resort(self, canonical);
		g_signal_emit(self, launch_library_signals[LAUNCH_LIBRARY_SIGNAL_ITEM_CHANGED], 0, canonical);
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFLICT,
		            "\"%s\" was changed elsewhere since it was read; reloaded, edit again",
		            launch_item_get_title(canonical));
		return FALSE;
	}
	if (!launch_library_refresh_fts(self, launch_item_get_id(item), error) ||
	    !launch_store_commit(self->store, error))
	{
		launch_store_rollback(self->store);
		return FALSE;
	}

	/* the canonical object (and a copy being saved) take the stored row */
	reload_item(self, canonical, NULL);
	if (item != canonical)
		reload_item(self, item, NULL);
	model_resort(self, canonical);
	g_signal_emit(self, launch_library_signals[LAUNCH_LIBRARY_SIGNAL_ITEM_CHANGED], 0, canonical);
	return TRUE;
}

/**
 * launch_library_remove_item:
 * @self: a #LaunchLibrary
 * @id: an item id
 * @error: return location for a #GError
 *
 * Removes the item and everything attached to it (profiles, notes, links,
 * metadata, artwork records, sessions, memberships).
 *
 * Returns: %TRUE on success
 */
gboolean
launch_library_remove_item(
	LaunchLibrary  *self,
	const gchar    *id,
	GError        **error
){
	g_autoptr(LaunchItem) item = NULL;
	guint pos;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);

	if (!launch_library_require_item(self, id, error))
		return FALSE;
	item = g_object_ref(launch_library_get_item_by_id(self, id));
	if (!launch_store_begin(self->store, error))
		return FALSE;
	if (!launch_store_exec(self->store, error, "DELETE FROM items_fts WHERE item_id = ?", LS_STR(id), NULL) ||
	    !launch_store_exec(self->store, error, "DELETE FROM items WHERE id = ?", LS_STR(id), NULL) ||
	    !launch_store_commit(self->store, error))
	{
		launch_store_rollback(self->store);
		return FALSE;
	}

	pos = position_of(self, item);
	g_hash_table_remove(self->by_id, id);
	index_remove(self, item);
	g_ptr_array_remove_index(self->items, pos);
	g_list_model_items_changed(G_LIST_MODEL(self), pos, 1, 0);
	g_signal_emit(self, launch_library_signals[LAUNCH_LIBRARY_SIGNAL_ITEM_REMOVED], 0, item);
	return TRUE;
}

/*
 * fts_query:
 *
 * Turns typed text into an FTS5 query: every word must match as a
 * prefix ("half lif" finds "Half-Life").  Words are quoted, so FTS
 * operators in the text are searched for, never interpreted.
 */
static gchar *
fts_query(
	const gchar *text
){
	g_auto(GStrv) words = NULL;
	GString *query;
	guint i;

	words = g_strsplit_set(text, " \t\n-_:.,;/", -1);
	query = g_string_new(NULL);
	for (i = 0; words[i] != NULL; i++)
	{
		g_auto(GStrv) quote_parts = NULL;
		g_autofree gchar *escaped = NULL;

		if (*words[i] == '\0')
			continue;
		quote_parts = g_strsplit(words[i], "\"", -1);
		escaped = g_strjoinv("\"\"", quote_parts);
		g_string_append_printf(query, "%s\"%s\"*", query->len > 0 ? " " : "", escaped);
	}
	return g_string_free(query, FALSE);
}

/**
 * launch_library_search:
 * @self: a #LaunchLibrary
 * @text: (nullable): words to find in titles, descriptions, tags and
 *   notes; empty lists everything
 * @error: return location for a #GError
 *
 * Full-text search, best matches first.
 *
 * Returns: (transfer full): a #GListModel of the canonical #LaunchItem
 *   objects that match
 */
GListModel *
launch_library_search(
	LaunchLibrary  *self,
	const gchar    *text,
	GError        **error
){
	g_autoptr(OrmResult) result = NULL;
	g_autofree gchar *query = NULL;
	GListStore *store;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);

	store = g_list_store_new(LAUNCH_TYPE_ITEM);
	query = text != NULL ? fts_query(text) : g_strdup("");
	if (*query == '\0')
	{
		for (i = 0; i < self->items->len; i++)
			g_list_store_append(store, g_ptr_array_index(self->items, i));
		return G_LIST_MODEL(store);
	}

	result = launch_store_query(self->store, error,
	                            "SELECT item_id FROM items_fts WHERE items_fts MATCH ? ORDER BY bm25(items_fts, 0, 10, 2, 4, 1)",
	                            LS_STR(query), NULL);
	if (result == NULL)
	{
		g_object_unref(store);
		return NULL;
	}
	while (orm_result_next(result))
	{
		LaunchItem *item;

		item = launch_library_get_item_by_id(self, orm_row_get_string(orm_result_get_row(result), 0));
		if (item != NULL)
			g_list_store_append(store, item);
	}
	return G_LIST_MODEL(store);
}

/* -- tags ------------------------------------------------------------------------------ */

/* trims, drops empty and duplicate (case-insensitive) tags, sorts */
static GPtrArray *
normalize_tags(
	const gchar * const *tags
){
	GPtrArray *out;
	guint i;
	guint j;

	out = g_ptr_array_new_with_free_func(g_free);
	for (i = 0; tags != NULL && tags[i] != NULL; i++)
	{
		g_autofree gchar *tag = g_strstrip(g_strdup(tags[i]));
		gboolean dup;

		if (*tag == '\0' || strchr(tag, '\x1f') != NULL)
			continue;
		dup = FALSE;
		for (j = 0; j < out->len && !dup; j++)
			dup = g_ascii_strcasecmp(g_ptr_array_index(out, j), tag) == 0;
		if (!dup)
			g_ptr_array_add(out, g_steal_pointer(&tag));
	}
	g_ptr_array_sort(out, (GCompareFunc)g_ascii_strcasecmp);
	return out;
}

/**
 * launch_library_set_tags:
 * @self: a #LaunchLibrary
 * @item_id: an item id
 * @tags: (array zero-terminated=1) (nullable): the item's tags; empty
 *   strings and case-insensitive duplicates are dropped
 * @error: return location for a #GError
 *
 * Replaces an item's tags, creating tags that do not exist yet.  Tags no
 * item uses any more are deleted.
 *
 * Returns: %TRUE on success
 */
gboolean
launch_library_set_tags(
	LaunchLibrary        *self,
	const gchar          *item_id,
	const gchar * const  *tags,
	GError              **error
){
	g_autoptr(GPtrArray) clean = NULL;
	LaunchItem *item;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);

	if (!launch_library_require_item(self, item_id, error))
		return FALSE;
	item = launch_library_get_item_by_id(self, item_id);
	clean = normalize_tags(tags);

	if (!launch_store_begin(self->store, error))
		return FALSE;
	if (!launch_store_exec(self->store, error, "DELETE FROM item_tags WHERE item_id = ?", LS_STR(item_id), NULL))
		goto fail;
	for (i = 0; i < clean->len; i++)
	{
		const gchar *tag = g_ptr_array_index(clean, i);

		if (!launch_store_exec(self->store, error, "INSERT OR IGNORE INTO tags (name) VALUES (?)", LS_STR(tag),
		                       NULL) ||
		    !launch_store_exec(self->store, error,
		                       "INSERT INTO item_tags (item_id, tag_id) SELECT ?, id FROM tags WHERE name = ?",
		                       LS_STR(item_id), LS_STR(tag), NULL))
			goto fail;
	}
	if (!launch_store_exec(self->store, error,
	                       "DELETE FROM tags WHERE id NOT IN (SELECT DISTINCT tag_id FROM item_tags)", NULL) ||
	    !launch_library_refresh_fts(self, item_id, error) ||
	    !launch_store_commit(self->store, error))
		goto fail;

	reload_item(self, item, NULL);
	g_signal_emit(self, launch_library_signals[LAUNCH_LIBRARY_SIGNAL_ITEM_CHANGED], 0, item);
	return TRUE;

fail:
	launch_store_rollback(self->store);
	return FALSE;
}

/**
 * launch_library_add_tag:
 * @self: a #LaunchLibrary
 * @item_id: an item id
 * @tag: a tag
 * @error: return location for a #GError
 *
 * Returns: %TRUE on success (also when the item already had @tag)
 */
gboolean
launch_library_add_tag(
	LaunchLibrary  *self,
	const gchar    *item_id,
	const gchar    *tag,
	GError        **error
){
	g_autoptr(GPtrArray) tags = NULL;
	LaunchItem *item;
	const gchar * const *current;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);

	if (!launch_library_require_item(self, item_id, error))
		return FALSE;
	item = launch_library_get_item_by_id(self, item_id);
	current = launch_item_get_tags(item);
	tags = g_ptr_array_new();
	for (i = 0; current[i] != NULL; i++)
		g_ptr_array_add(tags, (gpointer)current[i]);
	g_ptr_array_add(tags, (gpointer)tag);
	g_ptr_array_add(tags, NULL);
	return launch_library_set_tags(self, item_id, (const gchar * const *)tags->pdata, error);
}

/**
 * launch_library_remove_tag:
 * @self: a #LaunchLibrary
 * @item_id: an item id
 * @tag: a tag (case-insensitive)
 * @error: return location for a #GError
 *
 * Returns: %TRUE on success (also when the item did not have @tag)
 */
gboolean
launch_library_remove_tag(
	LaunchLibrary  *self,
	const gchar    *item_id,
	const gchar    *tag,
	GError        **error
){
	g_autoptr(GPtrArray) tags = NULL;
	LaunchItem *item;
	const gchar * const *current;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);

	if (!launch_library_require_item(self, item_id, error))
		return FALSE;
	item = launch_library_get_item_by_id(self, item_id);
	current = launch_item_get_tags(item);
	tags = g_ptr_array_new();
	for (i = 0; current[i] != NULL; i++)
	{
		if (tag == NULL || g_ascii_strcasecmp(current[i], tag) != 0)
			g_ptr_array_add(tags, (gpointer)current[i]);
	}
	g_ptr_array_add(tags, NULL);
	return launch_library_set_tags(self, item_id, (const gchar * const *)tags->pdata, error);
}

/**
 * launch_library_list_tags:
 * @self: a #LaunchLibrary
 *
 * Returns: (transfer full) (array zero-terminated=1): every tag in use,
 *   sorted
 */
gchar **
launch_library_list_tags(
	LaunchLibrary *self
){
	g_autoptr(OrmResult) result = NULL;
	GPtrArray *out;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);

	out = g_ptr_array_new();
	result = launch_store_query(self->store, NULL, "SELECT name FROM tags ORDER BY name COLLATE NOCASE", NULL);
	while (result != NULL && orm_result_next(result))
		g_ptr_array_add(out, g_strdup(orm_row_get_string(orm_result_get_row(result), 0)));
	g_ptr_array_add(out, NULL);
	return (gchar **)g_ptr_array_free(out, FALSE);
}

/* -- the shared profile insert (used by add_item and save_profile) -------------- */

/*
 * launch_library_insert_profile_row:
 *
 * Writes a new profile row for @item_id; the profile gets its id here.
 * Shared with launch-library-records.c.
 */
gboolean
launch_library_insert_profile_row(
	LaunchLibrary  *self,
	const gchar    *item_id,
	LaunchProfile  *profile,
	gboolean        is_default,
	gint            position,
	GError        **error
){
	g_autofree gchar *id = NULL;
	g_autofree gchar *args = NULL;
	g_autofree gchar *env = NULL;
	g_autofree gchar *wrappers = NULL;

	id = g_uuid_string_random();
	args = launch_library_strv_to_json(launch_profile_get_args(profile));
	env = launch_library_strv_to_json(launch_profile_get_env(profile));
	wrappers = launch_library_strv_to_json(launch_profile_get_wrappers(profile));
	if (!launch_store_exec(self->store, error,
	                       "INSERT INTO profiles (id, item_id, name, position, is_default, command, args, working_dir,"
	                       " env, wrappers, runner, sandbox, gpu, pre_launch, post_exit, via_item, provider_data,"
	                       " version) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, 1)",
	                       LS_STR(id), LS_STR(item_id), LS_STR(launch_profile_get_name(profile)), LS_INT(position),
	                       LS_INT(is_default), LS_STR(launch_profile_get_command(profile)), LS_STR(args),
	                       LS_STR(launch_profile_get_working_dir(profile)), LS_STR(env), LS_STR(wrappers),
	                       LS_STR(launch_profile_get_runner(profile)), LS_STR(launch_profile_get_sandbox(profile)),
	                       LS_STR(launch_profile_get_gpu(profile)), LS_STR(launch_profile_get_pre_launch(profile)),
	                       LS_STR(launch_profile_get_post_exit(profile)), LS_STR(launch_profile_get_via_item(profile)),
	                       LS_STR(launch_profile_get_provider_data(profile)), NULL))
		return FALSE;
	launch_profile_load_identity(profile, id, item_id, 1, is_default, position);
	return TRUE;
}

/* -- scans ----------------------------------------------------------------------- */

/*
 * update_scanned:
 *
 * Writes the provider-owned columns of a rescanned item.  No version
 * check and no user fields: a rescan only touches what the provider owns,
 * and launch_item_apply_scanned() already left the user's edits alone.
 */
static gboolean
update_scanned(
	LaunchLibrary  *self,
	LaunchItem     *item,
	GError        **error
){
	if (!launch_store_begin(self->store, error))
		return FALSE;
	if (!launch_store_exec(self->store, error,
	                       "UPDATE items SET title = ?, sort_title = ?, kind = ?, icon = ?, description = ?,"
	                       " updated_at = ?, version = version + 1 WHERE id = ?",
	                       LS_STR(launch_item_get_title(item)), LS_STR(launch_item_get_sort_title(item)),
	                       LS_STR(launch_enum_to_nick(LAUNCH_TYPE_ITEM_KIND, launch_item_get_kind(item))),
	                       LS_STR(launch_item_get_icon(item)), LS_STR(launch_item_get_description(item)),
	                       LS_INT(launch_library_now()), LS_STR(launch_item_get_id(item)), NULL) ||
	    !launch_library_refresh_fts(self, launch_item_get_id(item), error) ||
	    !launch_store_commit(self->store, error))
	{
		launch_store_rollback(self->store);
		return FALSE;
	}
	return TRUE;
}

/**
 * launch_library_merge_scan:
 * @self: a #LaunchLibrary
 * @provider: the provider id the results came from
 * @results: (element-type LaunchScanResult): what the scan found
 * @added: (out) (optional): how many items were new
 * @updated: (out) (optional): how many existing items changed
 * @error: return location for a #GError
 *
 * Merges a scan into the library by (provider, reference): new results
 * become items with a default profile; known ones get the provider's
 * current title, kind, icon and description, except fields a person
 * edited.  Artwork the provider has locally (cover, hero) is recorded
 * with the provider as source, so your own artwork wins.  Items the scan
 * no longer finds are kept: uninstalling something never deletes your
 * notes about it.  A result that cannot be stored is skipped with a
 * warning; the rest still merge.
 *
 * Returns: %TRUE on success
 */
gboolean
launch_library_merge_scan(
	LaunchLibrary  *self,
	const gchar    *provider,
	GPtrArray      *results,
	guint          *added,
	guint          *updated,
	GError        **error
){
	guint n_added;
	guint n_updated;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);
	g_return_val_if_fail(provider != NULL, FALSE);
	g_return_val_if_fail(results != NULL, FALSE);

	n_added = 0;
	n_updated = 0;
	for (i = 0; i < results->len; i++)
	{
		LaunchScanResult *result = g_ptr_array_index(results, i);
		g_autoptr(GError) local = NULL;
		LaunchItem *item;

		if (result->provider_ref == NULL || *result->provider_ref == '\0' || result->title == NULL ||
		    *result->title == '\0')
			continue;
		item = launch_library_find_item(self, provider, result->provider_ref);
		if (item != NULL && g_strcmp0(launch_item_get_provider(item), provider) != 0)
		{
			/* folded into another provider's item: that one's fields win;
			 * only artwork it lacks is taken */
			g_autoptr(LaunchArtwork) cover = launch_library_get_artwork(self, launch_item_get_id(item),
			                                                            LAUNCH_ARTWORK_COVER);
			g_autoptr(LaunchArtwork) hero = launch_library_get_artwork(self, launch_item_get_id(item),
			                                                           LAUNCH_ARTWORK_HERO);

			if (result->cover != NULL && cover == NULL)
				launch_library_set_artwork(self, launch_item_get_id(item), LAUNCH_ARTWORK_COVER, result->cover, NULL,
				                           provider, NULL);
			if (result->hero != NULL && hero == NULL)
				launch_library_set_artwork(self, launch_item_get_id(item), LAUNCH_ARTWORK_HERO, result->hero, NULL,
				                           provider, NULL);
			continue;
		}
		/* media-server items are never folded: the same film on two servers
		 * is two items, each pruned with its own server */
		if (item == NULL && self->merge_duplicates && result->kind != LAUNCH_ITEM_KIND_MOVIE &&
		    result->kind != LAUNCH_ITEM_KIND_SHOW && result->kind != LAUNCH_ITEM_KIND_ALBUM &&
		    (item = duplicate_of(self, provider, result->title, result->kind)) != NULL)
		{
			if (!fold_duplicate(self, item, provider, result->provider_ref, &local))
				g_warning("scan %s: cannot merge %s into \"%s\": %s", provider, result->provider_ref,
				          launch_item_get_title(item), local->message);
			else
				n_updated++;
			continue;
		}
		if (item != NULL)
		{
			if (launch_item_apply_scanned(item, result->title, result->kind, result->icon, result->description))
			{
				if (update_scanned(self, item, &local))
				{
					reload_item(self, item, NULL);
					model_resort(self, item);
					g_signal_emit(self, launch_library_signals[LAUNCH_LIBRARY_SIGNAL_ITEM_CHANGED], 0, item);
					n_updated++;
				}
				else
					g_warning("scan %s: cannot update %s: %s", provider, result->provider_ref, local->message);
			}
		}
		else
		{
			g_autoptr(LaunchItem) fresh = NULL;

			fresh = launch_item_new(result->title, result->kind, provider, result->provider_ref);
			launch_item_apply_scanned(fresh, NULL, result->kind, result->icon, result->description);
			if (!launch_library_add_item(self, fresh, NULL, &local))
			{
				g_warning("scan %s: cannot add %s: %s", provider, result->provider_ref, local->message);
				continue;
			}
			item = fresh;
			n_added++;
		}

		/* artwork the provider already has on disk */
		if (result->cover != NULL)
			launch_library_set_artwork(self, launch_item_get_id(item), LAUNCH_ARTWORK_COVER, result->cover, NULL,
			                           provider, NULL);
		if (result->hero != NULL)
			launch_library_set_artwork(self, launch_item_get_id(item), LAUNCH_ARTWORK_HERO, result->hero, NULL,
			                           provider, NULL);
		if (result->logo != NULL)
			launch_library_set_artwork(self, launch_item_get_id(item), LAUNCH_ARTWORK_LOGO, result->logo, NULL,
			                           provider, NULL);

		/* fields the provider knows: stored as its metadata (a value the
		 * user set is kept by launch_library_set_metadata()) */
		if (result->fields != NULL)
		{
			GHashTableIter iter;
			gpointer key;
			gpointer value;

			g_hash_table_iter_init(&iter, result->fields);
			while (g_hash_table_iter_next(&iter, &key, &value))
			{
				g_autoptr(GError) field_error = NULL;
				g_autofree gchar *current = launch_library_get_metadata(self, launch_item_get_id(item), key);

				/* unchanged values are not rewritten (no records-changed storm) */
				if (g_strcmp0(current, value) == 0)
					continue;
				if (!launch_library_set_metadata(self, launch_item_get_id(item), key, value, provider, &field_error))
					g_warning("scan %s: cannot store %s of %s: %s", provider, (const gchar *)key, result->provider_ref,
					          field_error->message);
			}
		}
	}

	if (!launch_store_exec(self->store, error,
	                       "INSERT INTO scan_state (provider, last_scan) VALUES (?, ?)"
	                       " ON CONFLICT(provider) DO UPDATE SET last_scan = excluded.last_scan",
	                       LS_STR(provider), LS_INT(launch_library_now()), NULL))
		return FALSE;
	if (added != NULL)
		*added = n_added;
	if (updated != NULL)
		*updated = n_updated;
	return TRUE;
}

/* -- sessions -------------------------------------------------------------------- */

/**
 * launch_library_begin_session:
 * @self: a #LaunchLibrary
 * @item_id: the item launched
 * @profile_id: (nullable): the profile used
 * @scope: (nullable): the systemd scope unit
 * @pid: the process id (0 if unknown)
 * @log_path: (nullable): where output goes
 * @error: return location for a #GError
 *
 * Records the start of a session and updates the item's last-played time
 * and launch count.  Bookkeeping does not bump the item's version: it
 * never conflicts with an edit in progress.
 *
 * Returns: the session id, or 0 on error
 */
gint64
launch_library_begin_session(
	LaunchLibrary  *self,
	const gchar    *item_id,
	const gchar    *profile_id,
	const gchar    *scope,
	gint            pid,
	const gchar    *log_path,
	GError        **error
){
	LaunchItem *item;
	gint64 now;
	gint64 id;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), 0);

	if (!launch_library_require_item(self, item_id, error))
		return 0;
	item = launch_library_get_item_by_id(self, item_id);
	now = launch_library_now();
	if (!launch_store_begin(self->store, error))
		return 0;
	if (!launch_store_exec(self->store, error,
	                       "INSERT INTO sessions (item_id, profile_id, started_at, scope, pid, log_path, host)"
	                       " VALUES (?, ?, ?, ?, ?, ?, ?)",
	                       LS_STR(item_id), LS_STR(profile_id), LS_INT(now), LS_STR(scope), LS_INT(pid),
	                       LS_STR(log_path), LS_STR(g_get_host_name()), NULL))
		goto fail;
	id = launch_store_last_insert_rowid(self->store);
	if (!launch_store_exec(self->store, error,
	                       "UPDATE items SET last_played = ?, launch_count = launch_count + 1 WHERE id = ?",
	                       LS_INT(now), LS_STR(item_id), NULL) ||
	    !launch_store_commit(self->store, error))
		goto fail;
	reload_item(self, item, NULL);
	g_signal_emit(self, launch_library_signals[LAUNCH_LIBRARY_SIGNAL_ITEM_CHANGED], 0, item);
	return id;

fail:
	launch_store_rollback(self->store);
	return 0;
}

/**
 * launch_library_end_session:
 * @self: a #LaunchLibrary
 * @session_id: a session from launch_library_begin_session()
 * @exit_status: the exit status (-1 when unknown)
 * @error: return location for a #GError
 *
 * Records the end of a session and adds its duration to the item's
 * playtime.  Ending a session twice changes nothing the second time.
 *
 * Returns: %TRUE on success
 */
gboolean
launch_library_end_session(
	LaunchLibrary  *self,
	gint64          session_id,
	gint            exit_status,
	GError        **error
){
	g_autoptr(OrmResult) result = NULL;
	g_autofree gchar *item_id = NULL;
	LaunchItem *item;
	gint64 started;
	gint64 now;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);

	result = launch_store_query(self->store, error, "SELECT item_id, started_at, ended_at FROM sessions WHERE id = ?",
	                            LS_INT(session_id), NULL);
	if (result == NULL)
		return FALSE;
	if (!orm_result_next(result))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no session %" G_GINT64_FORMAT, session_id);
		return FALSE;
	}
	if (orm_row_get_integer(orm_result_get_row(result), 2) != 0)
		return TRUE; /* already ended */
	item_id = g_strdup(orm_row_get_string(orm_result_get_row(result), 0));
	started = orm_row_get_integer(orm_result_get_row(result), 1);
	g_clear_object(&result);
	now = MAX(launch_library_now(), started);

	if (!launch_store_begin(self->store, error))
		return FALSE;
	if (!launch_store_exec(self->store, error, "UPDATE sessions SET ended_at = ?, exit_status = ? WHERE id = ?",
	                       LS_INT(now), LS_INT(exit_status), LS_INT(session_id), NULL) ||
	    !launch_store_exec(self->store, error, "UPDATE items SET playtime = playtime + ? WHERE id = ?",
	                       LS_INT(now - started), LS_STR(item_id), NULL) ||
	    !launch_store_commit(self->store, error))
	{
		launch_store_rollback(self->store);
		return FALSE;
	}
	item = launch_library_get_item_by_id(self, item_id);
	if (item != NULL)
	{
		reload_item(self, item, NULL);
		g_signal_emit(self, launch_library_signals[LAUNCH_LIBRARY_SIGNAL_ITEM_CHANGED], 0, item);
	}
	return TRUE;
}

/**
 * launch_library_list_sessions:
 * @self: a #LaunchLibrary
 * @item_id: (nullable): one item's sessions, or %NULL for all
 * @limit: the most to return (0 for no limit)
 *
 * Returns: (transfer container) (element-type LaunchSessionRecord): the
 *   sessions, newest first; unreffing the array frees them
 */
GPtrArray *
launch_library_list_sessions(
	LaunchLibrary *self,
	const gchar   *item_id,
	guint          limit
){
	g_autoptr(OrmResult) result = NULL;
	GPtrArray *out;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);

	out = g_ptr_array_new_with_free_func((GDestroyNotify)launch_session_record_free);
	result = launch_store_query(self->store, NULL,
	                            "SELECT id, item_id, profile_id, started_at, ended_at, exit_status, scope, log_path"
	                            " FROM sessions WHERE (? = '' OR item_id = ?) ORDER BY started_at DESC, id DESC"
	                            " LIMIT ?",
	                            LS_STR(item_id), LS_STR(item_id), LS_INT(limit > 0 ? (gint64)limit : -1), NULL);
	while (result != NULL && orm_result_next(result))
	{
		OrmRow *row = orm_result_get_row(result);
		LaunchSessionRecord *record = g_new0(LaunchSessionRecord, 1);

		record->id = orm_row_get_integer(row, 0);
		record->item_id = g_strdup(orm_row_get_string(row, 1));
		record->profile_id = g_strdup(orm_row_get_string(row, 2));
		record->started = orm_row_get_integer(row, 3);
		record->ended = orm_row_get_integer(row, 4);
		record->exit_status = (gint)orm_row_get_integer(row, 5);
		record->scope = g_strdup(orm_row_get_string(row, 6));
		record->log_path = g_strdup(orm_row_get_string(row, 7));
		g_ptr_array_add(out, record);
	}
	return out;
}
