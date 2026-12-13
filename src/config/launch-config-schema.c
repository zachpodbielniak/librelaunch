/* launch-config-schema.c - the single source of truth for every option
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Every option is one row below: key, type, flags, struct member, default,
 * choices/bounds and documentation.  Loading, validation, saving, the
 * generated data/default-config.yaml, data/default-config.c and
 * docs/configuration/options.org all come from this table (`make
 * config-files` regenerates the files; the /config/no-drift test fails
 * when they disagree).  To add an option: append a member to its section
 * struct in launch-config.h, add a row here, run `make config-files`.
 */

#include <string.h>
#include "librelaunch.h"

G_DEFINE_ENUM_TYPE(LaunchConfigType, launch_config_type,
	G_DEFINE_ENUM_VALUE(LAUNCH_CONFIG_TYPE_SECTION, "section"),
	G_DEFINE_ENUM_VALUE(LAUNCH_CONFIG_TYPE_BOOLEAN, "boolean"),
	G_DEFINE_ENUM_VALUE(LAUNCH_CONFIG_TYPE_INT, "int"),
	G_DEFINE_ENUM_VALUE(LAUNCH_CONFIG_TYPE_STRING, "string"),
	G_DEFINE_ENUM_VALUE(LAUNCH_CONFIG_TYPE_ENUM, "enum"),
	G_DEFINE_ENUM_VALUE(LAUNCH_CONFIG_TYPE_STRING_LIST, "string-list"))

G_DEFINE_FLAGS_TYPE(LaunchConfigFlags, launch_config_flags,
	G_DEFINE_ENUM_VALUE(LAUNCH_CONFIG_FLAG_NONE, "none"),
	G_DEFINE_ENUM_VALUE(LAUNCH_CONFIG_FLAG_RESTART, "restart"),
	G_DEFINE_ENUM_VALUE(LAUNCH_CONFIG_FLAG_SECURITY, "security"),
	G_DEFINE_ENUM_VALUE(LAUNCH_CONFIG_FLAG_PATH, "path"))

/* row helpers: one line per option keeps the table readable */
#define SECTION(k, d) \
	{ (k), LAUNCH_CONFIG_TYPE_SECTION, LAUNCH_CONFIG_FLAG_NONE, -1, NULL, NULL, 0, 0, (d) }
#define BOOL(k, m, def, f, d) \
	{ (k), LAUNCH_CONFIG_TYPE_BOOLEAN, (f), G_STRUCT_OFFSET(LaunchConfig, m), (def), NULL, 0, 0, (d) }
#define INT(k, m, def, lo, hi, f, d) \
	{ (k), LAUNCH_CONFIG_TYPE_INT, (f), G_STRUCT_OFFSET(LaunchConfig, m), (def), NULL, (lo), (hi), (d) }
#define STR(k, m, def, f, d) \
	{ (k), LAUNCH_CONFIG_TYPE_STRING, (f), G_STRUCT_OFFSET(LaunchConfig, m), (def), NULL, 0, 0, (d) }
#define ENUM(k, m, def, ch, f, d) \
	{ (k), LAUNCH_CONFIG_TYPE_ENUM, (f), G_STRUCT_OFFSET(LaunchConfig, m), (def), (ch), 0, 0, (d) }
#define LIST(k, m, def, f, d) \
	{ (k), LAUNCH_CONFIG_TYPE_STRING_LIST, (f), G_STRUCT_OFFSET(LaunchConfig, m), (def), NULL, 0, 0, (d) }

#define F_NONE     LAUNCH_CONFIG_FLAG_NONE
#define F_RESTART  LAUNCH_CONFIG_FLAG_RESTART
#define F_SECURITY LAUNCH_CONFIG_FLAG_SECURITY
#define F_PATH     LAUNCH_CONFIG_FLAG_PATH

