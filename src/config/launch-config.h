/* launch-config.h - the configuration: one public struct, YAML and C
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_CONFIG_H
#define LAUNCH_CONFIG_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <gio/gio.h>
#include "core/launch-types.h"

G_BEGIN_DECLS

/*
 * The configuration is a plain public struct so a C configuration file
 * (~/.config/librelaunch/config.c, compiled with crispy) can assign
 * members directly, gst-style.  YAML maps onto the same members through
 * the schema (launch-config-schema.c), which knows each member's offset.
 *
 * ABI rule: members are only ever APPENDED to a section struct, and
 * sections are only appended to LaunchConfig, so a config.c compiled
 * against an older header keeps working.
 */

/**
 * LaunchConfigUi:
 * @frontend: `ui.frontend`, the frontend run with no verb or `--frontend`
 * @theme: `ui.theme`, the colour theme
 * @view: `ui.view`, "grid" or "list"
 * @card_size: `ui.card_size`, cover width in the grid, in pixels
 * @sort: `ui.sort`, the library's default order
 * @show_hidden: `ui.show_hidden`, list items marked hidden
 * @animations: `ui.animations`, hover and transition effects
 * @dynamic_accent: `ui.dynamic_accent`, tint the accent from cover art
 * @keep_running: `ui.keep_running`, keep the service after the window
 *   closes
 * @font: `ui.font`, interface font ("" follows the desktop)
 * @picker_width: `ui.picker_width`, width of the quick-launch window
 * @jump_back_in: `ui.jump_back_in`, the row of what you played last
 * @welcome: `ui.welcome`, the welcome screen at the next start
 *
 * The `ui` section.
 */
typedef struct
{
	gchar    *frontend;
	gchar    *theme;
	gchar    *view;
	gint      card_size;
	gchar    *sort;
	gboolean  show_hidden;
	gboolean  animations;
	gboolean  dynamic_accent;
	gboolean  keep_running;
	gchar    *font;
	gint      picker_width;
	gboolean  jump_back_in;
	gboolean  welcome;
} LaunchConfigUi;

/**
 * LaunchConfigKeys:
 * @profile: `keys.profile`, "doom", "emacs" or "vim"
 * @bindings: (array zero-terminated=1): `keys.bindings`, extra bindings
 *   ("C-c p = launch-with-profile", "normal: g l = launch-item")
 * @which_key: `keys.which_key`, show continuations of a pending sequence
 *
 * The `keys` section.
 */
typedef struct
{
	gchar     *profile;
	gchar    **bindings;
	gboolean   which_key;
} LaunchConfigKeys;

/**
 * LaunchConfigLibrary:
 * @database: `library.database`, path of the library database ("" for
 *   `$XDG_DATA_HOME/librelaunch/library.db`)
 * @scan_on_start: `library.scan_on_start`, scan enabled providers at start
 * @watch: `library.watch`, rescan when scanned directories change
 * @merge_duplicates: `library.merge_duplicates`, fold the same title found
 *   by two providers into one item with several profiles
 *
 * The `library` section.
 */
typedef struct
{
	gchar    *database;
	gboolean  scan_on_start;
	gboolean  watch;
	gboolean  merge_duplicates;
} LaunchConfigLibrary;

/**
 * LaunchConfigProviders:
 * @system_enabled: `providers.system.enabled`
 * @system_path_binaries: `providers.system.path_binaries`, also list bare
 *   `$PATH` executables without a desktop entry
 * @path_enabled: `providers.path.enabled`
 * @appimage_enabled: `providers.appimage.enabled`
 * @appimage_dirs: (array zero-terminated=1): `providers.appimage.dirs`
 * @flatpak_enabled: `providers.flatpak.enabled`
 * @flatpak_user: `providers.flatpak.user`, the user installation
 * @flatpak_system: `providers.flatpak.system`, the system installation
 * @source_enabled: `providers.source.enabled`
 * @source_build_dir: `providers.source.build_dir` ("" for the cache)
 * @steam_enabled: `providers.steam.enabled`
 * @steam_root: `providers.steam.root` ("" to detect)
 * @lutris_enabled: `providers.lutris.enabled`
 * @lutris_database: `providers.lutris.database` ("" to detect)
 * @emulator_enabled: `providers.emulator.enabled`
 * @wine_enabled: `providers.wine.enabled`
 * @wine_prefixes: `providers.wine.prefixes` ("" for the data dir)
 * @wine_runner_dirs: (array zero-terminated=1): `providers.wine.runner_dirs`
 * @wine_default_runner: `providers.wine.default_runner`, the runner of
 *   Windows items whose profile names none
 * @heroic_enabled: `providers.heroic.enabled`
 * @heroic_root: `providers.heroic.root`, Heroic's config directory ("" to
 *   detect)
 * @itch_enabled: `providers.itch.enabled`
 * @itch_database: `providers.itch.database`, the itch app's butler.db (""
 *   to detect)
 * @bottles_enabled: `providers.bottles.enabled`
 * @bottles_root: `providers.bottles.root`, the directory of bottles (""
 *   to detect)
 *
 * The `providers` section, flattened: one member per provider option.
 */
