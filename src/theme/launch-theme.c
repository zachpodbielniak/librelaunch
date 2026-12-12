/* launch-theme.c - colour themes
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A theme is a palette written as CSS `@define-color` lines using
 * libadwaita's colour names plus librelaunch's own (`launch_*`).  The GTK
 * frontend's structural CSS only ever refers to named colours, so every
 * palette, built in or a user's file, styles all of it.
 */

#include <string.h>
#include "librelaunch.h"

G_DEFINE_ENUM_TYPE(LaunchThemeVariant, launch_theme_variant,
	G_DEFINE_ENUM_VALUE(LAUNCH_THEME_VARIANT_SYSTEM, "system"),
	G_DEFINE_ENUM_VALUE(LAUNCH_THEME_VARIANT_LIGHT, "light"),
	G_DEFINE_ENUM_VALUE(LAUNCH_THEME_VARIANT_DARK, "dark"))

typedef struct
{
	const gchar        *name;
	const gchar        *label;
	LaunchThemeVariant  variant;
	const gchar        *base;     /* window background */
	const gchar        *mantle;   /* sidebar, header bar */
	const gchar        *crust;    /* deepest shade: hero gradient, borders */
	const gchar        *surface;  /* cards, views */
	const gchar        *overlay;  /* popovers, raised surfaces */
	const gchar        *text;
	const gchar        *subtext;
	const gchar        *accent;
	const gchar        *accent_fg;
	const gchar        *red;
	const gchar        *green;
	const gchar        *yellow;
} Palette;

static const Palette palettes[] = {
	{ "system", "System", LAUNCH_THEME_VARIANT_SYSTEM, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
	  NULL, NULL },
	{ "catppuccin-mocha", "Catppuccin Mocha", LAUNCH_THEME_VARIANT_DARK, "#1e1e2e", "#181825", "#11111b", "#313244",
	  "#45475a", "#cdd6f4", "#a6adc8", "#cba6f7", "#11111b", "#f38ba8", "#a6e3a1", "#f9e2af" },
	{ "catppuccin-latte", "Catppuccin Latte", LAUNCH_THEME_VARIANT_LIGHT, "#eff1f5", "#e6e9ef", "#dce0e8", "#ffffff",
	  "#ccd0da", "#4c4f69", "#6c6f85", "#8839ef", "#ffffff", "#d20f39", "#40a02b", "#df8e1d" },
	{ "gruvbox-dark", "Gruvbox Dark", LAUNCH_THEME_VARIANT_DARK, "#282828", "#1d2021", "#141617", "#3c3836",
	  "#504945", "#ebdbb2", "#a89984", "#fe8019", "#1d2021", "#fb4934", "#b8bb26", "#fabd2f" },
	{ "nord", "Nord", LAUNCH_THEME_VARIANT_DARK, "#2e3440", "#272c36", "#20242c", "#3b4252", "#434c5e", "#eceff4",
	  "#d8dee9", "#88c0d0", "#2e3440", "#bf616a", "#a3be8c", "#ebcb8b" },
	{ "dracula", "Dracula", LAUNCH_THEME_VARIANT_DARK, "#282a36", "#21222c", "#191a21", "#343746", "#44475a",
	  "#f8f8f2", "#a9adc1", "#bd93f9", "#191a21", "#ff5555", "#50fa7b", "#f1fa8c" },
	{ "tokyo-night", "Tokyo Night", LAUNCH_THEME_VARIANT_DARK, "#1a1b26", "#16161e", "#101014", "#24283b",
	  "#2f334d", "#c0caf5", "#a9b1d6", "#7aa2f7", "#16161e", "#f7768e", "#9ece6a", "#e0af68" },
	{ "dark", "Dark", LAUNCH_THEME_VARIANT_DARK, "#1d1d20", "#18181b", "#101012", "#2a2a2e", "#36363b", "#f2f2f4",
	  "#a5a5ab", "#3584e4", "#ffffff", "#e01b24", "#2ec27e", "#e5a50a" },
	{ "light", "Light", LAUNCH_THEME_VARIANT_LIGHT, "#fafafb", "#ebebed", "#deddda", "#ffffff", "#f0f0f2",
	  "#1d1d20", "#5e5c64", "#3584e4", "#ffffff", "#c01c28", "#26a269", "#c64600" },
};