static const LaunchConfigOption options[] = {
	SECTION("ui", "How librelaunch looks and which frontend starts by default."),
	ENUM("ui.frontend", ui.frontend, "gtk", "gtk|cli|daemon|tui", F_NONE,
	     "Frontend run when `librelaunch` gets no verb and no --frontend.\n"
	     "Without a display, gtk falls back to cli."),
	STR("ui.theme", ui.theme, "catppuccin-mocha", F_NONE,
	    "Colour theme: system, light, dark, catppuccin-mocha, catppuccin-latte,\n"
	    "gruvbox-dark, nord, dracula, tokyo-night, or the name of a CSS file in\n"
	    "~/.config/librelaunch/themes/."),
	ENUM("ui.view", ui.view, "grid", "grid|list", F_NONE,
	     "Library layout: a grid of cover art or a compact list."),
	INT("ui.card_size", ui.card_size, "180", 96, 480, F_NONE,
	    "Width of a cover card in the grid, in pixels (Ctrl+scroll changes it)."),
	ENUM("ui.sort", ui.sort, "title", "title|last-played|added|playtime|rating", F_NONE,
	     "Default order of the library."),
	BOOL("ui.show_hidden", ui.show_hidden, "false", F_NONE,
	     "List items you marked hidden."),
	BOOL("ui.animations", ui.animations, "true", F_NONE,
	     "Hover lifts, transitions and other motion (also follows the desktop setting)."),
	BOOL("ui.dynamic_accent", ui.dynamic_accent, "true", F_NONE,
	     "Tint the accent colour from the selected item's cover art."),
	BOOL("ui.keep_running", ui.keep_running, "false", F_NONE,
	     "Keep the service (control socket, session tracking) running after the\n"
	     "last window closes."),
	STR("ui.font", ui.font, "", F_NONE,
	    "Interface font family; empty follows the desktop."),
	INT("ui.picker_width", ui.picker_width, "640", 320, 2000, F_NONE,
	    "Width of the quick-launch picker window (`librelaunch --picker`), in pixels."),
	BOOL("ui.welcome", ui.welcome, "true", F_NONE,
	     "Show the welcome screen (where your games are, media servers, your own\n"
	     "items) at the next start of an empty library; it turns itself off once\n"
	     "seen.  M-x welcome opens it any time."),
	BOOL("ui.jump_back_in", ui.jump_back_in, "true", F_NONE,
	     "Show what you played last in a row above All items, one click to\n"
	     "launch again."),

	SECTION("keys", "Keyboard navigation.  Everything also works with the mouse."),
	ENUM("keys.profile", keys.profile, "doom", "doom|emacs|vim", F_NONE,
	     "Keybinding profile: doom (SPC leader, evil-style), emacs (C-x / M-x) or vim."),
	LIST("keys.bindings", keys.bindings, "", F_NONE,
	     "Extra bindings, each \"KEYS = command\", optionally prefixed with a state:\n"
	     "\"C-c p = launch-with-profile\", \"normal: g l = launch-item\".\n"
	     "\"KEYS = none\" removes a binding."),
	BOOL("keys.which_key", keys.which_key, "true", F_NONE,
	     "Show the possible continuations of a pending key sequence."),

	SECTION("library", "The library database and automatic scanning."),
	STR("library.database", library.database, "", F_PATH | F_RESTART,
	    "Path of the library database; empty uses $XDG_DATA_HOME/librelaunch/library.db."),
	BOOL("library.scan_on_start", library.scan_on_start, "true", F_NONE,
	     "Scan every enabled provider when librelaunch starts."),
	BOOL("library.watch", library.watch, "true", F_NONE,
	     "Rescan when a scanned directory (ROMs, AppImages, Steam libraries) changes."),
	BOOL("library.merge_duplicates", library.merge_duplicates, "true", F_NONE,
	     "Fold the same title found by two providers into one item with one profile each."),

	SECTION("providers", "Where items come from.  Each provider can be turned off."),
	SECTION("providers.system", "Installed applications: desktop entries and $PATH."),
	BOOL("providers.system.enabled", providers.system_enabled, "true", F_NONE,
	     "Import applications from desktop entries."),
	BOOL("providers.system.path_binaries", providers.system_path_binaries, "false", F_NONE,
	     "Also offer bare $PATH executables that have no desktop entry."),
	SECTION("providers.path", "Local binaries and scripts you add by hand."),
	BOOL("providers.path.enabled", providers.path_enabled, "true", F_NONE,
	     "Allow items that run a local binary or script."),
	SECTION("providers.appimage", "AppImages found in directories (never executed to scan)."),
	BOOL("providers.appimage.enabled", providers.appimage_enabled, "true", F_NONE,
	     "Scan the directories below for AppImages."),
	LIST("providers.appimage.dirs", providers.appimage_dirs, "~/Applications,~/.local/bin", F_PATH,
	     "Directories scanned for *.AppImage files."),
	SECTION("providers.flatpak", "Flatpak applications."),
	BOOL("providers.flatpak.enabled", providers.flatpak_enabled, "true", F_NONE,
	     "Import installed flatpak applications."),
	BOOL("providers.flatpak.user", providers.flatpak_user, "true", F_NONE,
	     "Include the user installation (~/.local/share/flatpak)."),
	BOOL("providers.flatpak.system", providers.flatpak_system, "true", F_NONE,
	     "Include the system installation (/var/lib/flatpak)."),
	SECTION("providers.source", "Programs built from source with per-profile build options."),
	BOOL("providers.source.enabled", providers.source_enabled, "true", F_NONE,
	     "Allow items built from a source tree."),
	STR("providers.source.build_dir", providers.source_build_dir, "", F_PATH,
	    "Where builds go; empty uses $XDG_CACHE_HOME/librelaunch/builds."),
	SECTION("providers.steam", "The Steam library (read locally; no account or API key)."),
	BOOL("providers.steam.enabled", providers.steam_enabled, "true", F_NONE,
	     "Import installed Steam games."),
	STR("providers.steam.root", providers.steam_root, "", F_PATH,
	    "Steam's data directory; empty detects ~/.steam/steam, ~/.local/share/Steam\n"
	    "and the flatpak's."),
	SECTION("providers.lutris", "The Lutris library."),
	BOOL("providers.lutris.enabled", providers.lutris_enabled, "true", F_NONE,
	     "Import games installed through Lutris."),
	STR("providers.lutris.database", providers.lutris_database, "", F_PATH,
	    "Lutris's pga.db; empty detects the native and flatpak locations."),
	SECTION("providers.emulator", "ROMs launched through emulators (systems are configured under emulation)."),
	BOOL("providers.emulator.enabled", providers.emulator_enabled, "true", F_NONE,
	     "Scan ROM directories and launch ROMs through their emulator."),
	SECTION("providers.wine", "Windows programs through Wine, Proton or umu-launcher."),
	BOOL("providers.wine.enabled", providers.wine_enabled, "true", F_NONE,
	     "Allow Windows programs with per-item prefixes."),
	STR("providers.wine.prefixes", providers.wine_prefixes, "", F_PATH,
	    "Where per-item Wine prefixes live; empty uses $XDG_DATA_HOME/librelaunch/prefixes."),
	LIST("providers.wine.runner_dirs", providers.wine_runner_dirs,
	     "~/.local/share/Steam/compatibilitytools.d,~/.local/share/lutris/runners/wine", F_PATH,
	     "Directories searched for Wine and Proton builds."),
	STR("providers.wine.default_runner", providers.wine_default_runner, "wine", F_NONE,
	    "Runner of Windows programs whose profile names none: wine, wine:NAME,\n"
	    "proton, proton:NAME, umu or umu:PROTON (see `librelaunch runners`)."),

	SECTION("providers.heroic", "Epic, GOG and Amazon games installed through the Heroic Games Launcher."),
	BOOL("providers.heroic.enabled", providers.heroic_enabled, "true", F_NONE,
	     "Import games Heroic installed (and its side-loaded apps)."),
	STR("providers.heroic.root", providers.heroic_root, "", F_PATH,
	    "Heroic's configuration directory; empty finds ~/.config/heroic or the flatpak's."),

	SECTION("providers.itch", "Games installed by the itch.io app."),
	BOOL("providers.itch.enabled", providers.itch_enabled, "true", F_NONE,
	     "Import games the itch app installed."),
	STR("providers.itch.database", providers.itch_database, "", F_PATH,
	    "The itch app's butler.db; empty finds ~/.config/itch/db/butler.db or the flatpak's."),

	SECTION("providers.bottles", "Programs added to Bottles (Wine environments)."),
	BOOL("providers.bottles.enabled", providers.bottles_enabled, "true", F_NONE,
	     "Import each bottle's programs, launched with bottles-cli."),
	STR("providers.bottles.root", providers.bottles_root, "", F_PATH,
	    "The directory holding the bottles; empty finds ~/.local/share/bottles/bottles\n"
	    "or the flatpak's."),

	SECTION("launch", "How things are started and tracked."),
	BOOL("launch.systemd_scope", launch.systemd_scope, "true", F_NONE,
	     "Run each launch in its own systemd user scope (stop/kill the whole tree,\n"
	     "accurate playtime).  Falls back to a plain child process without systemd."),
	BOOL("launch.capture_output", launch.capture_output, "true", F_NONE,
	     "Keep each session's stdout and stderr in a log file."),
	STR("launch.log_dir", launch.log_dir, "", F_PATH,
	    "Where session logs go; empty uses $XDG_STATE_HOME/librelaunch/logs."),
	LIST("launch.default_wrappers", launch.default_wrappers, "", F_NONE,
	     "Wrappers added to every new profile, e.g. [gamemode, mangohud]."),
	INT("launch.kill_timeout", launch.kill_timeout, "10", 0, 600, F_NONE,
	    "Seconds between asking a session to stop (SIGTERM) and killing it."),
	BOOL("launch.external_tracking", launch.external_tracking, "true", F_NONE,
	     "Follow games started through Steam or Lutris so playtime is recorded."),

	SECTION("metadata", "Descriptions, artwork and links from online sources.\n"
	        "API keys are never stored here: see docs/library/metadata.org."),
	BOOL("metadata.enabled", metadata.enabled, "true", F_NONE,
	     "Use online metadata sources at all."),
	BOOL("metadata.auto_fetch", metadata.auto_fetch, "false", F_NONE,
	     "Fetch metadata and artwork for newly found items automatically."),
	LIST("metadata.sources", metadata.sources,
	     "steamgriddb,steam,igdb,screenscraper,libretro-thumbnails,appstream,wikipedia,protondb,steam-compat", F_NONE,
	     "Sources to ask, in priority order."),
	STR("metadata.language", metadata.language, "en", F_NONE,
	    "Preferred language for descriptions."),

	SECTION("plugins", "Plugins are opt-in: nothing runs unless its id is listed in plugins.enable."),
	BOOL("plugins.enabled", plugins.enabled, "true", F_SECURITY,
	     "Master switch for all plugins."),
	LIST("plugins.enable", plugins.enable, "", F_SECURITY,
	     "Ids of the plugins you turned on."),
	LIST("plugins.disabled", plugins.disabled, "", F_NONE,
	     "Ids never loaded, even when listed in plugins.enable."),
	LIST("plugins.dirs", plugins.dirs, "", F_PATH | F_SECURITY,
	     "Extra directories searched for plugins (before the standard ones)."),
	LIST("plugins.grants", plugins.grants, "", F_SECURITY,
	     "Capabilities granted to sandboxed plugins, each \"id:capability\"\n"
	     "(network, files, launch, write)."),
	INT("plugins.lua_max_instructions", plugins.lua_max_instructions, "10000000", 1000, G_MAXINT, F_NONE,
	    "Instruction budget of one Lua plugin call."),
	INT("plugins.lua_max_memory_mb", plugins.lua_max_memory_mb, "64", 1, 4096, F_NONE,
	    "Memory cap of one Lua plugin, in MiB."),
	INT("plugins.tallow_max_steps", plugins.tallow_max_steps, "10000000", 1000, G_MAXINT, F_NONE,
	    "Step budget of one Tallow plugin call."),
	INT("plugins.tallow_max_memory_mb", plugins.tallow_max_memory_mb, "64", 1, 4096, F_NONE,
	    "Memory cap of one Tallow plugin, in MiB."),

	SECTION("control", "The local control socket used by librelaunchctl and the CLI."),
	BOOL("control.enabled", control.enabled, "true", F_RESTART,
	     "Serve $XDG_RUNTIME_DIR/librelaunch/control.sock (same user only)."),
	STR("control.name", control.name, "", F_RESTART,
	    "An instance name; adds $XDG_RUNTIME_DIR/librelaunch/NAME.sock for librelaunchctl -i NAME."),

	SECTION("emulation", "Emulator systems for the emulator provider."),
	LIST("emulation.rom_dirs", emulation.rom_dirs, "~/ROMs", F_PATH,
	     "Directories with one folder per system (snes, gba, psx, n64, ...); ROMs\n"
	     "inside become items launched through that system's emulator."),
	LIST("emulation.systems", emulation.systems, "", F_NONE,
	     "\"SYSTEM = COMMAND\" overrides or additions; {rom} is the ROM's path and\n"
	     "{core:NAME} a RetroArch core: \"snes = bsnes {rom}\",\n"
	     "\"gba = retroarch -L {core:mgba} {rom}\".  Optionally \"SYSTEM [EXT,EXT] = ...\"."),
	LIST("emulation.cores_dirs", emulation.cores_dirs,
	     "~/.config/retroarch/cores,~/.var/app/org.libretro.RetroArch/config/retroarch/cores,"
	     "/usr/lib64/libretro,/usr/lib/libretro", F_PATH,
	     "Where RetroArch cores ({core:NAME}) are looked up."),
	STR("emulation.retroarch", emulation.retroarch, "retroarch", F_NONE,
	    "The RetroArch command used by the built-in presets\n"
	    "(\"flatpak run org.libretro.RetroArch\" for the flatpak)."),

	SECTION("gamepad", "Game controllers in the window (couch mode)."),
	BOOL("gamepad.enabled", gamepad.enabled, "true", F_NONE,
	     "Read game controllers (evdev) while the window is focused; buttons run\n"
	     "commands, so the library works from the couch."),
	LIST("gamepad.bindings", gamepad.bindings, "", F_NONE,
	     "Extra button bindings, each \"BUTTON = command\": \"west = tag-item\".\n"
	     "Buttons: south east north west l1 r1 l2 r2 select start mode thumbl thumbr\n"
	     "dpad-up dpad-down dpad-left dpad-right.  \"BUTTON = none\" removes one."),
	INT("gamepad.deadzone", gamepad.deadzone, "50", 10, 90, F_NONE,
	    "How far (percent) a stick must move to count as a direction."),
	BOOL("gamepad.couch_mode", gamepad.couch_mode, "false", F_NONE,
	     "Start the window in couch mode: full screen, large covers, a button legend."),

	SECTION("saves", "Save-game backups: where games keep their saves comes from the Ludusavi manifest."),
	BOOL("saves.enabled", saves.enabled, "true", F_NONE,
	     "Back up and restore save games."),
	STR("saves.dir", saves.dir, "", F_PATH,
	    "Where backups are kept; empty uses $XDG_DATA_HOME/librelaunch/saves."),
	ENUM("saves.format", saves.format, "tar.zst", "tar.zst|tar.gz|tar.xz|tar.bz2|tar|zip", F_NONE,
	     "Archive format of new backups (restoring reads any of them)."),
	INT("saves.compression_level", saves.compression_level, "0", 0, 22, F_NONE,
	    "Compression level (0 is the format's default; zstd goes to 22, gzip/xz/bzip2/zip to 9)."),
	INT("saves.keep", saves.keep, "10", 0, 10000, F_NONE,
	    "Backups kept per item; older ones are deleted.  0 keeps every backup."),
	ENUM("saves.auto_backup", saves.auto_backup, "after-exit", "off|after-exit|before-launch|both", F_NONE,
	     "Back up an item's saves automatically when it exits, before it starts, or both."),
	INT("saves.interval_hours", saves.interval_hours, "24", 0, 8760, F_NONE,
	    "The routine: every this many hours the running instance (GTK or --daemon) backs up\n"
	    "every item whose saves changed.  0 turns it off."),
	BOOL("saves.only_changed", saves.only_changed, "true", F_NONE,
	     "Skip automatic and scheduled backups when the save files are the same as in the last one."),
	BOOL("saves.include_config", saves.include_config, "false", F_NONE,
	     "Also back up files the manifest marks as configuration, not only saves."),
	STR("saves.manifest", saves.manifest, "", F_PATH,
	    "A local Ludusavi manifest to use; empty downloads saves.manifest_url and keeps it cached."),
	STR("saves.manifest_url", saves.manifest_url,
	    "https://raw.githubusercontent.com/mtkennerly/ludusavi-manifest/master/data/manifest.yaml", F_NONE,
	    "Where the Ludusavi manifest is downloaded from."),
	INT("saves.manifest_max_age_days", saves.manifest_max_age_days, "7", 0, 365, F_NONE,
	    "Download the manifest again when the cached copy is older than this (0: never refresh)."),

	SECTION("gowl", "The gowl compositor (standalone or cmacs --gowl): where game windows go."),
	BOOL("gowl.enabled", gowl.enabled, "true", F_NONE,
	     "Talk to gowl when its socket is there: place launched windows, follow them, float the picker."),
	STR("gowl.socket", gowl.socket, "", F_PATH,
	    "gowl's socket; empty uses $GOWL_SOCKET, then $XDG_RUNTIME_DIR/gowl.sock."),
	INT("gowl.games_tag", gowl.games_tag, "0", 0, 31, F_NONE,
	    "Put game and ROM windows on this tag (1-31); 0 leaves them where they open.\n"
	    "An item's own rule (`librelaunch gowl rule`) wins."),
	BOOL("gowl.fullscreen_games", gowl.fullscreen_games, "false", F_NONE,
	     "Make game and ROM windows full screen when they open."),
	BOOL("gowl.follow", gowl.follow, "true", F_NONE,
	     "View the tag a launched window was put on (focus it)."),
	BOOL("gowl.return_on_exit", gowl.return_on_exit, "true", F_NONE,
	     "When a followed game exits, view again the tags you were on before it started."),
	BOOL("gowl.float_picker", gowl.float_picker, "true", F_NONE,
	     "Float and centre the quick-launch picker (`librelaunch --picker`) instead of tiling it."),

	SECTION("media", "Media servers (Jellyfin, Plex): their movies, shows and albums, played with mpv.\n"
	                 "Servers are added with `librelaunch media server add`, not here."),
	BOOL("media.enabled", media.enabled, "true", F_NONE,
	     "Sync your media servers' libraries and play their items."),
	STR("media.player", media.player, "mpv --force-window=yes", F_SECURITY,
	    "The player command.  mpv reports progress back to the server (resume points,\n"
	    "watched state); any other player still plays, without reporting."),
	LIST("media.player_args", media.player_args, "", F_SECURITY,
	     "Extra arguments added to the player command (\"--fullscreen\", \"--volume=60\")."),
	INT("media.report_seconds", media.report_seconds, "10", 2, 300, F_NONE,
	    "How often playback progress is reported to the server, in seconds (also on pause and seek)."),
	INT("media.watched_percent", media.watched_percent, "90", 50, 100, F_NONE,
	    "How far into a movie, episode or track (percent) counts as watched."),
	INT("media.sync_minutes", media.sync_minutes, "60", 0, 10080, F_NONE,
	    "The primary instance syncs changes from every server this often (0: only when asked).\n"
	    "A full sync, which also drops what a server no longer has, runs once a day."),
	INT("media.continue_minutes", media.continue_minutes, "5", 0, 1440, F_NONE,
	    "How long the \"continue watching\" list is kept before it is read again."),
	LIST("media.disabled", media.disabled, "", F_NONE,
	     "Backends whose servers are not synced (\"jellyfin\", \"plex\"); their items stay playable."),

	SECTION("all_items", "What the \"All items\" view leaves out.  Other views (a provider, a tag, a media\n"
	                     "server or library, a search) still show it.  A media library can also be switched\n"
	                     "out of All items on its own (`librelaunch media library hide SERVER LIBRARY`)."),
	LIST("all_items.hide_kinds", all_items.hide_kinds, "", F_NONE,
	     "Item kinds kept out of All items (app, game, rom, movie, show, album, ...)."),
	LIST("all_items.hide_providers", all_items.hide_providers, "", F_NONE,
	     "Providers whose items are kept out of All items (\"flatpak\", \"jellyfin\", ...)."),
	LIST("all_items.hide_tags", all_items.hide_tags, "", F_NONE,
	     "Items with any of these tags are kept out of All items."),

	SECTION("logging", "Diagnostics."),
	ENUM("logging.level", logging.level, "warning", "error|warning|message|info|debug", F_NONE,
	     "Least severe message printed."),
	STR("logging.file", logging.file, "", F_PATH,
	    "Also append log messages to this file; empty logs to stderr only."),
};

