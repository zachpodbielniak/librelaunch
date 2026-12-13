/* launch-gtk-style.c - structural CSS, themes and the dynamic accent
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Four display-wide providers, each created once and reloaded in place
 * (adding a fresh provider per change leaves styles stuck):
 *
 *   structure  this file's CSS, named colours only   APPLICATION
 *   palette    the theme's @define-color lines        APPLICATION + 1
 *   accent     the selected item's colour (optional)  APPLICATION + 2
 *   user       ~/.config/librelaunch/style.css        USER
 */

#include "launch-gtk-private.h"

static GtkCssProvider *structure_provider;
static GtkCssProvider *palette_provider;
static GtkCssProvider *accent_provider;
static GtkCssProvider *user_provider;
static GtkCssProvider *font_provider;
static gboolean        desktop_animations = TRUE;

static const gchar structure_css[] =
	/* the library grid: cards lift and glow under the pointer */
	"gridview.launch-grid { background: transparent; padding: 18px; }\n"
	"gridview.launch-grid > child { padding: 10px; border-radius: 18px; background: none; }\n"
	"gridview.launch-grid > child:focus-visible { outline: none; }\n"
	".launch-card { border-radius: 16px; transition: all 180ms cubic-bezier(0.2, 0.8, 0.2, 1); }\n"
	".launch-card launch-cover { border-radius: 14px; box-shadow: 0 6px 18px alpha(black, 0.35); "
	"  transition: all 180ms cubic-bezier(0.2, 0.8, 0.2, 1); }\n"
	"gridview.launch-grid > child:hover .launch-card launch-cover { "
	"  box-shadow: 0 16px 34px alpha(black, 0.5), 0 0 0 2px alpha(@accent_bg_color, 0.55); }\n"
	"gridview.launch-grid > child:hover .launch-card { transform: translateY(-6px); }\n"
	"gridview.launch-grid > child:selected .launch-card launch-cover { "
	"  box-shadow: 0 16px 34px alpha(black, 0.5), 0 0 0 3px @accent_bg_color, 0 0 26px alpha(@accent_bg_color, 0.55); }\n"
	"gridview.launch-grid > child:selected { background: none; }\n"
	".launch-card-title { font-weight: 700; margin-top: 8px; }\n"
	".launch-card-subtitle { color: @launch_dim_fg_color; font-size: 0.85em; }\n"
	".launch-badge { background: alpha(black, 0.6); color: white; border-radius: 99px; padding: 2px 8px; "
	"  font-size: 0.75em; font-weight: 800; margin: 8px; }\n"
	".launch-badge.favorite { color: #ffd54a; }\n"
	".launch-badge.running { background: @success_color; color: black; }\n"
	/* the list view */
	"listview.launch-list { background: transparent; padding: 12px 24px; }\n"
	"listview.launch-list > row { border-radius: 12px; padding: 6px 10px; margin: 2px 0; }\n"
	"listview.launch-list > row:selected { background: alpha(@accent_bg_color, 0.2); }\n"
	".launch-list-cover { border-radius: 8px; }\n"
	/* the sidebar */
	".launch-sidebar { background: @sidebar_bg_color; }\n"
	".launch-sidebar row { border-radius: 10px; margin: 1px 8px; padding: 7px 10px; }\n"
	".launch-sidebar row:selected { background: alpha(@accent_bg_color, 0.2); color: @accent_color; }\n"
	".launch-sidebar row:selected image { color: @accent_color; }\n"
	".launch-sidebar .launch-section { color: @launch_dim_fg_color; font-size: 0.78em; font-weight: 800; "
	"  letter-spacing: 0.08em; margin: 14px 18px 4px 18px; }\n"
	".launch-sidebar .launch-count { color: @launch_dim_fg_color; font-size: 0.85em; }\n"
	/* a media server's libraries, one level in */
	".launch-sidebar row.launch-sidebar-child { margin-left: 30px; padding-top: 5px; padding-bottom: 5px; }\n"
	".launch-sidebar .launch-disclosure { min-width: 22px; min-height: 22px; padding: 0; margin: -4px -6px -4px 0; }\n"
	".launch-brand { font-weight: 900; font-size: 1.25em; letter-spacing: -0.02em; margin: 14px 18px 6px 18px; }\n"
	".launch-brand-accent { color: @accent_color; }\n"
	/* header */
	".launch-search { min-width: 360px; border-radius: 99px; }\n"
	".launch-heading { font-weight: 900; font-size: 1.7em; letter-spacing: -0.02em; margin: 20px 28px 0 28px; }\n"
	".launch-subheading { color: @launch_dim_fg_color; margin: 2px 28px 0 28px; }\n"
	/* jump back in */
	".launch-jump-back { margin: 14px 28px 4px 28px; }\n"
	".launch-section-title { font-weight: 800; font-size: 0.85em; letter-spacing: 0.08em; "
	"  color: @launch_dim_fg_color; }\n"
	/* the artwork picker */
	".launch-art-choice { padding: 6px; border-radius: 10px; }\n"
	".launch-art-thumb { border-radius: 8px; background: alpha(@window_fg_color, 0.06); }\n"
	/* stats */
	".launch-stats { margin: 0 28px 28px 28px; }\n"
	".launch-stats .launch-heading { margin-left: 0; margin-right: 0; }\n"
	".launch-stats-number { font-weight: 900; font-size: 2em; letter-spacing: -0.02em; }\n"
	".launch-stats-chart { color: @accent_bg_color; }\n"
	".launch-stats-bar block.filled { background: @accent_bg_color; }\n"
	".launch-jump-tile { padding: 6px 12px 6px 6px; border-radius: 12px; margin-bottom: 6px; }\n"
	/* detail page */
	".launch-hero-box { padding: 40px 44px 32px 44px; }\n"
	".launch-detail-title { color: white; font-weight: 900; font-size: 2.6em; letter-spacing: -0.03em; }\n"
	".launch-detail-meta { color: alpha(white, 0.82); }\n"
	".launch-chip { background: alpha(white, 0.14); color: white; border-radius: 99px; padding: 4px 12px; "
	"  font-weight: 700; font-size: 0.9em; }\n"
	".launch-chip.accent { background: alpha(@accent_bg_color, 0.85); color: @accent_fg_color; }\n"
	".launch-play { padding: 10px 26px; border-radius: 99px; font-weight: 800; font-size: 1.1em; }\n"
	".launch-detail-cover launch-cover { box-shadow: 0 20px 48px alpha(black, 0.6); border-radius: 14px; }\n"
	".launch-section-title { font-weight: 800; font-size: 1.1em; margin: 18px 0 8px 0; }\n"
	".launch-body { padding: 8px 44px 44px 44px; }\n"
	".launch-mono { font-family: monospace; font-size: 0.9em; color: @launch_dim_fg_color; }\n"
	/* sessions bar */
	".launch-sessions { background: @headerbar_bg_color; border-top: 1px solid alpha(@accent_bg_color, 0.35); "
	"  padding: 6px 14px; }\n"
	".launch-session { background: alpha(@success_color, 0.15); border-radius: 99px; padding: 3px 4px 3px 12px; }\n"
	".launch-session-dot { color: @success_color; }\n"
	/* minibuffer, echo area and which-key */
	".launch-minibuffer { background: @popover_bg_color; border-top: 2px solid @accent_bg_color; padding: 10px 16px; "
	"  box-shadow: 0 -10px 30px alpha(black, 0.35); }\n"
	".launch-mb-prompt { color: @accent_color; font-weight: 800; }\n"
	".launch-mb-input { font-weight: 600; }\n"
	".launch-mb-cursor { background: @accent_bg_color; min-width: 2px; }\n"
	".launch-mb-row { padding: 3px 10px; border-radius: 8px; }\n"
	".launch-mb-row.selected { background: alpha(@accent_bg_color, 0.28); }\n"
	".launch-mb-detail { color: @launch_dim_fg_color; font-size: 0.88em; }\n"
	".launch-mb-count { color: @launch_dim_fg_color; font-size: 0.85em; }\n"
	".launch-whichkey-key { color: @accent_color; font-weight: 800; font-family: monospace; }\n"
	".launch-whichkey-group { color: @warning_color; }\n"
	".launch-whichkey-label { color: @window_fg_color; }\n"
	/* the picker */
	".launch-picker { background: @window_bg_color; border-radius: 18px; }\n"
	".launch-picker-entry { font-size: 1.4em; padding: 12px 16px; border-radius: 14px; }\n"
	".launch-picker-row { padding: 6px 10px; border-radius: 10px; }\n"
	".launch-empty { color: @launch_dim_fg_color; }\n"
	/* LQL search: the entry says it is a query */
	".launch-search.launch-lql { font-family: monospace; box-shadow: inset 0 0 0 2px alpha(@accent_bg_color, 0.7); }\n"
	/* detail page media and the profile editor */
	".launch-media-strip { padding: 4px 2px 12px 2px; }\n"
	".launch-media { border-radius: 12px; box-shadow: 0 6px 18px alpha(black, 0.35); }\n"
	".launch-media:hover { box-shadow: 0 0 0 3px @accent_bg_color, 0 10px 26px alpha(black, 0.45); }\n"
	".launch-media-full { background: black; }\n"
	".launch-command-preview { padding: 12px 14px; border-radius: 12px; background: alpha(@window_fg_color, 0.06); }\n"
	".launch-command-preview.error { color: @error_color; }\n"
	/* couch mode: a television ten feet away */
	".launch-couch .launch-heading { font-size: 2.6em; }\n"
	".launch-couch .launch-subheading { font-size: 1.3em; }\n"
	".launch-couch gridview > child:selected .launch-card, .launch-couch gridview > child:focus .launch-card "
	"  { outline: 5px solid @accent_bg_color; outline-offset: 4px; }\n"
	".launch-couch .launch-card-title { font-size: 1.25em; }\n"
	".launch-legend { background: alpha(@headerbar_bg_color, 0.96); border-top: 1px solid alpha(@accent_bg_color, 0.35); "
	"  padding: 14px 28px; }\n"
	".launch-legend-chip { font-size: 1.15em; font-weight: 700; }\n"
	".launch-legend-glyph { font-size: 1.5em; font-weight: 900; }\n"
	".launch-legend-glyph.south { color: #6cc644; }\n"
	".launch-legend-glyph.east { color: #e5534b; }\n"
	".launch-legend-glyph.north { color: #e3b341; }\n"
	".launch-legend-glyph.west { color: #4493f8; }\n"
	/* compatibility chips: ProtonDB tiers and Steam device verdicts */
	".launch-chip.launch-tier.platinum { background: alpha(#b4c7dc, 0.85); color: #1b1f24; }\n"
	".launch-chip.launch-tier.gold { background: alpha(#cfb53b, 0.85); color: #1b1f24; }\n"
	".launch-chip.launch-tier.silver { background: alpha(#a6a6a6, 0.85); color: #1b1f24; }\n"
	".launch-chip.launch-tier.bronze { background: alpha(#cd7f32, 0.85); color: #1b1f24; }\n"
	".launch-chip.launch-tier.borked { background: alpha(#ff3333, 0.85); color: white; }\n"
	".launch-chip.launch-tier.native { background: alpha(#26a269, 0.85); color: white; }\n"
	".launch-chip.launch-compat.verified { background: alpha(@success_color, 0.75); color: white; }\n"
	".launch-chip.launch-compat.playable { background: alpha(@warning_color, 0.75); color: #1b1f24; }\n"
	".launch-chip.launch-compat.unsupported { background: alpha(@error_color, 0.75); color: white; }\n"
	".launch-save-path { font-family: monospace; font-size: 0.9em; }\n";