/* the user's theme directory */
static gchar *
user_theme_dir(
	void
){
	return g_build_filename(g_get_user_config_dir(), "librelaunch", "themes", NULL);
}

static const Palette *
find_palette(
	const gchar *name
){
	guint i;

	for (i = 0; i < G_N_ELEMENTS(palettes); i++)
	{
		if (g_strcmp0(palettes[i].name, name) == 0)
			return &palettes[i];
	}
	return NULL;
}

/* the CSS of a built-in palette */
static gchar *
palette_css(
	const Palette *p
){
	GString *css;

	css = g_string_new(NULL);
	if (p->base == NULL)
		return g_string_free(css, FALSE); /* system: libadwaita's own */
	g_string_append_printf(css, "/* librelaunch-theme: label=\"%s\" variant=%s */\n", p->label,
	                       launch_enum_to_nick(LAUNCH_TYPE_THEME_VARIANT, p->variant));
#define DEF(name, value) g_string_append_printf(css, "@define-color %s %s;\n", name, value)
	DEF("window_bg_color", p->base);
	DEF("window_fg_color", p->text);
	DEF("view_bg_color", p->base);
	DEF("view_fg_color", p->text);
	DEF("headerbar_bg_color", p->mantle);
	DEF("headerbar_fg_color", p->text);
	DEF("headerbar_backdrop_color", p->mantle);
	DEF("headerbar_shade_color", p->crust);
	DEF("sidebar_bg_color", p->mantle);
	DEF("sidebar_fg_color", p->text);
	DEF("sidebar_backdrop_color", p->mantle);
	DEF("secondary_sidebar_bg_color", p->mantle);
	DEF("secondary_sidebar_fg_color", p->text);
	DEF("card_bg_color", p->surface);
	DEF("card_fg_color", p->text);
	DEF("popover_bg_color", p->overlay);
	DEF("popover_fg_color", p->text);
	DEF("dialog_bg_color", p->base);
	DEF("dialog_fg_color", p->text);
	DEF("thumbnail_bg_color", p->surface);
	DEF("thumbnail_fg_color", p->text);
	DEF("accent_bg_color", p->accent);
	DEF("accent_fg_color", p->accent_fg);
	DEF("accent_color", p->accent);
	DEF("destructive_bg_color", p->red);
	DEF("destructive_fg_color", p->accent_fg);
	DEF("destructive_color", p->red);
	DEF("success_bg_color", p->green);
	DEF("success_color", p->green);
	DEF("warning_bg_color", p->yellow);
	DEF("warning_color", p->yellow);
	DEF("error_bg_color", p->red);
	DEF("error_color", p->red);
	DEF("launch_crust_color", p->crust);
	DEF("launch_surface_color", p->surface);
	DEF("launch_overlay_color", p->overlay);
	DEF("launch_dim_fg_color", p->subtext);
	DEF("launch_glow_color", p->accent);
#undef DEF
	return g_string_free(css, FALSE);
}

/* the variant from a user file's header line, or SYSTEM */
static LaunchThemeVariant
header_variant(
	const gchar *css
){
	const gchar *header;

	header = strstr(css, "librelaunch-theme:");
	if (header == NULL || (strchr(css, '\n') != NULL && header > strchr(css, '\n')))
		return LAUNCH_THEME_VARIANT_SYSTEM;
	if (strstr(header, "variant=dark") != NULL)
		return LAUNCH_THEME_VARIANT_DARK;
	if (strstr(header, "variant=light") != NULL)
		return LAUNCH_THEME_VARIANT_LIGHT;
	return LAUNCH_THEME_VARIANT_SYSTEM;
}

/**
 * launch_theme_list:
 *
 * The built-in themes, then the user's (`~/.config/librelaunch/themes/
 * NAME.css`) that do not shadow a built-in name.
 *
 * Returns: (transfer full) (array zero-terminated=1): theme names
 */