typedef struct
{
	gboolean   system_enabled;
	gboolean   system_path_binaries;
	gboolean   path_enabled;
	gboolean   appimage_enabled;
	gchar    **appimage_dirs;
	gboolean   flatpak_enabled;
	gboolean   flatpak_user;
	gboolean   flatpak_system;
	gboolean   source_enabled;
	gchar     *source_build_dir;
	gboolean   steam_enabled;
	gchar     *steam_root;
	gboolean   lutris_enabled;
	gchar     *lutris_database;
	gboolean   emulator_enabled;
	gboolean   wine_enabled;
	gchar     *wine_prefixes;
	gchar    **wine_runner_dirs;
	gchar     *wine_default_runner;
	gboolean   heroic_enabled;
	gchar     *heroic_root;
	gboolean   itch_enabled;
	gchar     *itch_database;
	gboolean   bottles_enabled;
	gchar     *bottles_root;
} LaunchConfigProviders;

/**
 * LaunchConfigLaunch:
 * @systemd_scope: `launch.systemd_scope`, run each launch in its own
 *   systemd user scope
 * @capture_output: `launch.capture_output`, keep stdout/stderr logs
 * @log_dir: `launch.log_dir` ("" for the state dir)
 * @default_wrappers: (array zero-terminated=1): `launch.default_wrappers`,
 *   wrappers added to every new profile
 * @kill_timeout: `launch.kill_timeout`, seconds between stop and kill
 * @external_tracking: `launch.external_tracking`, follow games started
 *   through Steam or Lutris
 *
 * The `launch` section.
 */
typedef struct
{
	gboolean   systemd_scope;
	gboolean   capture_output;
	gchar     *log_dir;
	gchar    **default_wrappers;
	gint       kill_timeout;
	gboolean   external_tracking;
} LaunchConfigLaunch;

/**
 * LaunchConfigMetadata:
 * @enabled: `metadata.enabled`, use online metadata sources at all
 * @auto_fetch: `metadata.auto_fetch`, fetch for newly found items
 * @sources: (array zero-terminated=1): `metadata.sources`, in priority
 *   order
 * @language: `metadata.language`, preferred language code
 *
 * The `metadata` section.
 */
typedef struct
{
	gboolean   enabled;
	gboolean   auto_fetch;
	gchar    **sources;
	gchar     *language;
} LaunchConfigMetadata;

/**
 * LaunchConfigPlugins:
 * @enabled: `plugins.enabled`, the master switch
 * @enable: (array zero-terminated=1): `plugins.enable`, the plugin ids
 *   you turned on (opt-in; empty by default)
 * @disabled: (array zero-terminated=1): `plugins.disabled`
 * @dirs: (array zero-terminated=1): `plugins.dirs`, extra search dirs
 * @grants: (array zero-terminated=1): `plugins.grants`, "id:capability"
 * @lua_max_instructions: `plugins.lua_max_instructions`
 * @lua_max_memory_mb: `plugins.lua_max_memory_mb`
 * @tallow_max_steps: `plugins.tallow_max_steps`
 * @tallow_max_memory_mb: `plugins.tallow_max_memory_mb`
 *
 * The `plugins` section.
 */