/**
 * launch_gtk_style_init:
 *
 * Creates the providers once, on the default display.
 */
void
launch_gtk_style_init(
	LaunchConfig *config
){
	GdkDisplay *display;
	g_autofree gchar *user_css = NULL;

	display = gdk_display_get_default();
	if (display == NULL || structure_provider != NULL)
		return;
	structure_provider = gtk_css_provider_new();
	palette_provider = gtk_css_provider_new();
	accent_provider = gtk_css_provider_new();
	user_provider = gtk_css_provider_new();
	gtk_css_provider_load_from_string(structure_provider, structure_css);
	gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(structure_provider),
	                                           GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(palette_provider),
	                                           GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
	gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(accent_provider),
	                                           GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 2);
	user_css = g_build_filename(g_get_user_config_dir(), "librelaunch", "style.css", NULL);
	if (g_file_test(user_css, G_FILE_TEST_IS_REGULAR))
		gtk_css_provider_load_from_path(user_provider, user_css);
	gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(user_provider),
	                                           GTK_STYLE_PROVIDER_PRIORITY_USER);
	font_provider = gtk_css_provider_new();
	gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(font_provider),
	                                           GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 3);
	/* the desktop's own choice: ui.animations can only turn motion off */
	g_object_get(gtk_settings_get_for_display(display), "gtk-enable-animations", &desktop_animations, NULL);
	launch_gtk_style_apply_theme(config);
	launch_gtk_style_apply_options(config);
}