gchar **
launch_theme_list(
	void
){
	g_autofree gchar *dir = NULL;
	g_autoptr(GDir) handle = NULL;
	g_autoptr(GPtrArray) user = NULL;
	GPtrArray *names;
	const gchar *file;
	guint i;

	names = g_ptr_array_new();
	for (i = 0; i < G_N_ELEMENTS(palettes); i++)
		g_ptr_array_add(names, g_strdup(palettes[i].name));

	dir = user_theme_dir();
	handle = g_dir_open(dir, 0, NULL);
	user = g_ptr_array_new_with_free_func(g_free);
	while (handle != NULL && (file = g_dir_read_name(handle)) != NULL)
	{
		if (g_str_has_suffix(file, ".css"))
		{
			g_autofree gchar *name = g_strndup(file, strlen(file) - 4);

			if (find_palette(name) == NULL)
				g_ptr_array_add(user, g_steal_pointer(&name));
		}
	}
	g_ptr_array_sort(user, (GCompareFunc)g_strcmp0);
	for (i = 0; i < user->len; i++)
		g_ptr_array_add(names, g_strdup(g_ptr_array_index(user, i)));
	g_ptr_array_add(names, NULL);
	return (gchar **)g_ptr_array_free(names, FALSE);
}

/**
 * launch_theme_get_css:
 * @name: a theme name
 * @variant: (out) (optional): light, dark or system
 * @error: return location for a #GError
 *
 * The palette CSS of a theme: a user file of that name wins over a
 * built-in one, so a built-in theme can be tweaked by copying it.  The
 * "system" theme is empty: the toolkit's own colours apply.
 *
 * Returns: (transfer full) (nullable): the CSS, or %NULL for an unknown
 *   theme (%LAUNCH_ERROR_NOT_FOUND)
 */
gchar *
launch_theme_get_css(
	const gchar         *name,
	LaunchThemeVariant  *variant,
	GError             **error
){
	g_autofree gchar *dir = NULL;
	g_autofree gchar *file = NULL;
	g_autofree gchar *path = NULL;
	const Palette *palette;
	gchar *css;

	if (name == NULL || *name == '\0' || strchr(name, '/') != NULL || name[0] == '.')
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no theme \"%s\"", name != NULL ? name : "");
		return NULL;
	}
	dir = user_theme_dir();
	file = g_strdup_printf("%s.css", name);
	path = g_build_filename(dir, file, NULL);
	if (g_file_get_contents(path, &css, NULL, NULL))
	{
		if (variant != NULL)
			*variant = header_variant(css);
		return css;
	}
	palette = find_palette(name);
	if (palette == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no theme \"%s\" (see %s)", name, dir);
		return NULL;
	}
	if (variant != NULL)
		*variant = palette->variant;
	return palette_css(palette);
}

/**
 * launch_theme_get_label:
 * @name: a theme name
 *
 * Returns: (transfer full): a display name ("Catppuccin Mocha"), from the
 *   user file's header when it has one
 */
gchar *
launch_theme_get_label(
	const gchar *name
){
	g_autofree gchar *css = NULL;
	const Palette *palette;
	const gchar *label;

	palette = find_palette(name);
	css = launch_theme_get_css(name, NULL, NULL);
	label = css != NULL ? strstr(css, "label=\"") : NULL;
	if (label != NULL)
	{
		const gchar *end = strchr(label + 7, '"');

		if (end != NULL)
			return g_strndup(label + 7, (gsize)(end - label - 7));
	}
	return g_strdup(palette != NULL ? palette->label : name);
}

/**
 * launch_theme_next:
 * @current: (nullable): the current theme
 *
 * Returns: (transfer none): the built-in theme after @current, wrapping
 *   around (for the next-theme command)
 */
const gchar *
launch_theme_next(
	const gchar *current
){
	guint i;

	for (i = 0; i < G_N_ELEMENTS(palettes); i++)
	{
		if (g_strcmp0(palettes[i].name, current) == 0)
			return palettes[(i + 1) % G_N_ELEMENTS(palettes)].name;
	}
	return palettes[0].name;
}
