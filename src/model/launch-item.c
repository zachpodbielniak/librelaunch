/* launch-item.c - one entry of the library
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include <string.h>
#include "librelaunch.h"
#include "model/launch-model-private.h"

/**
 * LaunchItem:
 *
 * One thing you can launch: an app, a game, a ROM, a tool or a link.
 * Items are owned by #LaunchLibrary: the objects in its model are the
 * canonical ones, shared by every view.  Change one with its setters and
 * persist the change with launch_library_save_item(), which checks the
 * item's version so an edit made meanwhile by another process is reported
 * as a conflict instead of overwritten.
 *
 * Fields a person edits through the setters (title, sort title, kind,
 * icon, description) are remembered as *user fields*: a later rescan by
 * the item's provider never overwrites them.
 */
struct _LaunchItem
{
	GObject           parent_instance;

	gchar            *id;
	gchar            *title;
	gchar            *sort_title;
	LaunchItemKind    kind;
	gchar            *provider;
	gchar            *provider_ref;
	gchar            *icon;
	gchar            *description;
	gboolean          favorite;
	gboolean          hidden;
	guint             rating;
	LaunchItemStatus  status;
	gint64            added;
	gint64            updated;
	gint64            last_played;
	gint64            playtime;
	guint             launch_count;
	gint64            version;
	gchar           **tags;
	gchar           **user_fields;
	GPtrArray        *edited;  /* user fields changed since the last save */
};

G_DEFINE_FINAL_TYPE(LaunchItem, launch_item, G_TYPE_OBJECT)

enum
{
	PROP_0,
	PROP_ID,
	PROP_TITLE,
	PROP_SORT_TITLE,
	PROP_KIND,
	PROP_PROVIDER,
	PROP_PROVIDER_REF,
	PROP_ICON,
	PROP_DESCRIPTION,
	PROP_FAVORITE,
	PROP_HIDDEN,
	PROP_RATING,
	PROP_STATUS,
	PROP_ADDED,
	PROP_UPDATED,
	PROP_LAST_PLAYED,
	PROP_PLAYTIME,
	PROP_LAUNCH_COUNT,
	PROP_VERSION,
	PROP_TAGS,
	N_PROPS
};

static GParamSpec *props[N_PROPS];

static void
launch_item_finalize(
	GObject *object
){
	LaunchItem *self;

	self = LAUNCH_ITEM(object);
	g_free(self->id);
	g_free(self->title);
	g_free(self->sort_title);
	g_free(self->provider);
	g_free(self->provider_ref);
	g_free(self->icon);
	g_free(self->description);
	g_strfreev(self->tags);
	g_strfreev(self->user_fields);
	g_ptr_array_unref(self->edited);
	G_OBJECT_CLASS(launch_item_parent_class)->finalize(object);
}

static void
launch_item_get_property(
	GObject    *object,
	guint       prop_id,
	GValue     *value,
	GParamSpec *pspec
){
	LaunchItem *self;

	self = LAUNCH_ITEM(object);
	switch (prop_id)
	{
	case PROP_ID:           g_value_set_string(value, self->id); break;
	case PROP_TITLE:        g_value_set_string(value, self->title); break;
	case PROP_SORT_TITLE:   g_value_set_string(value, self->sort_title); break;
	case PROP_KIND:         g_value_set_enum(value, self->kind); break;
	case PROP_PROVIDER:     g_value_set_string(value, self->provider); break;
	case PROP_PROVIDER_REF: g_value_set_string(value, self->provider_ref); break;
	case PROP_ICON:         g_value_set_string(value, self->icon); break;
	case PROP_DESCRIPTION:  g_value_set_string(value, self->description); break;
	case PROP_FAVORITE:     g_value_set_boolean(value, self->favorite); break;
	case PROP_HIDDEN:       g_value_set_boolean(value, self->hidden); break;
	case PROP_RATING:       g_value_set_uint(value, self->rating); break;
	case PROP_STATUS:       g_value_set_enum(value, self->status); break;
	case PROP_ADDED:        g_value_set_int64(value, self->added); break;
	case PROP_UPDATED:      g_value_set_int64(value, self->updated); break;
	case PROP_LAST_PLAYED:  g_value_set_int64(value, self->last_played); break;
	case PROP_PLAYTIME:     g_value_set_int64(value, self->playtime); break;
	case PROP_LAUNCH_COUNT: g_value_set_uint(value, self->launch_count); break;
	case PROP_VERSION:      g_value_set_int64(value, self->version); break;
	case PROP_TAGS:         g_value_set_boxed(value, self->tags); break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
	}
}