/**
 * launch_gtk_style_apply_options:
 * @config: the configuration
 *
 * Applies `ui.font` (a font family for the whole interface; empty follows
 * the desktop) and `ui.animations` (off turns GTK's animations and the
 * cards' hover lifts off; on follows the desktop's setting).
 */
void
launch_gtk_style_apply_options(
	LaunchConfig *config
){
	GdkDisplay *display = gdk_display_get_default();
	g_autofree gchar *css = NULL;

	if (display == NULL || font_provider == NULL)
		return;
	if (config->ui.font != NULL && *config->ui.font != '\0')
	{
		g_autofree gchar *family = g_strescape(config->ui.font, NULL);

		css = g_strdup_printf("window, popover, dialog { font-family: \"%s\"; }\n", family);
	}
	if (!config->ui.animations)
	{
		gchar *with = g_strconcat(css != NULL ? css : "", "* { transition: none; animation: none; }\n", NULL);

		g_free(css);
		css = with;
	}
	gtk_css_provider_load_from_string(font_provider, css != NULL ? css : "");
	g_object_set(gtk_settings_get_for_display(display), "gtk-enable-animations",
	             config->ui.animations && desktop_animations, NULL);
}

/**
 * launch_gtk_style_apply_theme:
 *
 * Loads `ui.theme` into the palette provider and makes libadwaita's
 * colour scheme follow the theme's variant.  An unknown theme falls back
 * to "system" with a warning.
 */