typedef struct
{
	gboolean   enabled;
	gchar    **enable;
	gchar    **disabled;
	gchar    **dirs;
	gchar    **grants;
	gint       lua_max_instructions;
	gint       lua_max_memory_mb;
	gint       tallow_max_steps;
	gint       tallow_max_memory_mb;
} LaunchConfigPlugins;

/**
 * LaunchConfigControl:
 * @enabled: `control.enabled`, serve the control socket
 * @name: `control.name`, an instance name for `librelaunchctl -i`
 *
 * The `control` section.
 */
typedef struct
{
	gboolean  enabled;
	gchar    *name;
} LaunchConfigControl;

/**
 * LaunchConfigLogging:
 * @level: `logging.level`
 * @file: `logging.file` ("" for stderr only)
 *
 * The `logging` section.
 */
typedef struct
{
	gchar *level;
	gchar *file;
} LaunchConfigLogging;

/**
 * LaunchConfigEmulation:
 * @rom_dirs: (array zero-terminated=1): `emulation.rom_dirs`, directories
 *   holding one folder per system (snes/, gba/, psx/, ...)
 * @systems: (array zero-terminated=1): `emulation.systems`, "SYSTEM =
 *   COMMAND" overrides and additions
 * @cores_dirs: (array zero-terminated=1): `emulation.cores_dirs`, where
 *   RetroArch cores are looked up for `{core:NAME}`
 * @retroarch: `emulation.retroarch`, the RetroArch command
 *
 * The `emulation` section.
 */
typedef struct
{
	gchar **rom_dirs;
	gchar **systems;
	gchar **cores_dirs;
	gchar  *retroarch;
} LaunchConfigEmulation;

/**
 * LaunchConfigGamepad:
 * @enabled: `gamepad.enabled`, read game controllers in the window
 * @bindings: (array zero-terminated=1): `gamepad.bindings`, "BUTTON =
 *   command" additions and overrides
 * @deadzone: `gamepad.deadzone`, stick travel (percent) that counts
 * @couch_mode: `gamepad.couch_mode`, start the window in couch mode
 *
 * The `gamepad` section.
 */
typedef struct
{
	gboolean   enabled;
	gchar    **bindings;
	gint       deadzone;
	gboolean   couch_mode;
} LaunchConfigGamepad;

/**
 * LaunchConfigSaves:
 * @enabled: `saves.enabled`
 * @dir: `saves.dir`, where backups are kept ("" for the data dir)
 * @format: `saves.format`, "tar.zst", "tar.gz", "tar.xz", "tar.bz2",
 *   "tar" or "zip"
 * @compression_level: `saves.compression_level`, 0 for the default
 * @keep: `saves.keep`, backups kept per item (0: all)
 * @auto_backup: `saves.auto_backup`, "off", "after-exit",
 *   "before-launch" or "both"
 * @interval_hours: `saves.interval_hours`, the scheduled routine (0: off)
 * @only_changed: `saves.only_changed`, skip unchanged saves
 * @include_config: `saves.include_config`, also configuration files
 * @manifest: `saves.manifest`, a local Ludusavi manifest ("" downloads)
 * @manifest_url: `saves.manifest_url`
 * @manifest_max_age_days: `saves.manifest_max_age_days`
 *
 * The `saves` section.
 */
typedef struct
{
	gboolean   enabled;
	gchar     *dir;
	gchar     *format;
	gint       compression_level;
	gint       keep;
	gchar     *auto_backup;
	gint       interval_hours;
	gboolean   only_changed;
	gboolean   include_config;
	gchar     *manifest;
	gchar     *manifest_url;
	gint       manifest_max_age_days;
} LaunchConfigSaves;

/**
 * LaunchConfigGowl:
 * @enabled: `gowl.enabled`
 * @socket: `gowl.socket` ("" for $GOWL_SOCKET or the runtime dir's)
 * @games_tag: `gowl.games_tag`, the tag for game windows (0: leave)
 * @fullscreen_games: `gowl.fullscreen_games`
 * @follow: `gowl.follow`, view the launched window's tag
 * @return_on_exit: `gowl.return_on_exit`, view the earlier tags again
 * @float_picker: `gowl.float_picker`, float and centre the picker
 *
 * The `gowl` section.
 */