/**
 * launch_config_schema_get_options: (skip)
 * @n_options: (out): the number of rows
 *
 * Returns: (transfer none): the schema rows, sections before their options
 */
const LaunchConfigOption *
launch_config_schema_get_options(
	guint *n_options
){
	g_return_val_if_fail(n_options != NULL, NULL);
	*n_options = G_N_ELEMENTS(options);
	return options;
}

/**
 * launch_config_schema_lookup: (skip)
 * @key: a dotted key
 *
 * Returns: (transfer none) (nullable): the row for @key
 */
const LaunchConfigOption *
launch_config_schema_lookup(
	const gchar *key
){
	guint i;

	if (key == NULL)
		return NULL;
	for (i = 0; i < G_N_ELEMENTS(options); i++)
	{
		if (strcmp(options[i].key, key) == 0)
			return &options[i];
	}
	return NULL;
}

/**
 * launch_config_schema_list_keys:
 *
 * Lists every option key (sections excluded), in schema order.
 *
 * Returns: (transfer full) (array zero-terminated=1): the keys
 */
gchar **
launch_config_schema_list_keys(
	void
){
	GPtrArray *keys;
	guint i;

	keys = g_ptr_array_new();
	for (i = 0; i < G_N_ELEMENTS(options); i++)
	{
		if (options[i].type != LAUNCH_CONFIG_TYPE_SECTION)
			g_ptr_array_add(keys, g_strdup(options[i].key));
	}
	g_ptr_array_add(keys, NULL);
	return (gchar **)g_ptr_array_free(keys, FALSE);
}

