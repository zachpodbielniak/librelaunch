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
	G_DEFINE_ENUM_VALUE(LAUNCH_ERROR_NO_INSTANCE, "no-instance"))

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
