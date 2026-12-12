/* launch-theme.h - colour themes
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_THEME_H
#define LAUNCH_THEME_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <glib-object.h>

G_BEGIN_DECLS

/**
 * LaunchThemeVariant:
 * @LAUNCH_THEME_VARIANT_SYSTEM: follow the desktop's light or dark
 * @LAUNCH_THEME_VARIANT_LIGHT: a light palette
 * @LAUNCH_THEME_VARIANT_DARK: a dark palette
 *
 * Whether a theme is light or dark, so the toolkit's own colours follow.
 * Append-only.
 */
typedef enum
{
	LAUNCH_THEME_VARIANT_SYSTEM,
	LAUNCH_THEME_VARIANT_LIGHT,
	LAUNCH_THEME_VARIANT_DARK
} LaunchThemeVariant;

#define LAUNCH_TYPE_THEME_VARIANT (launch_theme_variant_get_type ())
GType
launch_theme_variant_get_type(
	void
) G_GNUC_CONST;

gchar **
launch_theme_list(
	void
);

gchar *
launch_theme_get_css(
	const gchar         *name,
	LaunchThemeVariant  *variant,
	GError             **error
);

gchar *
launch_theme_get_label(
	const gchar *name
);

const gchar *
launch_theme_next(
	const gchar *current
);

G_END_DECLS

#endif /* LAUNCH_THEME_H */