/*
 * choice_listed:
 *
 * Whether @text is one of the '|'-separated @choices.
 */
static gboolean
choice_listed(
	const gchar *choices,
	const gchar *text
){
	g_auto(GStrv) parts = NULL;

	parts = g_strsplit(choices, "|", -1);
	return g_strv_contains((const gchar * const *)parts, text);
}

/**
 * launch_config_option_validate: (skip)
 * @option: a schema row
 * @text: a scalar value as text
 * @error: return location for a #GError
 *
 * Checks @text against @option's type, bounds and choices.  Lists are
 * validated element-wise by the caller (any string is a valid element).
 *
 * Returns: %TRUE if @text is acceptable
 */
gboolean
launch_config_option_validate(
	const LaunchConfigOption  *option,
	const gchar               *text,
	GError                   **error
){
	g_return_val_if_fail(option != NULL, FALSE);

	if (text == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG, "\"%s\" has no value", option->key);
		return FALSE;
	}
	switch (option->type)
	{
	case LAUNCH_CONFIG_TYPE_BOOLEAN:
		if (g_strcmp0(text, "true") == 0 || g_strcmp0(text, "false") == 0)
			return TRUE;
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG,
		            "\"%s\" must be true or false, not \"%s\"", option->key, text);
		return FALSE;

	case LAUNCH_CONFIG_TYPE_INT:
		{
			gint64 value;

			if (!g_ascii_string_to_signed(text, 10, option->min, option->max, &value, NULL))
			{
				g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG,
				            "\"%s\" must be a whole number from %d to %d, not \"%s\"", option->key,
				            option->min, option->max, text);
				return FALSE;
			}
			return TRUE;
		}

	case LAUNCH_CONFIG_TYPE_ENUM:
		if (choice_listed(option->choices, text))
			return TRUE;
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG, "\"%s\" must be one of %s, not \"%s\"",
		            option->key, option->choices, text);
		return FALSE;

	case LAUNCH_CONFIG_TYPE_STRING:
	case LAUNCH_CONFIG_TYPE_STRING_LIST:
		/* free text, but never control characters: they would corrupt
		 * the YAML file and anything that prints the value */
		{
			const gchar *p;

			if (!g_utf8_validate(text, -1, NULL))
			{
				g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG, "\"%s\" is not valid UTF-8", option->key);
				return FALSE;
			}
			for (p = text; *p != '\0'; p++)
			{
				if ((guchar)*p < 0x20 && *p != '\t')
				{
					g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG,
					            "\"%s\" contains a control character", option->key);
					return FALSE;
				}
			}
			return TRUE;
		}

	case LAUNCH_CONFIG_TYPE_SECTION:
	default:
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG, "\"%s\" is a section, not a value", option->key);
		return FALSE;
	}
}