static void
launch_item_set_property(
	GObject      *object,
	guint         prop_id,
	const GValue *value,
	GParamSpec   *pspec
){
	LaunchItem *self;

	self = LAUNCH_ITEM(object);
	switch (prop_id)
	{
	case PROP_TITLE:       launch_item_set_title(self, g_value_get_string(value)); break;
	case PROP_SORT_TITLE:  launch_item_set_sort_title(self, g_value_get_string(value)); break;
	case PROP_KIND:        launch_item_set_kind(self, g_value_get_enum(value)); break;
	case PROP_ICON:        launch_item_set_icon(self, g_value_get_string(value)); break;
	case PROP_DESCRIPTION: launch_item_set_description(self, g_value_get_string(value)); break;
	case PROP_FAVORITE:    launch_item_set_favorite(self, g_value_get_boolean(value)); break;
	case PROP_HIDDEN:      launch_item_set_hidden(self, g_value_get_boolean(value)); break;
	case PROP_RATING:      launch_item_set_rating(self, g_value_get_uint(value)); break;
	case PROP_STATUS:      launch_item_set_status(self, g_value_get_enum(value)); break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
	}
}

static void
launch_item_class_init(
	LaunchItemClass *klass
){
	GObjectClass *object_class;
	const GParamFlags ro = G_PARAM_READABLE | G_PARAM_STATIC_STRINGS;
	const GParamFlags rw = G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS;

	object_class = G_OBJECT_CLASS(klass);
	object_class->finalize = launch_item_finalize;
	object_class->get_property = launch_item_get_property;
	object_class->set_property = launch_item_set_property;

	/**
	 * LaunchItem:id:
	 *
	 * The stable identifier (a UUID), assigned when the item is added.
	 */
	props[PROP_ID] = g_param_spec_string("id", NULL, NULL, NULL, ro);
	/**
	 * LaunchItem:title:
	 *
	 * The display name.
	 */
	props[PROP_TITLE] = g_param_spec_string("title", NULL, NULL, "", rw);
	/**
	 * LaunchItem:sort-title:
	 *
	 * The name used for ordering ("Witcher 3" for "The Witcher 3").
	 */
	props[PROP_SORT_TITLE] = g_param_spec_string("sort-title", NULL, NULL, "", rw);
	/**
	 * LaunchItem:kind:
	 *
	 * What the item is.
	 */
	props[PROP_KIND] = g_param_spec_enum("kind", NULL, NULL, LAUNCH_TYPE_ITEM_KIND, LAUNCH_ITEM_KIND_APP, rw);
	/**
	 * LaunchItem:provider:
	 *
	 * The id of the provider that launches it ("steam", "flatpak", ...).
	 */
	props[PROP_PROVIDER] = g_param_spec_string("provider", NULL, NULL, NULL, ro);
	/**
	 * LaunchItem:provider-ref:
	 *
	 * The provider's own reference (an app id, a path, a desktop id).
	 */
	props[PROP_PROVIDER_REF] = g_param_spec_string("provider-ref", NULL, NULL, NULL, ro);
	/**
	 * LaunchItem:icon:
	 *
	 * An icon name or an image path; empty to use the detected icon.
	 */
	props[PROP_ICON] = g_param_spec_string("icon", NULL, NULL, "", rw);
	/**
	 * LaunchItem:description:
	 *
	 * A short description.
	 */
	props[PROP_DESCRIPTION] = g_param_spec_string("description", NULL, NULL, "", rw);
	/**
	 * LaunchItem:favorite:
	 *
	 * Marked as a favourite.
	 */
	props[PROP_FAVORITE] = g_param_spec_boolean("favorite", NULL, NULL, FALSE, rw);
	/**
	 * LaunchItem:hidden:
	 *
	 * Hidden from the library unless `ui.show_hidden` is set.
	 */
	props[PROP_HIDDEN] = g_param_spec_boolean("hidden", NULL, NULL, FALSE, rw);
	/**
	 * LaunchItem:rating:
	 *
	 * 0 (unrated) to #LAUNCH_ITEM_RATING_MAX.
	 */
	props[PROP_RATING] = g_param_spec_uint("rating", NULL, NULL, 0, LAUNCH_ITEM_RATING_MAX, 0, rw);
	/**
	 * LaunchItem:status:
	 *
	 * Backlog, playing, completed...
	 */
	props[PROP_STATUS] = g_param_spec_enum("status", NULL, NULL, LAUNCH_TYPE_ITEM_STATUS, LAUNCH_ITEM_STATUS_NONE, rw);
	/**
	 * LaunchItem:added:
	 *
	 * When the item was added, in Unix seconds.
	 */
	props[PROP_ADDED] = g_param_spec_int64("added", NULL, NULL, 0, G_MAXINT64, 0, ro);
	/**
	 * LaunchItem:updated:
	 *
	 * When the item was last saved, in Unix seconds.
	 */
	props[PROP_UPDATED] = g_param_spec_int64("updated", NULL, NULL, 0, G_MAXINT64, 0, ro);
	/**
	 * LaunchItem:last-played:
	 *
	 * When a session last started, in Unix seconds (0 for never).
	 */
	props[PROP_LAST_PLAYED] = g_param_spec_int64("last-played", NULL, NULL, 0, G_MAXINT64, 0, ro);
	/**
	 * LaunchItem:playtime:
	 *
	 * Total time in finished sessions, in seconds.
	 */
	props[PROP_PLAYTIME] = g_param_spec_int64("playtime", NULL, NULL, 0, G_MAXINT64, 0, ro);
	/**
	 * LaunchItem:launch-count:
	 *
	 * How many sessions were started.
	 */
	props[PROP_LAUNCH_COUNT] = g_param_spec_uint("launch-count", NULL, NULL, 0, G_MAXUINT, 0, ro);
	/**
	 * LaunchItem:version:
	 *
	 * The stored version, increased by every save (optimistic locking).
	 */
	props[PROP_VERSION] = g_param_spec_int64("version", NULL, NULL, 0, G_MAXINT64, 0, ro);
	/**
	 * LaunchItem:tags:
	 *
	 * The item's tags, sorted (set with launch_library_set_tags()).
	 */
	props[PROP_TAGS] = g_param_spec_boxed("tags", NULL, NULL, G_TYPE_STRV, ro);
	g_object_class_install_properties(object_class, N_PROPS, props);
}

