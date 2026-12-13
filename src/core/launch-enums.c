/* launch-enums.c - GTypes for librelaunch's public enums
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "librelaunch.h"

/* Nicks are the wire and storage names: never change one once released. */
G_DEFINE_ENUM_TYPE(LaunchError, launch_error,
	G_DEFINE_ENUM_VALUE(LAUNCH_ERROR_FAILED, "failed"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ERROR_CONFIG, "config"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ERROR_IO, "io"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ERROR_NOT_FOUND, "not-found"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ERROR_CONFLICT, "conflict"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ERROR_INVALID, "invalid"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ERROR_NOT_SUPPORTED, "not-supported"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ERROR_PROVIDER, "provider"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ERROR_LAUNCH, "launch"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ERROR_STORE, "store"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ERROR_PLUGIN, "plugin"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ERROR_CONTROL, "control"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ERROR_NETWORK, "network"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ERROR_DENIED, "denied"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ERROR_NO_INSTANCE, "no-instance"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ERROR_AUTH, "auth"))

G_DEFINE_ENUM_TYPE(LaunchItemKind, launch_item_kind,
	G_DEFINE_ENUM_VALUE(LAUNCH_ITEM_KIND_APP, "app"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ITEM_KIND_GAME, "game"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ITEM_KIND_ROM, "rom"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ITEM_KIND_TOOL, "tool"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ITEM_KIND_LINK, "link"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ITEM_KIND_MOVIE, "movie"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ITEM_KIND_SHOW, "show"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ITEM_KIND_ALBUM, "album"))

G_DEFINE_ENUM_TYPE(LaunchItemStatus, launch_item_status,
	G_DEFINE_ENUM_VALUE(LAUNCH_ITEM_STATUS_NONE, "none"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ITEM_STATUS_BACKLOG, "backlog"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ITEM_STATUS_PLAYING, "playing"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ITEM_STATUS_COMPLETED, "completed"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ITEM_STATUS_ABANDONED, "abandoned"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ITEM_STATUS_WISHLIST, "wishlist"))

G_DEFINE_ENUM_TYPE(LaunchArtworkKind, launch_artwork_kind,
	G_DEFINE_ENUM_VALUE(LAUNCH_ARTWORK_ICON, "icon"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ARTWORK_COVER, "cover"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ARTWORK_HERO, "hero"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ARTWORK_LOGO, "logo"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ARTWORK_BACKGROUND, "background"),
	G_DEFINE_ENUM_VALUE(LAUNCH_ARTWORK_SCREENSHOT, "screenshot"))

G_DEFINE_ENUM_TYPE(LaunchHealthKind, launch_health_kind,
	G_DEFINE_ENUM_VALUE(LAUNCH_HEALTH_CANNOT_LAUNCH, "cannot-launch"),
	G_DEFINE_ENUM_VALUE(LAUNCH_HEALTH_NO_COVER, "no-cover"),
	G_DEFINE_ENUM_VALUE(LAUNCH_HEALTH_DUPLICATE, "duplicate"))

/**
 * launch_enum_to_nick:
 * @enum_type: a registered enum #GType
 * @value: a value of @enum_type
 *
 * Maps an enum value to its nick, the spelling used in YAML, SQL rows and
 * the control protocol.
 *
 * Returns: (transfer none) (nullable): the nick, or %NULL for a value the
 *   type does not define
 */
const gchar *
launch_enum_to_nick(
	GType  enum_type,
	gint   value
){
	GEnumClass *klass;
	GEnumValue *found;
	const gchar *nick;

	g_return_val_if_fail(G_TYPE_IS_ENUM(enum_type), NULL);

	/* the class is kept alive by the type system once referenced, so the
	 * nick string stays valid after the unref */
	klass = g_type_class_ref(enum_type);
	found = g_enum_get_value(klass, value);
	nick = found != NULL ? found->value_nick : NULL;
	g_type_class_unref(klass);
	return nick;
}

/**
 * launch_enum_from_nick:
 * @enum_type: a registered enum #GType
 * @nick: (nullable): the nick to look up
 * @value: (out): the value for @nick
 *
 * The inverse of launch_enum_to_nick().  Untrusted input is fine: an
 * unknown or %NULL nick is reported, not asserted.
 *
 * Returns: %TRUE if @nick names a value of @enum_type
 */
gboolean
launch_enum_from_nick(
	GType         enum_type,
	const gchar  *nick,
	gint         *value
){
	GEnumClass *klass;
	GEnumValue *found;

	g_return_val_if_fail(G_TYPE_IS_ENUM(enum_type), FALSE);
	g_return_val_if_fail(value != NULL, FALSE);

	if (nick == NULL)
		return FALSE;
	klass = g_type_class_ref(enum_type);
	found = g_enum_get_value_by_nick(klass, nick);
	if (found != NULL)
		*value = found->value;
	g_type_class_unref(klass);
	return found != NULL;
}