/* -- renderers ------------------------------------------------------------- */

/* the number of dots in a key is its nesting depth */
static guint
key_depth(
	const gchar *key
){
	guint depth;

	depth = 0;
	for (; *key != '\0'; key++)
	{
		if (*key == '.')
			depth++;
	}
	return depth;
}

static const gchar *
key_leaf(
	const gchar *key
){
	const gchar *dot;

	dot = strrchr(key, '.');
	return dot != NULL ? dot + 1 : key;
}

/* appends each line of @doc as "<indent>PREFIX line" */
static void
append_doc(
	GString     *out,
	const gchar *indent,
	const gchar *prefix,
	const gchar *doc
){
	g_auto(GStrv) lines = NULL;
	guint i;

	lines = g_strsplit(doc, "\n", -1);
	for (i = 0; lines[i] != NULL; i++)
		g_string_append_printf(out, "%s%s%s\n", indent, prefix, lines[i]);
}

/*
 * yaml_scalar:
 *
 * A default rendered as a YAML scalar: plain when that parses back to the
 * same string, double-quoted otherwise (empty, leading '~', ':' etc.).
 */
static gchar *
yaml_scalar(
	const gchar      *text,
	LaunchConfigType  type
){
	if (type != LAUNCH_CONFIG_TYPE_STRING && type != LAUNCH_CONFIG_TYPE_STRING_LIST)
		return g_strdup(text);
	if (*text == '\0' || strpbrk(text, ":#{}[],&*!|>'\"%@`") != NULL || text[0] == '~' ||
	    text[0] == '-' || g_ascii_isspace(text[0]) || g_ascii_isspace(text[strlen(text) - 1]) ||
	    g_strcmp0(text, "true") == 0 || g_strcmp0(text, "false") == 0 || g_strcmp0(text, "null") == 0)
	{
		g_autofree gchar *escaped = NULL;

		escaped = g_strescape(text, NULL);
		return g_strdup_printf("\"%s\"", escaped);
	}
	return g_strdup(text);
}

