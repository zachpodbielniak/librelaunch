/* config.c - librelaunch C configuration
 *
 * Generated from the option schema by `make config-files`;
 * `librelaunch --generate-c-config` prints it.  Copy it to
 * ~/.config/librelaunch/config.c: librelaunch compiles it with crispy
 * (cached until it changes) and calls launch_config_init() after the
 * YAML file is applied, so whatever you set here wins.  Changes made
 * here apply to the running process and are never written to YAML.
 *
 * This is trusted native code running inside librelaunch.  Extra
 * compiler flags can be given with a line such as:
 *   #define CRISPY_PARAMS "$(pkg-config --cflags --libs libnotify)"
 */

#include <librelaunch.h>
#include <gmodule.h>

G_MODULE_EXPORT gboolean
launch_config_init(
	LaunchConfig *config
){

	/* == ui: How librelaunch looks and which frontend starts by default. */
	/* Frontend run when `librelaunch` gets no verb and no --frontend.
	 * Without a display, gtk falls back to cli. */
	/* LAUNCH_CONFIG_SET_STRING(config->ui.frontend, "gtk"); */
	/* Colour theme: system, light, dark, catppuccin-mocha, catppuccin-latte,
	 * gruvbox-dark, nord, dracula, tokyo-night, or the name of a CSS file in
	 * ~/.config/librelaunch/themes/. */
	/* LAUNCH_CONFIG_SET_STRING(config->ui.theme, "catppuccin-mocha"); */
	/* Library layout: a grid of cover art or a compact list. */
	/* LAUNCH_CONFIG_SET_STRING(config->ui.view, "grid"); */
	/* Width of a cover card in the grid, in pixels (Ctrl+scroll changes it). */
	/* config->ui.card_size = 180; */
	/* Default order of the library. */
	/* LAUNCH_CONFIG_SET_STRING(config->ui.sort, "title"); */
	/* List items you marked hidden. */
	/* config->ui.show_hidden = FALSE; */
	/* Hover lifts, transitions and other motion (also follows the desktop setting). */
	/* config->ui.animations = TRUE; */
	/* Tint the accent colour from the selected item's cover art. */
	/* config->ui.dynamic_accent = TRUE; */
	/* Keep the service (control socket, session tracking) running after the
	 * last window closes. */
	/* config->ui.keep_running = FALSE; */
	/* Interface font family; empty follows the desktop. */
	/* LAUNCH_CONFIG_SET_STRING(config->ui.font, ""); */
	/* Width of the quick-launch picker window (`librelaunch --picker`), in pixels. */
	/* config->ui.picker_width = 640; */
	/* Show the welcome screen (where your games are, media servers, your own
	 * items) at the next start of an empty library; it turns itself off once
	 * seen.  M-x welcome opens it any time. */
	/* config->ui.welcome = TRUE; */
	/* Show what you played last in a row above All items, one click to
	 * launch again. */
	/* config->ui.jump_back_in = TRUE; */

	/* == keys: Keyboard navigation.  Everything also works with the mouse. */
	/* Keybinding profile: doom (SPC leader, evil-style), emacs (C-x / M-x) or vim. */
	/* LAUNCH_CONFIG_SET_STRING(config->keys.profile, "doom"); */
	/* Extra bindings, each "KEYS = command", optionally prefixed with a state:
	 * "C-c p = launch-with-profile", "normal: g l = launch-item".
	 * "KEYS = none" removes a binding. */
	/* LAUNCH_CONFIG_SET_STRV(config->keys.bindings, NULL); */
	/* Show the possible continuations of a pending key sequence. */
	/* config->keys.which_key = TRUE; */

	/* == library: The library database and automatic scanning. */
	/* Path of the library database; empty uses $XDG_DATA_HOME/librelaunch/library.db. */
	/* LAUNCH_CONFIG_SET_STRING(config->library.database, ""); */
	/* Scan every enabled provider when librelaunch starts. */
	/* config->library.scan_on_start = TRUE; */
	/* Rescan when a scanned directory (ROMs, AppImages, Steam libraries) changes. */
	/* config->library.watch = TRUE; */
	/* Fold the same title found by two providers into one item with one profile each. */
	/* config->library.merge_duplicates = TRUE; */

	/* == providers: Where items come from.  Each provider can be turned off. */

	/* == providers.system: Installed applications: desktop entries and $PATH. */
	/* Import applications from desktop entries. */
	/* config->providers.system_enabled = TRUE; */
	/* Also offer bare $PATH executables that have no desktop entry. */
	/* config->providers.system_path_binaries = FALSE; */

	/* == providers.path: Local binaries and scripts you add by hand. */
	/* Allow items that run a local binary or script. */
	/* config->providers.path_enabled = TRUE; */

	/* == providers.appimage: AppImages found in directories (never executed to scan). */
	/* Scan the directories below for AppImages. */
	/* config->providers.appimage_enabled = TRUE; */
	/* Directories scanned for *.AppImage files. */
	/* LAUNCH_CONFIG_SET_STRV(config->providers.appimage_dirs, "~/Applications", "~/.local/bin", NULL); */

	/* == providers.flatpak: Flatpak applications. */
	/* Import installed flatpak applications. */
	/* config->providers.flatpak_enabled = TRUE; */
	/* Include the user installation (~/.local/share/flatpak). */
	/* config->providers.flatpak_user = TRUE; */
	/* Include the system installation (/var/lib/flatpak). */
	/* config->providers.flatpak_system = TRUE; */

	/* == providers.source: Programs built from source with per-profile build options. */
	/* Allow items built from a source tree. */
	/* config->providers.source_enabled = TRUE; */
	/* Where builds go; empty uses $XDG_CACHE_HOME/librelaunch/builds. */
	/* LAUNCH_CONFIG_SET_STRING(config->providers.source_build_dir, ""); */

	/* == providers.steam: The Steam library (read locally; no account or API key). */
	/* Import installed Steam games. */
	/* config->providers.steam_enabled = TRUE; */
	/* Steam's data directory; empty detects ~/.steam/steam, ~/.local/share/Steam
	 * and the flatpak's. */
	/* LAUNCH_CONFIG_SET_STRING(config->providers.steam_root, ""); */

	/* == providers.lutris: The Lutris library. */
	/* Import games installed through Lutris. */
	/* config->providers.lutris_enabled = TRUE; */
	/* Lutris's pga.db; empty detects the native and flatpak locations. */
	/* LAUNCH_CONFIG_SET_STRING(config->providers.lutris_database, ""); */

	/* == providers.emulator: ROMs launched through emulators (systems are configured under emulation). */
	/* Scan ROM directories and launch ROMs through their emulator. */
	/* config->providers.emulator_enabled = TRUE; */

	/* == providers.wine: Windows programs through Wine, Proton or umu-launcher. */
	/* Allow Windows programs with per-item prefixes. */
	/* config->providers.wine_enabled = TRUE; */
	/* Where per-item Wine prefixes live; empty uses $XDG_DATA_HOME/librelaunch/prefixes. */
	/* LAUNCH_CONFIG_SET_STRING(config->providers.wine_prefixes, ""); */
	/* Directories searched for Wine and Proton builds. */
	/* LAUNCH_CONFIG_SET_STRV(config->providers.wine_runner_dirs, "~/.local/share/Steam/compatibilitytools.d", "~/.local/share/lutris/runners/wine", NULL); */
	/* Runner of Windows programs whose profile names none: wine, wine:NAME,
	 * proton, proton:NAME, umu or umu:PROTON (see `librelaunch runners`). */
	/* LAUNCH_CONFIG_SET_STRING(config->providers.wine_default_runner, "wine"); */

	/* == providers.heroic: Epic, GOG and Amazon games installed through the Heroic Games Launcher. */
	/* Import games Heroic installed (and its side-loaded apps). */
	/* config->providers.heroic_enabled = TRUE; */
	/* Heroic's configuration directory; empty finds ~/.config/heroic or the flatpak's. */
	/* LAUNCH_CONFIG_SET_STRING(config->providers.heroic_root, ""); */

	/* == providers.itch: Games installed by the itch.io app. */
	/* Import games the itch app installed. */
	/* config->providers.itch_enabled = TRUE; */
	/* The itch app's butler.db; empty finds ~/.config/itch/db/butler.db or the flatpak's. */
	/* LAUNCH_CONFIG_SET_STRING(config->providers.itch_database, ""); */

	/* == providers.bottles: Programs added to Bottles (Wine environments). */
	/* Import each bottle's programs, launched with bottles-cli. */
	/* config->providers.bottles_enabled = TRUE; */
	/* The directory holding the bottles; empty finds ~/.local/share/bottles/bottles
	 * or the flatpak's. */
	/* LAUNCH_CONFIG_SET_STRING(config->providers.bottles_root, ""); */

	/* == launch: How things are started and tracked. */
	/* Run each launch in its own systemd user scope (stop/kill the whole tree,
	 * accurate playtime).  Falls back to a plain child process without systemd. */
	/* config->launch.systemd_scope = TRUE; */
	/* Keep each session's stdout and stderr in a log file. */
	/* config->launch.capture_output = TRUE; */
	/* Where session logs go; empty uses $XDG_STATE_HOME/librelaunch/logs. */
	/* LAUNCH_CONFIG_SET_STRING(config->launch.log_dir, ""); */
	/* Wrappers added to every new profile, e.g. [gamemode, mangohud]. */
	/* LAUNCH_CONFIG_SET_STRV(config->launch.default_wrappers, NULL); */
	/* Seconds between asking a session to stop (SIGTERM) and killing it. */
	/* config->launch.kill_timeout = 10; */
	/* Follow games started through Steam or Lutris so playtime is recorded. */
	/* config->launch.external_tracking = TRUE; */

	/* == metadata: Descriptions, artwork and links from online sources. */
	/* Use online metadata sources at all. */
	/* config->metadata.enabled = TRUE; */
	/* Fetch metadata and artwork for newly found items automatically. */
	/* config->metadata.auto_fetch = FALSE; */
	/* Sources to ask, in priority order. */
	/* LAUNCH_CONFIG_SET_STRV(config->metadata.sources, "steamgriddb", "steam", "igdb", "screenscraper", "libretro-thumbnails", "appstream", "wikipedia", "protondb", "steam-compat", NULL); */
	/* Preferred language for descriptions. */
	/* LAUNCH_CONFIG_SET_STRING(config->metadata.language, "en"); */

	/* == plugins: Plugins are opt-in: nothing runs unless its id is listed in plugins.enable. */
	/* Master switch for all plugins. */
	/* config->plugins.enabled = TRUE; */
	/* Ids of the plugins you turned on. */
	/* LAUNCH_CONFIG_SET_STRV(config->plugins.enable, NULL); */
	/* Ids never loaded, even when listed in plugins.enable. */
	/* LAUNCH_CONFIG_SET_STRV(config->plugins.disabled, NULL); */
	/* Extra directories searched for plugins (before the standard ones). */
	/* LAUNCH_CONFIG_SET_STRV(config->plugins.dirs, NULL); */
	/* Capabilities granted to sandboxed plugins, each "id:capability"
	 * (network, files, launch, write). */
	/* LAUNCH_CONFIG_SET_STRV(config->plugins.grants, NULL); */
	/* Instruction budget of one Lua plugin call. */
	/* config->plugins.lua_max_instructions = 10000000; */
	/* Memory cap of one Lua plugin, in MiB. */
	/* config->plugins.lua_max_memory_mb = 64; */
	/* Step budget of one Tallow plugin call. */
	/* config->plugins.tallow_max_steps = 10000000; */
	/* Memory cap of one Tallow plugin, in MiB. */
	/* config->plugins.tallow_max_memory_mb = 64; */

	/* == control: The local control socket used by librelaunchctl and the CLI. */
	/* Serve $XDG_RUNTIME_DIR/librelaunch/control.sock (same user only). */
	/* config->control.enabled = TRUE; */
	/* An instance name; adds $XDG_RUNTIME_DIR/librelaunch/NAME.sock for librelaunchctl -i NAME. */
	/* LAUNCH_CONFIG_SET_STRING(config->control.name, ""); */

	/* == emulation: Emulator systems for the emulator provider. */
	/* Directories with one folder per system (snes, gba, psx, n64, ...); ROMs
	 * inside become items launched through that system's emulator. */
	/* LAUNCH_CONFIG_SET_STRV(config->emulation.rom_dirs, "~/ROMs", NULL); */
	/* "SYSTEM = COMMAND" overrides or additions; {rom} is the ROM's path and
	 * {core:NAME} a RetroArch core: "snes = bsnes {rom}",
	 * "gba = retroarch -L {core:mgba} {rom}".  Optionally "SYSTEM [EXT,EXT] = ...". */
	/* LAUNCH_CONFIG_SET_STRV(config->emulation.systems, NULL); */
	/* Where RetroArch cores ({core:NAME}) are looked up. */
	/* LAUNCH_CONFIG_SET_STRV(config->emulation.cores_dirs, "~/.config/retroarch/cores", "~/.var/app/org.libretro.RetroArch/config/retroarch/cores", "/usr/lib64/libretro", "/usr/lib/libretro", NULL); */
	/* The RetroArch command used by the built-in presets
	 * ("flatpak run org.libretro.RetroArch" for the flatpak). */
	/* LAUNCH_CONFIG_SET_STRING(config->emulation.retroarch, "retroarch"); */

	/* == gamepad: Game controllers in the window (couch mode). */
	/* Read game controllers (evdev) while the window is focused; buttons run
	 * commands, so the library works from the couch. */
	/* config->gamepad.enabled = TRUE; */
	/* Extra button bindings, each "BUTTON = command": "west = tag-item".
	 * Buttons: south east north west l1 r1 l2 r2 select start mode thumbl thumbr
	 * dpad-up dpad-down dpad-left dpad-right.  "BUTTON = none" removes one. */
	/* LAUNCH_CONFIG_SET_STRV(config->gamepad.bindings, NULL); */
	/* How far (percent) a stick must move to count as a direction. */
	/* config->gamepad.deadzone = 50; */
	/* Start the window in couch mode: full screen, large covers, a button legend. */
	/* config->gamepad.couch_mode = FALSE; */

	/* == saves: Save-game backups: where games keep their saves comes from the Ludusavi manifest. */
	/* Back up and restore save games. */
	/* config->saves.enabled = TRUE; */
	/* Where backups are kept; empty uses $XDG_DATA_HOME/librelaunch/saves. */
	/* LAUNCH_CONFIG_SET_STRING(config->saves.dir, ""); */
	/* Archive format of new backups (restoring reads any of them). */
	/* LAUNCH_CONFIG_SET_STRING(config->saves.format, "tar.zst"); */
	/* Compression level (0 is the format's default; zstd goes to 22, gzip/xz/bzip2/zip to 9). */
	/* config->saves.compression_level = 0; */
	/* Backups kept per item; older ones are deleted.  0 keeps every backup. */
	/* config->saves.keep = 10; */
	/* Back up an item's saves automatically when it exits, before it starts, or both. */
	/* LAUNCH_CONFIG_SET_STRING(config->saves.auto_backup, "after-exit"); */
	/* The routine: every this many hours the running instance (GTK or --daemon) backs up
	 * every item whose saves changed.  0 turns it off. */
	/* config->saves.interval_hours = 24; */
	/* Skip automatic and scheduled backups when the save files are the same as in the last one. */
	/* config->saves.only_changed = TRUE; */
	/* Also back up files the manifest marks as configuration, not only saves. */
	/* config->saves.include_config = FALSE; */
	/* A local Ludusavi manifest to use; empty downloads saves.manifest_url and keeps it cached. */
	/* LAUNCH_CONFIG_SET_STRING(config->saves.manifest, ""); */
	/* Where the Ludusavi manifest is downloaded from. */
	/* LAUNCH_CONFIG_SET_STRING(config->saves.manifest_url, "https://raw.githubusercontent.com/mtkennerly/ludusavi-manifest/master/data/manifest.yaml"); */
	/* Download the manifest again when the cached copy is older than this (0: never refresh). */
	/* config->saves.manifest_max_age_days = 7; */

	/* == gowl: The gowl compositor (standalone or cmacs --gowl): where game windows go. */
	/* Talk to gowl when its socket is there: place launched windows, follow them, float the picker. */
	/* config->gowl.enabled = TRUE; */
	/* gowl's socket; empty uses $GOWL_SOCKET, then $XDG_RUNTIME_DIR/gowl.sock. */
	/* LAUNCH_CONFIG_SET_STRING(config->gowl.socket, ""); */
	/* Put game and ROM windows on this tag (1-31); 0 leaves them where they open.
	 * An item's own rule (`librelaunch gowl rule`) wins. */
	/* config->gowl.games_tag = 0; */
	/* Make game and ROM windows full screen when they open. */
	/* config->gowl.fullscreen_games = FALSE; */
	/* View the tag a launched window was put on (focus it). */
	/* config->gowl.follow = TRUE; */
	/* When a followed game exits, view again the tags you were on before it started. */
	/* config->gowl.return_on_exit = TRUE; */
	/* Float and centre the quick-launch picker (`librelaunch --picker`) instead of tiling it. */
	/* config->gowl.float_picker = TRUE; */

	/* == media: Media servers (Jellyfin, Plex): their movies, shows and albums, played with mpv. */
	/* Sync your media servers' libraries and play their items. */
	/* config->media.enabled = TRUE; */
	/* The player command.  mpv reports progress back to the server (resume points,
	 * watched state); any other player still plays, without reporting. */
	/* LAUNCH_CONFIG_SET_STRING(config->media.player, "mpv --force-window=yes"); */
	/* Extra arguments added to the player command ("--fullscreen", "--volume=60"). */
	/* LAUNCH_CONFIG_SET_STRV(config->media.player_args, NULL); */
	/* How often playback progress is reported to the server, in seconds (also on pause and seek). */
	/* config->media.report_seconds = 10; */
	/* How far into a movie, episode or track (percent) counts as watched. */
	/* config->media.watched_percent = 90; */
	/* The primary instance syncs changes from every server this often (0: only when asked).
	 * A full sync, which also drops what a server no longer has, runs once a day. */
	/* config->media.sync_minutes = 60; */
	/* How long the "continue watching" list is kept before it is read again. */
	/* config->media.continue_minutes = 5; */
	/* Backends whose servers are not synced ("jellyfin", "plex"); their items stay playable. */
	/* LAUNCH_CONFIG_SET_STRV(config->media.disabled, NULL); */

	/* == all_items: What the "All items" view leaves out.  Other views (a provider, a tag, a media */
	/* Item kinds kept out of All items (app, game, rom, movie, show, album, ...). */
	/* LAUNCH_CONFIG_SET_STRV(config->all_items.hide_kinds, NULL); */
	/* Providers whose items are kept out of All items ("flatpak", "jellyfin", ...). */
	/* LAUNCH_CONFIG_SET_STRV(config->all_items.hide_providers, NULL); */
	/* Items with any of these tags are kept out of All items. */
	/* LAUNCH_CONFIG_SET_STRV(config->all_items.hide_tags, NULL); */

	/* == logging: Diagnostics. */
	/* Least severe message printed. */
	/* LAUNCH_CONFIG_SET_STRING(config->logging.level, "warning"); */
	/* Also append log messages to this file; empty logs to stderr only. */
	/* LAUNCH_CONFIG_SET_STRING(config->logging.file, ""); */

	return TRUE;
}