static void
launch_item_init(
	LaunchItem *self
){
	self->title = g_strdup("");
	self->sort_title = g_strdup("");
	self->icon = g_strdup("");
	self->description = g_strdup("");
	self->provider = g_strdup("");
	self->provider_ref = g_strdup("");
	self->tags = g_new0(gchar *, 1);
	self->user_fields = g_new0(gchar *, 1);
	self->edited = g_ptr_array_new_with_free_func(g_free);
}

/* -- helpers --------------------------------------------------------------- */

/* replaces *@field with a copy of @value; TRUE when it changed */
static gboolean
replace_string(
	gchar       **field,
	const gchar  *value
){
	if (value == NULL)
		value = "";
	if (g_strcmp0(*field, value) == 0)
		return FALSE;
	g_free(*field);
	*field = g_strdup(value);
	return TRUE;
}

/* remembers that a person edited @field (a user field) */
static void
mark_edited(
	LaunchItem  *self,
	const gchar *field
){
	guint i;

	for (i = 0; i < self->edited->len; i++)
	{
		if (g_strcmp0(g_ptr_array_index(self->edited, i), field) == 0)
			return;
	}
	g_ptr_array_add(self->edited, g_strdup(field));
}

/**
 * launch_item_make_sort_title:
 * @title: a title
 *
 * Derives a sort title: leading English articles ("The", "A", "An") are
 * moved out of the way and the result is case-folded, so "The Witcher 3"
 * sorts as "witcher 3".
 *
 * Returns: (transfer full): the sort title
 */
gchar *
launch_item_make_sort_title(
	const gchar *title
){
	static const gchar *articles[] = { "the ", "a ", "an " };
	g_autofree gchar *folded = NULL;
	guint i;

	if (title == NULL)
		return g_strdup("");
	folded = g_utf8_casefold(title, -1);
	g_strstrip(folded);
	for (i = 0; i < G_N_ELEMENTS(articles); i++)
	{
		if (g_str_has_prefix(folded, articles[i]) && strlen(folded) > strlen(articles[i]))
			return g_strdup(folded + strlen(articles[i]));
	}
	return g_steal_pointer(&folded);
}