/**
 * launch_config_schema_render_yaml:
 *
 * Renders the full default configuration as commented YAML: the text of
 * data/default-config.yaml and of `librelaunch --generate-yaml-config`.
 *
 * Returns: (transfer full): the YAML document
 */
gchar *
launch_config_schema_render_yaml(
	void
){
	GString *out;
	guint i;

	out = g_string_new(NULL);
	g_string_append(out,
		"# librelaunch configuration\n"
		"#\n"
		"# Generated from the option schema (src/config/launch-config-schema.c) by\n"
		"# `make config-files`; `librelaunch --generate-yaml-config` prints it.\n"
		"# Copy it to ~/.config/librelaunch/config.yaml and edit.  Options you leave\n"
		"# out keep their defaults; settings changed in the GTK preferences are\n"
		"# written back to your file with its comments kept.\n"
		"# Reference: docs/configuration/options.org\n");

	for (i = 0; i < G_N_ELEMENTS(options); i++)
	{
		const LaunchConfigOption *opt;
		g_autofree gchar *indent = NULL;

		opt = &options[i];
		indent = g_strnfill(key_depth(opt->key) * 2, ' ');
		if (opt->type == LAUNCH_CONFIG_TYPE_SECTION)
		{
			g_string_append_c(out, '\n');
			append_doc(out, indent, "# ", opt->doc);
			g_string_append_printf(out, "%s%s:\n", indent, key_leaf(opt->key));
			continue;
		}

		/* a blank line between options, none right after a section */
		if (i > 0 && options[i - 1].type != LAUNCH_CONFIG_TYPE_SECTION)
			g_string_append_c(out, '\n');
		append_doc(out, indent, "# ", opt->doc);
		if (opt->type == LAUNCH_CONFIG_TYPE_ENUM)
			g_string_append_printf(out, "%s# one of: %s\n", indent, opt->choices);
		if (opt->type == LAUNCH_CONFIG_TYPE_STRING_LIST)
		{
			g_auto(GStrv) items = NULL;
			guint j;

			if (*opt->default_value == '\0')
			{
				g_string_append_printf(out, "%s%s: []\n", indent, key_leaf(opt->key));
				continue;
			}
			g_string_append_printf(out, "%s%s:\n", indent, key_leaf(opt->key));
			items = g_strsplit(opt->default_value, ",", -1);
			for (j = 0; items[j] != NULL; j++)
			{
				g_autofree gchar *scalar = NULL;

				scalar = yaml_scalar(items[j], opt->type);
				g_string_append_printf(out, "%s  - %s\n", indent, scalar);
			}
			continue;
		}
		{
			g_autofree gchar *scalar = NULL;

			scalar = yaml_scalar(opt->default_value, opt->type);
			g_string_append_printf(out, "%s%s: %s\n", indent, key_leaf(opt->key), scalar);
		}
	}
	return g_string_free(out, FALSE);
}

