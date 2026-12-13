/* launch-gtk-private.h - the GTK frontend's shared types and helpers
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Private to clients/gtk/.  Presentation only: every read and write goes
 * through LaunchLibrary, LaunchService and LaunchConfig.
 */

#ifndef LAUNCH_GTK_PRIVATE_H
#define LAUNCH_GTK_PRIVATE_H

#include <adwaita.h>
#include <librelaunch.h>

G_BEGIN_DECLS

/* -- the cover widget (launch-gtk-cover.c) -- */

#define LAUNCH_TYPE_GTK_COVER (launch_gtk_cover_get_type ())
G_DECLARE_FINAL_TYPE(LaunchGtkCover, launch_gtk_cover, LAUNCH, GTK_COVER, GtkWidget)

GtkWidget *
launch_gtk_cover_new(
	LaunchLibrary *library,
	gboolean       hero
);

void
launch_gtk_cover_set_item(
	LaunchGtkCover *self,
	LaunchItem     *item
);

void
launch_gtk_cover_set_size(
	LaunchGtkCover *self,
	gint            width,
	gint            height
);

/* TRUE when the cover draws real artwork rather than generated art */
gboolean
launch_gtk_cover_has_artwork(
	LaunchGtkCover *self
);

/* the accent for an item: from its cover art, else its generated colours */
gchar *
launch_gtk_item_accent(
	LaunchLibrary *library,
	LaunchItem    *item
);

/* the two colours of an item's generated art, "#rrggbb" */
void
launch_gtk_item_colors(
	LaunchItem *item,
	gchar     **top,
	gchar     **bottom
);

/* -- styling (launch-gtk-style.c) -- */

void
launch_gtk_style_init(
	LaunchConfig *config
);

void
launch_gtk_style_apply_theme(
	LaunchConfig *config
);

void
launch_gtk_style_apply_options(
	LaunchConfig *config
);

void
launch_gtk_style_set_accent(
	const gchar *color
);

/* -- the main window (launch-gtk-window.c) -- */

#define LAUNCH_TYPE_GTK_WINDOW (launch_gtk_window_get_type ())
G_DECLARE_FINAL_TYPE(LaunchGtkWindow, launch_gtk_window, LAUNCH, GTK_WINDOW, AdwApplicationWindow)

LaunchGtkWindow *
launch_gtk_window_new(
	AdwApplication *application,
	LaunchApp      *app
);

LaunchApp *
launch_gtk_window_get_app(
	LaunchGtkWindow *self
);

gchar *
launch_gtk_window_get_item_menu(
	LaunchGtkWindow *self
);

const gchar *
launch_gtk_window_get_layout(
	LaunchGtkWindow *self
);

LaunchItem *
launch_gtk_window_get_selected(
	LaunchGtkWindow *self
);

void
launch_gtk_window_show_detail(
	LaunchGtkWindow *self,
	LaunchItem      *item
);

void
launch_gtk_window_toast(
	LaunchGtkWindow *self,
	const gchar     *text
);

void
launch_gtk_window_run_command(
	LaunchGtkWindow *self,
	const gchar     *command
);

void
launch_gtk_window_open_minibuffer(
	LaunchGtkWindow *self,
	const gchar     *purpose
);

gboolean
launch_gtk_window_select_item(
	LaunchGtkWindow *self,
	LaunchItem      *item
);

LaunchCommands *
launch_gtk_window_get_commands(
	LaunchGtkWindow *self
);

/* -- the control-socket methods of a primary GTK instance (launch-gtk-control.c) -- */

void
launch_gtk_control_register(
	GtkApplication      *application,
	LaunchControlServer *server
);

void
launch_gtk_window_feed_keys(
	LaunchGtkWindow *self,
	const gchar     *keys
);

/* -- the detail page (launch-gtk-detail.c) -- */

GtkWidget *
launch_gtk_detail_new(
	LaunchGtkWindow *window,
	LaunchItem      *item
);

/* -- media servers (launch-gtk-media.c) -- */

/* the Playback / Episodes / Tracks section of a media item's page, or NULL */
GtkWidget *
launch_gtk_media_section(
	LaunchGtkWindow *window,
	LaunchItem      *item
);