/* -- public ---------------------------------------------------------------- */

/**
 * launch_item_new:
 * @title: the display name
 * @kind: what the item is
 * @provider: the provider id ("path", "steam", ...)
 * @provider_ref: (nullable): the provider's reference
 *
 * A new, unsaved item.  It gets its id and timestamps when added with
 * launch_library_add_item().
 *
 * Returns: (transfer full): the item
 */
LaunchItem *
launch_item_new(
	const gchar    *title,
	LaunchItemKind  kind,
	const gchar    *provider,
	const gchar    *provider_ref
){
	LaunchItem *self;

	g_return_val_if_fail(title != NULL, NULL);
	g_return_val_if_fail(provider != NULL, NULL);

	self = g_object_new(LAUNCH_TYPE_ITEM, NULL);
	replace_string(&self->title, title);
	g_free(self->sort_title);
	self->sort_title = launch_item_make_sort_title(title);
	self->kind = kind;
	replace_string(&self->provider, provider);
	replace_string(&self->provider_ref, provider_ref);
	return self;
}

/**
 * launch_item_copy:
 * @self: a #LaunchItem
 *
 * A detached copy with the same id and version, for editing without
 * touching the shared object until the edit is saved.
 *
 * Returns: (transfer full): the copy
 */
LaunchItem *
launch_item_copy(
	LaunchItem *self
){
	LaunchItem *copy;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_ITEM(self), NULL);

	copy = g_object_new(LAUNCH_TYPE_ITEM, NULL);
	launch_item_load(copy, self->id, self->title, self->sort_title, self->kind, self->provider, self->provider_ref,
	                 self->icon, self->description, self->favorite, self->hidden, self->rating, self->status,
	                 self->added, self->updated, self->last_played, self->playtime, self->launch_count,
	                 self->version, (const gchar * const *)self->user_fields);
	launch_item_load_tags(copy, (const gchar * const *)self->tags);
	for (i = 0; i < self->edited->len; i++)
		mark_edited(copy, g_ptr_array_index(self->edited, i));
	return copy;
}

/**
 * launch_item_get_id:
 * @self: a #LaunchItem
 *
 * Returns: (transfer none) (nullable): the id, %NULL before it is added
 */
const gchar *
launch_item_get_id(
	LaunchItem *self
){
	g_return_val_if_fail(LAUNCH_IS_ITEM(self), NULL);
	return self->id;
}

/**
 * launch_item_get_title:
 * @self: a #LaunchItem
 *
 * Returns: (transfer none): the display name
 */
const gchar *
launch_item_get_title(
	LaunchItem *self
){
	g_return_val_if_fail(LAUNCH_IS_ITEM(self), NULL);
	return self->title;
}

/**
 * launch_item_set_title:
 * @self: a #LaunchItem
 * @title: the new display name
 *
 * Renames the item.  Unless the sort title was edited separately, it
 * follows the title.
 */
void
launch_item_set_title(
	LaunchItem  *self,
	const gchar *title
){
	g_return_if_fail(LAUNCH_IS_ITEM(self));

	if (!replace_string(&self->title, title))
		return;
	mark_edited(self, "title");
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_TITLE]);
	if (!launch_item_is_user_field(self, "sort_title"))
	{
		g_autofree gchar *sort = launch_item_make_sort_title(title);

		if (replace_string(&self->sort_title, sort))
			g_object_notify_by_pspec(G_OBJECT(self), props[PROP_SORT_TITLE]);
	}
}

/**
 * launch_item_get_sort_title:
 * @self: a #LaunchItem
 *
 * Returns: (transfer none): the name used for ordering
 */
const gchar *
launch_item_get_sort_title(
	LaunchItem *self
){
	g_return_val_if_fail(LAUNCH_IS_ITEM(self), NULL);
	return self->sort_title;
}

/**
 * launch_item_set_sort_title:
 * @self: a #LaunchItem
 * @sort_title: the name used for ordering; empty derives it from the
 *   title again
 */