void
launch_gtk_style_apply_theme(
	LaunchConfig *config
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *css = NULL;
	LaunchThemeVariant variant;
	AdwStyleManager *manager;

	if (palette_provider == NULL)
		return;
	variant = LAUNCH_THEME_VARIANT_SYSTEM;
	css = launch_theme_get_css(config->ui.theme, &variant, &error);
	if (css == NULL)
	{
		g_warning("%s; using the system theme", error->message);
		css = g_strdup("");
	}
	gtk_css_provider_load_from_string(palette_provider, css);
	manager = adw_style_manager_get_default();
	adw_style_manager_set_color_scheme(manager, variant == LAUNCH_THEME_VARIANT_DARK ? ADW_COLOR_SCHEME_FORCE_DARK
	                                            : variant == LAUNCH_THEME_VARIANT_LIGHT ? ADW_COLOR_SCHEME_FORCE_LIGHT
	                                            : ADW_COLOR_SCHEME_DEFAULT);
}

/**
 * launch_gtk_style_set_accent:
 * @color: (nullable): "#rrggbb" to tint the accent with, %NULL for the
 *   theme's own
 *
 * The dynamic accent: the selected item's colour.  An empty provider is
 * loaded for %NULL, never an empty rule.
 */
void
launch_gtk_style_set_accent(
	const gchar *color
){
	g_autofree gchar *css = NULL;

	if (accent_provider == NULL)
		return;
	if (color == NULL)
	{
		gtk_css_provider_load_from_string(accent_provider, "");
		return;
	}
	css = g_strdup_printf("@define-color accent_bg_color %s;\n@define-color accent_color %s;\n"
	                      "@define-color accent_fg_color white;\n@define-color launch_glow_color %s;\n",
	                      color, color, color);
	gtk_css_provider_load_from_string(accent_provider, css);
}