typedef struct
{
	gboolean   enabled;
	gchar     *socket;
	gint       games_tag;
	gboolean   fullscreen_games;
	gboolean   follow;
	gboolean   return_on_exit;
	gboolean   float_picker;
} LaunchConfigGowl;

/**
 * LaunchConfigMedia:
 * @enabled: `media.enabled`, media servers at all
 * @player: `media.player`, the player command (mpv reports progress)
 * @player_args: (array zero-terminated=1): `media.player_args`, extra
 *   arguments for the player
 * @report_seconds: `media.report_seconds`, how often playback progress is
 *   reported to the server
 * @watched_percent: `media.watched_percent`, how far into an item counts
 *   as watched
 * @sync_minutes: `media.sync_minutes`, the primary instance's
 *   incremental sync (0: only on request)
 * @continue_minutes: `media.continue_minutes`, how long the "continue
 *   watching" list is cached
 * @disabled: (array zero-terminated=1): `media.disabled`, backends
 *   ("jellyfin", "plex") whose servers are not synced
 *
 * The `media` section.
 */
typedef struct
{
	gboolean   enabled;
	gchar     *player;
	gchar    **player_args;
	gint       report_seconds;
	gint       watched_percent;
	gint       sync_minutes;
	gint       continue_minutes;
	gchar    **disabled;
} LaunchConfigMedia;

/**
 * LaunchConfigAllItems:
 * @hide_kinds: (array zero-terminated=1): `all_items.hide_kinds`, item
 *   kinds kept out of "All items" ("album", "app")
 * @hide_providers: (array zero-terminated=1): `all_items.hide_providers`,
 *   providers whose items are kept out ("flatpak", "jellyfin")
 * @hide_tags: (array zero-terminated=1): `all_items.hide_tags`, items
 *   with any of these tags are kept out
 *
 * The `all_items` section: what the "All items" view leaves out (each
 * media library also has its own switch).  Other views still show it.
 */
typedef struct
{
	gchar **hide_kinds;
	gchar **hide_providers;
	gchar **hide_tags;
} LaunchConfigAllItems;

#define LAUNCH_TYPE_CONFIG (launch_config_get_type ())
G_DECLARE_FINAL_TYPE(LaunchConfig, launch_config, LAUNCH, CONFIG, GObject)

/**
 * LaunchConfig:
 * @ui: the `ui` section
 * @keys: the `keys` section
 * @library: the `library` section
 * @providers: the `providers` section
 * @launch: the `launch` section
 * @metadata: the `metadata` section
 * @plugins: the `plugins` section
 * @control: the `control` section
 * @logging: the `logging` section
 * @emulation: the `emulation` section
 * @gamepad: the `gamepad` section
 * @saves: the `saves` section
 * @gowl: the `gowl` section
 * @media: the `media` section
 * @all_items: the `all_items` section
 *
 * The effective configuration.  Read members directly from C; from other
 * languages use launch_config_get_string() and friends.  Change values
 * that should be saved with launch_config_set_string() and friends: they
 * validate, update the YAML document and emit #LaunchConfig::changed.  A
 * `config.c` assigns members directly (see #LAUNCH_CONFIG_SET_STRING); its
 * changes apply to this process and are never written to the YAML file.
 */
struct _LaunchConfig
{
	GObject parent_instance;

	/*< public >*/
	LaunchConfigUi         ui;
	LaunchConfigKeys       keys;
	LaunchConfigLibrary    library;
	LaunchConfigProviders  providers;
	LaunchConfigLaunch     launch;
	LaunchConfigMetadata   metadata;
	LaunchConfigPlugins    plugins;
	LaunchConfigControl    control;
	LaunchConfigLogging    logging;
	LaunchConfigEmulation  emulation;
	LaunchConfigGamepad    gamepad;
	LaunchConfigSaves      saves;
	LaunchConfigGowl       gowl;
	LaunchConfigMedia      media;
	LaunchConfigAllItems   all_items;
};

/**
 * LAUNCH_CONFIG_SET_STRING:
 * @member: a `gchar *` member of #LaunchConfig
 * @value: the new value (copied)
 *
 * Replaces a string member from a `config.c`, freeing the old value.
 */
#define LAUNCH_CONFIG_SET_STRING(member, value) \
	G_STMT_START { gchar *launch_config_new_ = g_strdup(value); \
	               g_free(member); (member) = launch_config_new_; } G_STMT_END