void
launch_item_set_sort_title(
	LaunchItem  *self,
	const gchar *sort_title
){
	g_autofree gchar *derived = NULL;

	g_return_if_fail(LAUNCH_IS_ITEM(self));

	if (sort_title == NULL || *sort_title == '\0')
	{
		derived = launch_item_make_sort_title(self->title);
		sort_title = derived;
	}
	else
		mark_edited(self, "sort_title");
	if (replace_string(&self->sort_title, sort_title))
		g_object_notify_by_pspec(G_OBJECT(self), props[PROP_SORT_TITLE]);
}

/**
 * launch_item_get_kind:
 * @self: a #LaunchItem
 *
 * Returns: what the item is
 */
LaunchItemKind
launch_item_get_kind(
	LaunchItem *self
){
	g_return_val_if_fail(LAUNCH_IS_ITEM(self), LAUNCH_ITEM_KIND_APP);
	return self->kind;
}

/**
 * launch_item_set_kind:
 * @self: a #LaunchItem
 * @kind: what the item is
 */
void
launch_item_set_kind(
	LaunchItem     *self,
	LaunchItemKind  kind
){
	g_return_if_fail(LAUNCH_IS_ITEM(self));

	if (self->kind == kind)
		return;
	self->kind = kind;
	mark_edited(self, "kind");
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_KIND]);
}

/**
 * launch_item_get_provider:
 * @self: a #LaunchItem
 *
 * Returns: (transfer none): the provider id
 */
const gchar *
launch_item_get_provider(
	LaunchItem *self
){
	g_return_val_if_fail(LAUNCH_IS_ITEM(self), NULL);
	return self->provider;
}

/**
 * launch_item_get_provider_ref:
 * @self: a #LaunchItem
 *
 * Returns: (transfer none): the provider's reference (possibly empty)
 */
const gchar *
launch_item_get_provider_ref(
	LaunchItem *self
){
	g_return_val_if_fail(LAUNCH_IS_ITEM(self), NULL);
	return self->provider_ref;
}

/**
 * launch_item_get_icon:
 * @self: a #LaunchItem
 *
 * Returns: (transfer none): an icon name or path (possibly empty)
 */
const gchar *
launch_item_get_icon(
	LaunchItem *self
){
	g_return_val_if_fail(LAUNCH_IS_ITEM(self), NULL);
	return self->icon;
}

/**
 * launch_item_set_icon:
 * @self: a #LaunchItem
 * @icon: an icon name or image path; empty to use the detected icon
 */
void
launch_item_set_icon(
	LaunchItem  *self,
	const gchar *icon
){
	g_return_if_fail(LAUNCH_IS_ITEM(self));

	if (!replace_string(&self->icon, icon))
		return;
	mark_edited(self, "icon");
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_ICON]);
}

/**
 * launch_item_get_description:
 * @self: a #LaunchItem
 *
 * Returns: (transfer none): the description (possibly empty)
 */
const gchar *
launch_item_get_description(
	LaunchItem *self
){
	g_return_val_if_fail(LAUNCH_IS_ITEM(self), NULL);
	return self->description;
}

/**
 * launch_item_set_description:
 * @self: a #LaunchItem
 * @description: the description
 */
void
launch_item_set_description(
	LaunchItem  *self,
	const gchar *description
){
	g_return_if_fail(LAUNCH_IS_ITEM(self));

	if (!replace_string(&self->description, description))
		return;
	mark_edited(self, "description");
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_DESCRIPTION]);
}

/**
 * launch_item_get_favorite:
 * @self: a #LaunchItem
 *
 * Returns: whether the item is a favourite
 */
gboolean
launch_item_get_favorite(
	LaunchItem *self
){
	g_return_val_if_fail(LAUNCH_IS_ITEM(self), FALSE);
	return self->favorite;
}

/**
 * launch_item_set_favorite:
 * @self: a #LaunchItem
 * @favorite: whether the item is a favourite
 */
void
launch_item_set_favorite(
	LaunchItem *self,
	gboolean    favorite
){
	g_return_if_fail(LAUNCH_IS_ITEM(self));

	favorite = !!favorite;
	if (self->favorite == favorite)
		return;
	self->favorite = favorite;
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_FAVORITE]);
}

/**
 * launch_item_get_hidden:
 * @self: a #LaunchItem
 *
 * Returns: whether the item is hidden
 */
gboolean
launch_item_get_hidden(
	LaunchItem *self
){
	g_return_val_if_fail(LAUNCH_IS_ITEM(self), FALSE);
	return self->hidden;
}

/**
 * launch_item_set_hidden:
 * @self: a #LaunchItem
 * @hidden: whether the item is hidden
 */