/* the Media servers dialog: list, add (with every sign-in), sync, remove */
void
launch_gtk_media_servers_present(
	LaunchGtkWindow *window
);

/* plays @item (or one of its episodes) through the manager; toasts */
gboolean
launch_gtk_media_play(
	LaunchGtkWindow  *window,
	LaunchItem       *item,
	const gchar      *entry_ref,
	gint64            start,
	GError          **error
);

/* marks @item watched, or unwatched when it is, in the background */
void
launch_gtk_media_toggle_watched(
	LaunchGtkWindow *window,
	LaunchItem      *item
);

/* reads @item's episodes or tracks, then offers them in the minibuffer */
void
launch_gtk_media_choose_episode(
	LaunchGtkWindow *window,
	LaunchItem      *item
);

/* what continue watching would play for @item, if it was read */
LaunchMediaEntry *
launch_gtk_window_get_continue_entry(
	LaunchGtkWindow *self,
	LaunchItem      *item
);

/* opens the minibuffer on @candidates (taken) for @purpose */
void
launch_gtk_window_read_minibuffer(
	LaunchGtkWindow *self,
	const gchar     *purpose,
	const gchar     *prompt,
	GPtrArray       *candidates
);

/* -- preferences (launch-gtk-prefs.c) -- */

void
launch_gtk_prefs_present(
	LaunchGtkWindow *window
);

/* -- the quick-launch picker (launch-gtk-picker.c) -- */

GtkWindow *
launch_gtk_picker_new(
	AdwApplication *application,
	LaunchApp      *app
);

/* -- screenshots (launch-gtk-frontend.c) -- */

void
launch_gtk_screenshot_arm(
	GtkWindow *window
);

void
launch_gtk_window_push_page(
	LaunchGtkWindow   *self,
	AdwNavigationPage *page,
	const gchar       *tag
);

/* launch-gtk-welcome.c */
void
launch_gtk_welcome_present(
	LaunchGtkWindow *window
);

/* launch-gtk-art-picker.c */
void
launch_gtk_art_picker_present(
	LaunchGtkWindow   *window,
	LaunchItem        *item,
	LaunchArtworkKind  kind
);

/* launch-gtk-stats.c */
void
launch_gtk_stats_present(
	LaunchGtkWindow *window
);

/* launch-gtk-item-editor.c */
void
launch_gtk_item_editor_present(
	LaunchGtkWindow *window,
	LaunchItem      *item,
	const gchar     *target
);

void
launch_gtk_item_remove_confirm(
	LaunchGtkWindow *window,
	GtkWidget       *parent,
	LaunchItem      *item
);

/* launch-gtk-profile-editor.c */
void
launch_gtk_profile_editor_present(
	LaunchGtkWindow *window,
	LaunchItem      *item,
	LaunchProfile   *profile
);

void
launch_gtk_log_viewer_present(
	LaunchGtkWindow *window,
	const gchar     *title,
	const gchar     *path
);

void
launch_gtk_image_viewer_present(
	LaunchGtkWindow *window,
	const gchar     *title,
	const gchar     *path
);

LaunchGamepad *
launch_gtk_window_get_gamepad(
	LaunchGtkWindow *self
);

void
launch_gtk_window_set_search(
	LaunchGtkWindow *self,
	const gchar     *text
);

/* launch-gtk-saves.c */
GtkWidget *
launch_gtk_saves_section(
	LaunchGtkWindow *window,
	LaunchItem      *item
);

void
launch_gtk_saves_present(
	LaunchGtkWindow *window
);

void
launch_gtk_saves_backup_item(
	LaunchGtkWindow *window,
	LaunchItem      *item
);

void
launch_gtk_saves_restore_item(
	LaunchGtkWindow *window,
	LaunchItem      *item
);

/* launch-gtk-gowl.c */
GtkWidget *
launch_gtk_gowl_section(
	LaunchGtkWindow *window,
	LaunchItem      *item
);

G_END_DECLS

#endif /* LAUNCH_GTK_PRIVATE_H */