/**
 * LAUNCH_CONFIG_SET_STRV:
 * @member: a #GStrv member of #LaunchConfig
 * @...: the new elements (copied), terminated by %NULL
 *
 * Replaces a list member from a `config.c`, freeing the old list.
 */
#define LAUNCH_CONFIG_SET_STRV(member, ...) \
	G_STMT_START { const gchar *launch_config_v_[] = { __VA_ARGS__ }; \
	               gchar **launch_config_new_ = g_strdupv((gchar **)launch_config_v_); \
	               g_strfreev(member); (member) = launch_config_new_; } G_STMT_END

/**
 * LAUNCH_CONFIG_C_ENTRY:
 *
 * The symbol a `config.c` exports:
 * `G_MODULE_EXPORT gboolean launch_config_init(LaunchConfig *config);`
 */
#define LAUNCH_CONFIG_C_ENTRY "launch_config_init"

LaunchConfig *
launch_config_new(
	void
);

LaunchConfig *
launch_config_load(
	const gchar  *explicit_path,
	GError      **error
);

gboolean
launch_config_load_file(
	LaunchConfig  *self,
	const gchar   *path,
	GError       **error
);

gboolean
launch_config_load_data(
	LaunchConfig  *self,
	const gchar   *text,
	const gchar   *origin,
	GError       **error
);

const gchar *
launch_config_get_default_yaml(
	void
);

const gchar *
launch_config_get_default_c(
	void
);

gchar *
launch_config_find_path(
	void
);

gchar *
launch_config_get_user_path(
	void
);

const gchar *
launch_config_get_path(
	LaunchConfig *self
);

const gchar *
launch_config_get_save_path(
	LaunchConfig *self
);

void
launch_config_set_save_path(
	LaunchConfig *self,
	const gchar  *path
);

gchar **
launch_config_get_warnings(
	LaunchConfig *self
);

gboolean
launch_config_is_set(
	LaunchConfig *self,
	const gchar  *key
);

const gchar *
launch_config_get_string(
	LaunchConfig *self,
	const gchar  *key
);

gint
launch_config_get_int(
	LaunchConfig *self,
	const gchar  *key
);

gboolean
launch_config_get_boolean(
	LaunchConfig *self,
	const gchar  *key
);

const gchar * const *
launch_config_get_string_list(
	LaunchConfig *self,
	const gchar  *key
);

gchar *
launch_config_get_value_text(
	LaunchConfig *self,
	const gchar  *key
);

gboolean
launch_config_set_string(
	LaunchConfig  *self,
	const gchar   *key,
	const gchar   *value,
	GError       **error
);

gboolean
launch_config_set_int(
	LaunchConfig  *self,
	const gchar   *key,
	gint           value,
	GError       **error
);

gboolean
launch_config_set_boolean(
	LaunchConfig  *self,
	const gchar   *key,
	gboolean       value,
	GError       **error
);

gboolean
launch_config_set_string_list(
	LaunchConfig        *self,
	const gchar         *key,
	const gchar * const *value,
	GError             **error
);

gboolean
launch_config_set_from_text(
	LaunchConfig  *self,
	const gchar   *key,
	const gchar   *text,
	GError       **error
);

gboolean
launch_config_needs_confirmation(
	const gchar *key
);

guint
launch_config_validate(
	LaunchConfig *self
);

gchar *
launch_config_to_yaml(
	LaunchConfig  *self,
	GError       **error
);

gboolean
launch_config_save(
	LaunchConfig  *self,
	GError       **error
);

void
launch_config_save_async(
	LaunchConfig        *self,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

gboolean
launch_config_save_finish(
	LaunchConfig  *self,
	GAsyncResult  *result,
	GError       **error
);

gchar *
launch_config_find_c_path(
	void
);

gchar *
launch_config_compile_c_file(
	const gchar  *path,
	gboolean      force,
	GError      **error
);

gboolean
launch_config_apply_c_file(
	LaunchConfig  *self,
	const gchar   *path,
	gboolean       force,
	GError       **error
);

gchar *
launch_config_expand_path(
	const gchar *path
);

G_END_DECLS

#endif /* LAUNCH_CONFIG_H */