void
launch_item_set_hidden(
	LaunchItem *self,
	gboolean    hidden
){
	g_return_if_fail(LAUNCH_IS_ITEM(self));

	hidden = !!hidden;
	if (self->hidden == hidden)
		return;
	self->hidden = hidden;
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_HIDDEN]);
}

/**
 * launch_item_get_rating:
 * @self: a #LaunchItem
 *
 * Returns: 0 (unrated) to #LAUNCH_ITEM_RATING_MAX
 */
guint
launch_item_get_rating(
	LaunchItem *self
){
	g_return_val_if_fail(LAUNCH_IS_ITEM(self), 0);
	return self->rating;
}

/**
 * launch_item_set_rating:
 * @self: a #LaunchItem
 * @rating: 0 to #LAUNCH_ITEM_RATING_MAX; larger values are clamped
 */
void
launch_item_set_rating(
	LaunchItem *self,
	guint       rating
){
	g_return_if_fail(LAUNCH_IS_ITEM(self));

	rating = MIN(rating, LAUNCH_ITEM_RATING_MAX);
	if (self->rating == rating)
		return;
	self->rating = rating;
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_RATING]);
}

/**
 * launch_item_get_status:
 * @self: a #LaunchItem
 *
 * Returns: the status
 */
LaunchItemStatus
launch_item_get_status(
	LaunchItem *self
){
	g_return_val_if_fail(LAUNCH_IS_ITEM(self), LAUNCH_ITEM_STATUS_NONE);
	return self->status;
}

/**
 * launch_item_set_status:
 * @self: a #LaunchItem
 * @status: the status
 */
void
launch_item_set_status(
	LaunchItem       *self,
	LaunchItemStatus  status
){
	g_return_if_fail(LAUNCH_IS_ITEM(self));

	if (self->status == status)
		return;
	self->status = status;
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_STATUS]);
}

/**
 * launch_item_get_added:
 * @self: a #LaunchItem
 *
 * Returns: when the item was added, in Unix seconds
 */
gint64
launch_item_get_added(
	LaunchItem *self
){
	g_return_val_if_fail(LAUNCH_IS_ITEM(self), 0);
	return self->added;
}

/**
 * launch_item_get_updated:
 * @self: a #LaunchItem
 *
 * Returns: when the item was last saved, in Unix seconds
 */
gint64
launch_item_get_updated(
	LaunchItem *self
){
	g_return_val_if_fail(LAUNCH_IS_ITEM(self), 0);
	return self->updated;
}

/**
 * launch_item_get_last_played:
 * @self: a #LaunchItem
 *
 * Returns: when a session last started, in Unix seconds (0 for never)
 */
gint64
launch_item_get_last_played(
	LaunchItem *self
){
	g_return_val_if_fail(LAUNCH_IS_ITEM(self), 0);
	return self->last_played;
}

/**
 * launch_item_get_playtime:
 * @self: a #LaunchItem
 *
 * Returns: total seconds in finished sessions
 */
gint64
launch_item_get_playtime(
	LaunchItem *self
){
	g_return_val_if_fail(LAUNCH_IS_ITEM(self), 0);
	return self->playtime;
}

/**
 * launch_item_get_launch_count:
 * @self: a #LaunchItem
 *
 * Returns: how many sessions were started
 */
guint
launch_item_get_launch_count(
	LaunchItem *self
){
	g_return_val_if_fail(LAUNCH_IS_ITEM(self), 0);
	return self->launch_count;
}

/**
 * launch_item_get_version:
 * @self: a #LaunchItem
 *
 * Returns: the stored version (0 before the item is added)
 */
gint64
launch_item_get_version(
	LaunchItem *self
){
	g_return_val_if_fail(LAUNCH_IS_ITEM(self), 0);
	return self->version;
}

/**
 * launch_item_get_tags:
 * @self: a #LaunchItem
 *
 * Returns: (transfer none) (array zero-terminated=1): the tags, sorted
 */
const gchar * const *
launch_item_get_tags(
	LaunchItem *self
){
	g_return_val_if_fail(LAUNCH_IS_ITEM(self), NULL);
	return (const gchar * const *)self->tags;
}

/**
 * launch_item_has_tag:
 * @self: a #LaunchItem
 * @tag: a tag name
 *
 * Returns: %TRUE if @self carries @tag (compared case-insensitively)
 */