/* the C member expression of an option: "config->ui.theme" */
static gchar *
c_member(
	const LaunchConfigOption *opt
){
	g_auto(GStrv) parts = NULL;

	/* providers.<name>.<leaf> flattens to providers.<name>_<leaf> */
	parts = g_strsplit(opt->key, ".", -1);
	if (g_strv_length(parts) == 3)
		return g_strdup_printf("config->%s.%s_%s", parts[0], parts[1], parts[2]);
	return g_strdup_printf("config->%s", opt->key);
}

/* the C literal for a default: "text", TRUE/FALSE, 42 */
static gchar *
c_literal(
	const LaunchConfigOption *opt,
	const gchar              *text
){
	g_autofree gchar *escaped = NULL;

	switch (opt->type)
	{
	case LAUNCH_CONFIG_TYPE_BOOLEAN:
		return g_strdup(g_strcmp0(text, "true") == 0 ? "TRUE" : "FALSE");
	case LAUNCH_CONFIG_TYPE_INT:
		return g_strdup(text);
	default:
		escaped = g_strescape(text, NULL);
		return g_strdup_printf("\"%s\"", escaped);
	}
}

/* a C block comment, one doc line per comment line, never nested */
static void
append_c_comment(
	GString     *out,
	const gchar *doc
){
	g_auto(GStrv) lines = NULL;
	guint i;

	lines = g_strsplit(doc, "\n", -1);
	for (i = 0; lines[i] != NULL; i++)
		g_string_append_printf(out, "\t%s %s%s\n", i == 0 ? "/*" : " *", lines[i],
		                       lines[i + 1] == NULL ? " */" : "");
}

/**
 * launch_config_schema_render_c:
 *
 * Renders the C configuration template: data/default-config.c and the
 * output of `librelaunch --generate-c-config`.  Every assignment is
 * commented out, so the template changes nothing until you edit it.
 *
 * Returns: (transfer full): the C source
 */