gboolean
launch_item_has_tag(
	LaunchItem  *self,
	const gchar *tag
){
	guint i;

	g_return_val_if_fail(LAUNCH_IS_ITEM(self), FALSE);
	if (tag == NULL)
		return FALSE;
	for (i = 0; self->tags[i] != NULL; i++)
	{
		if (g_utf8_collate(self->tags[i], tag) == 0 || g_ascii_strcasecmp(self->tags[i], tag) == 0)
			return TRUE;
	}
	return FALSE;
}

/**
 * launch_item_get_user_fields:
 * @self: a #LaunchItem
 *
 * Returns: (transfer none) (array zero-terminated=1): the fields a person
 *   edited and a rescan therefore keeps ("title", "icon", ...)
 */
const gchar * const *
launch_item_get_user_fields(
	LaunchItem *self
){
	g_return_val_if_fail(LAUNCH_IS_ITEM(self), NULL);
	return (const gchar * const *)self->user_fields;
}

/**
 * launch_item_is_user_field:
 * @self: a #LaunchItem
 * @field: a field name ("title", "sort_title", "kind", "icon",
 *   "description")
 *
 * Returns: %TRUE if a person edited @field (saved or not yet saved)
 */
gboolean
launch_item_is_user_field(
	LaunchItem  *self,
	const gchar *field
){
	guint i;

	g_return_val_if_fail(LAUNCH_IS_ITEM(self), FALSE);
	if (g_strv_contains((const gchar * const *)self->user_fields, field))
		return TRUE;
	for (i = 0; i < self->edited->len; i++)
	{
		if (g_strcmp0(g_ptr_array_index(self->edited, i), field) == 0)
			return TRUE;
	}
	return FALSE;
}

/* -- library-private ----------------------------------------------------- */

/*
 * launch_item_load:
 *
 * Fills every field from storage (or from another item) and notifies the
 * ones that changed, without marking anything as edited.  @user_fields
 * replaces the saved set; pending edits are kept.
 *
 * Returns: whether any field changed (a reload tells views only of those)
 */
gboolean
launch_item_load(
	LaunchItem          *self,
	const gchar         *id,
	const gchar         *title,
	const gchar         *sort_title,
	LaunchItemKind       kind,
	const gchar         *provider,
	const gchar         *provider_ref,
	const gchar         *icon,
	const gchar         *description,
	gboolean             favorite,
	gboolean             hidden,
	guint                rating,
	LaunchItemStatus     status,
	gint64               added,
	gint64               updated,
	gint64               last_played,
	gint64               playtime,
	guint                launch_count,
	gint64               version,
	const gchar * const *user_fields
){
	GObject *object;
	gboolean changed = FALSE;

	object = G_OBJECT(self);
	g_object_freeze_notify(object);
	/* a field changed: notified, and remembered for the return value */
#define LOAD_NOTIFY(pspec) (changed = TRUE, g_object_notify_by_pspec(object, (pspec)))
	if (replace_string(&self->id, id))
		LOAD_NOTIFY(props[PROP_ID]);
	if (replace_string(&self->title, title))
		LOAD_NOTIFY(props[PROP_TITLE]);
	if (replace_string(&self->sort_title, sort_title))
		LOAD_NOTIFY(props[PROP_SORT_TITLE]);
	if (self->kind != kind)
	{
		self->kind = kind;
		LOAD_NOTIFY(props[PROP_KIND]);
	}
	if (replace_string(&self->provider, provider))
		LOAD_NOTIFY(props[PROP_PROVIDER]);
	if (replace_string(&self->provider_ref, provider_ref))
		LOAD_NOTIFY(props[PROP_PROVIDER_REF]);
	if (replace_string(&self->icon, icon))
		LOAD_NOTIFY(props[PROP_ICON]);
	if (replace_string(&self->description, description))
		LOAD_NOTIFY(props[PROP_DESCRIPTION]);
#define LOAD_SCALAR(field, value, prop) \
	if (self->field != (value)) { self->field = (value); LOAD_NOTIFY(props[prop]); }
	LOAD_SCALAR(favorite, !!favorite, PROP_FAVORITE)
	LOAD_SCALAR(hidden, !!hidden, PROP_HIDDEN)
	LOAD_SCALAR(rating, MIN(rating, LAUNCH_ITEM_RATING_MAX), PROP_RATING)
	LOAD_SCALAR(status, status, PROP_STATUS)
	LOAD_SCALAR(added, added, PROP_ADDED)
	LOAD_SCALAR(updated, updated, PROP_UPDATED)
	LOAD_SCALAR(last_played, last_played, PROP_LAST_PLAYED)
	LOAD_SCALAR(playtime, playtime, PROP_PLAYTIME)
	LOAD_SCALAR(launch_count, launch_count, PROP_LAUNCH_COUNT)
	LOAD_SCALAR(version, version, PROP_VERSION)
#undef LOAD_SCALAR
#undef LOAD_NOTIFY
	{
		static const gchar * const none[] = { NULL };
		const gchar * const *wanted = user_fields != NULL ? user_fields : none;

		if (!g_strv_equal((const gchar * const *)self->user_fields, wanted))
		{
			g_strfreev(self->user_fields);
			self->user_fields = g_strdupv((gchar **)wanted);
			changed = TRUE;
		}
	}
	g_object_thaw_notify(object);
	return changed;
}

/* replaces the tag list (already sorted by the caller); TRUE when it changed */
gboolean
launch_item_load_tags(
	LaunchItem          *self,
	const gchar * const *tags
){
	if (tags == NULL)
	{
		static const gchar * const none[] = { NULL };
		tags = none;
	}
	if (g_strv_equal((const gchar * const *)self->tags, tags))
		return FALSE;
	g_strfreev(self->tags);
	self->tags = g_strdupv((gchar **)tags);
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_TAGS]);
	return TRUE;
}

/*
 * launch_item_take_edited:
 *
 * The saved user fields plus the pending edits, merged and sorted, for the
 * row being written; clears the pending set (the save is committing it).
 */
gchar **
launch_item_take_edited(
	LaunchItem *self
){
	GPtrArray *all;
	guint i;

	all = g_ptr_array_new();
	for (i = 0; self->user_fields[i] != NULL; i++)
		g_ptr_array_add(all, g_strdup(self->user_fields[i]));
	for (i = 0; i < self->edited->len; i++)
	{
		const gchar *field = g_ptr_array_index(self->edited, i);

		if (!g_strv_contains((const gchar * const *)self->user_fields, field))
			g_ptr_array_add(all, g_strdup(field));
	}
	g_ptr_array_set_size(self->edited, 0);
	g_ptr_array_sort(all, (GCompareFunc)g_strcmp0);
	g_ptr_array_add(all, NULL);
	return (gchar **)g_ptr_array_free(all, FALSE);
}

/*
 * launch_item_apply_scanned:
 *
 * A rescan's view of the item: provider-owned fields are updated, except
 * the ones a person edited.  Returns TRUE if anything changed.
 */
gboolean
launch_item_apply_scanned(
	LaunchItem     *self,
	const gchar    *title,
	LaunchItemKind  kind,
	const gchar    *icon,
	const gchar    *description
){
	gboolean changed;

	changed = FALSE;
	if (title != NULL && *title != '\0' && !launch_item_is_user_field(self, "title") &&
	    replace_string(&self->title, title))
	{
		changed = TRUE;
		g_object_notify_by_pspec(G_OBJECT(self), props[PROP_TITLE]);
		if (!launch_item_is_user_field(self, "sort_title"))
		{
			g_autofree gchar *sort = launch_item_make_sort_title(title);

			if (replace_string(&self->sort_title, sort))
				g_object_notify_by_pspec(G_OBJECT(self), props[PROP_SORT_TITLE]);
		}
	}
	if (!launch_item_is_user_field(self, "kind") && self->kind != kind)
	{
		self->kind = kind;
		changed = TRUE;
		g_object_notify_by_pspec(G_OBJECT(self), props[PROP_KIND]);
	}
	if (icon != NULL && *icon != '\0' && !launch_item_is_user_field(self, "icon") &&
	    replace_string(&self->icon, icon))
	{
		changed = TRUE;
		g_object_notify_by_pspec(G_OBJECT(self), props[PROP_ICON]);
	}
	if (description != NULL && *description != '\0' && !launch_item_is_user_field(self, "description") &&
	    replace_string(&self->description, description))
	{
		changed = TRUE;
		g_object_notify_by_pspec(G_OBJECT(self), props[PROP_DESCRIPTION]);
	}
	return changed;
}