gchar *
launch_config_schema_render_c(
	void
){
	GString *out;
	guint i;

	out = g_string_new(NULL);
	g_string_append(out,
		"/* config.c - librelaunch C configuration\n"
		" *\n"
		" * Generated from the option schema by `make config-files`;\n"
		" * `librelaunch --generate-c-config` prints it.  Copy it to\n"
		" * ~/.config/librelaunch/config.c: librelaunch compiles it with crispy\n"
		" * (cached until it changes) and calls launch_config_init() after the\n"
		" * YAML file is applied, so whatever you set here wins.  Changes made\n"
		" * here apply to the running process and are never written to YAML.\n"
		" *\n"
		" * This is trusted native code running inside librelaunch.  Extra\n"
		" * compiler flags can be given with a line such as:\n"
		" *   #define CRISPY_PARAMS \"$(pkg-config --cflags --libs libnotify)\"\n"
		" */\n"
		"\n"
		"#include <librelaunch.h>\n"
		"#include <gmodule.h>\n"
		"\n"
		"G_MODULE_EXPORT gboolean\n"
		"launch_config_init(\n"
		"\tLaunchConfig *config\n"
		"){\n");

	for (i = 0; i < G_N_ELEMENTS(options); i++)
	{
		const LaunchConfigOption *opt;
		g_autofree gchar *member = NULL;

		opt = &options[i];
		if (opt->type == LAUNCH_CONFIG_TYPE_SECTION)
		{
			g_string_append_printf(out, "\n\t/* == %s: ", opt->key);
			{
				g_auto(GStrv) lines = g_strsplit(opt->doc, "\n", -1);
				g_string_append(out, lines[0]);
			}
			g_string_append(out, " */\n");
			continue;
		}

		member = c_member(opt);
		append_c_comment(out, opt->doc);
		if (opt->type == LAUNCH_CONFIG_TYPE_STRING_LIST)
		{
			g_auto(GStrv) items = NULL;
			GString *args;
			guint j;

			args = g_string_new(NULL);
			if (*opt->default_value != '\0')
			{
				items = g_strsplit(opt->default_value, ",", -1);
				for (j = 0; items[j] != NULL; j++)
				{
					g_autofree gchar *lit = c_literal(opt, items[j]);
					g_string_append_printf(args, "%s, ", lit);
				}
			}
			g_string_append(args, "NULL");
			g_string_append_printf(out, "\t/* LAUNCH_CONFIG_SET_STRV(%s, %s); */\n", member, args->str);
			g_string_free(args, TRUE);
		}
		else if (opt->type == LAUNCH_CONFIG_TYPE_STRING || opt->type == LAUNCH_CONFIG_TYPE_ENUM)
		{
			g_autofree gchar *lit = c_literal(opt, opt->default_value);
			g_string_append_printf(out, "\t/* LAUNCH_CONFIG_SET_STRING(%s, %s); */\n", member, lit);
		}
		else
		{
			g_autofree gchar *lit = c_literal(opt, opt->default_value);
			g_string_append_printf(out, "\t/* %s = %s; */\n", member, lit);
		}
	}
	g_string_append(out, "\n\treturn TRUE;\n}\n");
	return g_string_free(out, FALSE);
}

/* org has no escape for '|' inside a table cell: describe it in words */
static gchar *
org_cell(
	const gchar *text
){
	g_auto(GStrv) parts = NULL;

	parts = g_strsplit(text, "|", -1);
	return g_strjoinv(", ", parts);
}

/**
 * launch_config_schema_render_org:
 *
 * Renders the options reference, docs/configuration/options.org.
 *
 * Returns: (transfer full): the org document
 */
gchar *
launch_config_schema_render_org(
	void
){
	GString *out;
	guint i;

	out = g_string_new(NULL);
	g_string_append(out,
		"#+title: Configuration options\n"
		"#+description: Every option, generated from the schema\n"
		"\n"
		"Generated from =src/config/launch-config-schema.c= by =make config-files=; do not edit. "
		"See [[file:index.org][configuration]] for how files are found and written.\n");

	for (i = 0; i < G_N_ELEMENTS(options); i++)
	{
		const LaunchConfigOption *opt;
		g_auto(GStrv) lines = NULL;
		g_autofree gchar *doc = NULL;

		opt = &options[i];
		lines = g_strsplit(opt->doc, "\n", -1);
		doc = g_strjoinv(" ", lines);
		if (opt->type == LAUNCH_CONFIG_TYPE_SECTION)
		{
			g_string_append_printf(out, "\n%s =%s=\n%s\n", key_depth(opt->key) == 0 ? "*" : "**",
			                       opt->key, doc);
			continue;
		}
		{
			g_autofree gchar *type = NULL;
			g_autofree gchar *def = NULL;
			GString *notes;

			if (opt->type == LAUNCH_CONFIG_TYPE_ENUM)
			{
				g_autofree gchar *cell = org_cell(opt->choices);
				type = g_strdup_printf("one of: %s", cell);
			}
			else if (opt->type == LAUNCH_CONFIG_TYPE_INT)
				type = g_strdup_printf("integer, %d to %d", opt->min, opt->max);
			else
				type = g_strdup(launch_enum_to_nick(LAUNCH_TYPE_CONFIG_TYPE, opt->type));
			if (opt->type == LAUNCH_CONFIG_TYPE_STRING_LIST)
				def = *opt->default_value == '\0' ? g_strdup("empty list")
				                                  : g_strdup_printf("=%s=", opt->default_value);
			else
				def = *opt->default_value == '\0' ? g_strdup("empty") : g_strdup_printf("=%s=", opt->default_value);

			notes = g_string_new(NULL);
			if (opt->flags & LAUNCH_CONFIG_FLAG_RESTART)
				g_string_append(notes, " Takes effect after a restart.");
			if (opt->flags & LAUNCH_CONFIG_FLAG_SECURITY)
				g_string_append(notes, " Security-relevant: the GTK client asks before changing it.");
			if (opt->flags & LAUNCH_CONFIG_FLAG_PATH)
				g_string_append(notes, " A path; =~/= is expanded.");

			g_string_append_printf(out, "\n- =%s= (%s; default %s) :: %s%s\n", opt->key, type, def, doc,
			                       notes->str);
			g_string_free(notes, TRUE);
		}
	}
	return g_string_free(out, FALSE);
}
