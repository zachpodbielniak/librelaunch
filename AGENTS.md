# AGENTS.md - librelaunch

Guide for agents and contributors working on librelaunch: a library-first app and game launcher for GLib/GObject, written in gnu89 C, licensed AGPL-3.0-or-later. Nearly everything lives in `librelaunch-1.0` (GIR namespace `Launch-1.0`); the `librelaunch` binary draws it with GTK4/libadwaita, as a CLI that plays well with fzf, or runs it headless as a daemon. `librelaunchctl` controls a running instance over its control socket and serves MCP. Deeper material lives in `docs/` (org-mode); the entry point is `docs/index.org`. This file is the only markdown in the repository; there is no `CLAUDE.md`.

## Library first

- Every decision lives in `src/` (the library). `clients/` holds presentation only: GTK widgets, CLI formatting, the daemon's loop. A new feature lands in the library with a headless test first, then gets a frontend.
- One write, one owner: records (items, profiles, tags, notes, links, metadata, artwork, collections) are written only through `LaunchLibrary` (`src/store/`); operations (launch, stop, scan, fetch metadata) only through `LaunchService` (`src/core/`). A GTK button, a CLI verb, a control-socket method, an MCP tool, a keymap command and a plugin hook all call the same function; none of them may bypass its validation, transaction or signal.
- `clients/` includes only `<librelaunch.h>` and its toolkit. It never includes or calls a vendored dependency (liblql, orm-glib, yaml-glib, crispy, tallow). `src/` never includes GTK or libadwaita. `make layering-check` enforces both, and a `GTK=0` build is part of the release gate.
- `librelaunchctl` links no librelaunch code at all: it speaks the control protocol (`docs/control/protocol.org`) over the socket, so it builds on a machine without GTK, SQLite or LQL headers.
- The `librelaunch` binary links librelaunch and every `deps/` library **statically** (from the `.a` archives, no rpath). `librelaunch-1.0.so` is still built for GI, the tests and other consumers. `tests/test-main.c` checks this with `ldd`.

## Build and test

- Build: `make` (deps, library, both binaries, GIR). `make help` lists every target with its description.
- Fedora build packages: `gcc make pkgconf-pkg-config glib2-devel json-glib-devel libsoup3-devel sqlite-devel libyaml-devel gobject-introspection-devel gtk4-devel libadwaita-devel luajit-devel libffi-devel`; optional `libsecret-devel`. On Immutablue these go into the image build; never install packages on the host as part of a change.
- `make tests` builds **and runs** every `tests/test-*.c` in a private HOME/XDG/TMPDIR/XDG_RUNTIME_DIR with `G_DEBUG=fatal-criticals` and a memory cap, then checks that every binary ran. Tests are hermetic: no network, no display, no session bus, no real Steam/Lutris/flatpak state.
- `make layering-check`, `make docs-check` (every public header is mentioned under `docs/`), `make gir gi-check`, `make check-submodules`.
- `make release-check` runs the full release gate in order (see Versioning). Never race `make -j clean all`.
- Zero warnings, everywhere: `make clean all`, `make tests`, the ASan build and `g-ir-scanner --warn-error`. Fix the code; never add `-Wno-*`, a pragma, or a cast that hides a type mismatch. Unused callback parameters are `(void)param;`.

### GUI runs are headless, always: `xvfb-run` only

- Every graphical run made while developing or testing (smoke tests, screenshots, poking at a widget) goes through `xvfb-run`, e.g. `xvfb-run -a -s '-screen 0 1920x1080x24' build/release/librelaunch`. Never open a window on the developer's live display, Wayland session or compositor.
- `make gui-smoke` and `make screenshots` do this for you with a fixture library in a scratch HOME. `LAUNCH_SCREENSHOT=/path.png` renders the window to a PNG and quits; `LAUNCH_SCREENSHOT_PAGE` picks the page (`grid`, `list`, `detail`, `minibuffer`, `whichkey`, `prefs`, `mx`; the picker is shot with `--picker`) and `LAUNCH_SCREENSHOT_SIZE=WxH` the size.
- When GUI work changes what the user sees, render screenshots and show them to the user; committed images live in `docs/images/`.

## Layout

```text
src/            librelaunch-1.0 (umbrella header src/librelaunch.h)
  core/         LaunchApp (composition root), LaunchService, error/version/enums
  frontend/     LaunchFrontend (abstract) + registry/selection
  config/       LaunchConfig (public struct), field table, schema, crispy config.c
  model/ boxed/ items, profiles, sessions; LaunchCommand and other boxed values
  interfaces/   LaunchImporter, LaunchInfoProvider, LaunchPluginRuntime, ...
  provider/     LaunchProvider (abstract) + system, path, appimage, flatpak, steam, ...
  launch/       command builder, wrappers, runner (systemd scopes), tracker
  store/        orm-glib engine + migrations, LaunchLibrary (GListModel)
  keys/ theme/  keymaps (doom/emacs/vim), commands, minibuffer; CSS palettes
  lql/ plugin/ control/   LQL sources; plugin runtimes; control socket server/client
  media/        LaunchMediaManager, LaunchMediaBackend (Jellyfin, Plex), the mpv bridge
  saves/ gowl/  save-game backups; the gowl compositor integration
clients/        main.c + gtk/ cli/ daemon/ (presentation only)
tools/          librelaunchctl/, launch-genconfig.c
data/           default-config.yaml (generated), default-config.c, themes/, plugins/
deps/           git submodules pinned to tags (yaml-glib orm-glib libre-query-language crispy tallow mcp-glib)
tests/          GTest suites (tests/test-*.c), fixtures/, gi/
docs/           org-mode documentation, by topic
```

## Configuration rules

- The schema (`src/config/launch-config-schema.c`, the field table) is the single source of truth for every option: key, type, default, bounds, choices, flags, documentation. `data/default-config.yaml`, `data/default-config.c` and `docs/configuration/options.org` are generated from it by `make config-files`; never hand-edit them. The `/config/no-drift` test fails when they disagree with the schema.
- An option is added in one place (a schema row plus its `LaunchConfig` struct member) and regenerated. New struct members are appended so compiled `config.c` files keep working.
- Writes from the UI go through `launch_config_set_*()`, which validate against the schema, preserve comments and unknown keys, write atomically to the user's file (never `/etc`) and refuse to overwrite a file changed underneath.
- Secrets (metadata API keys, media-server tokens) are never config options. They come from libsecret, the environment or `secrets.yaml` (mode 0600). Media-server tokens are `media-<server id>`; servers themselves live in the library database, not the configuration.
- `config.c` is trusted local code compiled with crispy; a compile or load failure warns and keeps the YAML result.

## Code style

- C: `gnu89`, compiled with `gcc` only. Declarations at the top of a block.
- Indent with **TAB**, displayed 4 wide. Never spaces for indentation.
- Function definitions:

  ```c
  LaunchFrontend *
  launch_frontend_registry_select(
  	LaunchFrontendRegistry  *self,
  	const gchar             *explicit_name,
  	GError                 **error
  ){
  	g_autofree gchar *wanted = NULL;

  	/* logic */
  }
  ```

  Return type on its own line, name on the next, one parameter per line, `){` closing the parameter list.
- Comments are `/* ... */` only, never `//`. Explain the logic; for longer functions, comment each logical chunk.
- Every public symbol carries a GObject-Introspection doc comment with full annotations (`(transfer ...)`, `(nullable)`, `(out)`, `(optional)`, `(array ...)`, `(element-type ...)`). The scanner runs with `--warn-all --warn-error`. New public lists of objects are returned as `GListModel`.
- Every file starts with an SPDX header: the copyright line plus `SPDX-License-Identifier: AGPL-3.0-or-later`.
- Prefixes: functions `launch_*`, types `Launch*`, macros `LAUNCH_*`. No camelCase.
- Headers: one umbrella header `librelaunch.h`. Every other public header starts with `#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)` / `#error`. A new public header is added to `librelaunch.h`, to `PUBLIC_HEADERS` in the `Makefile`, and mentioned under `docs/` (`make docs-check`).
- Prefer `g_autoptr()` / `g_autofree` and `g_steal_pointer()` for ownership.
- Choose contracts deliberately: final GObjects for concrete leaves (`LaunchItem`, `LaunchService`), derivable/abstract types for real specialization points (`LaunchFrontend`, `LaunchProvider`), GInterfaces for behaviour shared by unrelated types (`LaunchImporter`, `LaunchInfoProvider`, `LaunchPluginRuntime`), boxed types for values (`LaunchCommand`, `LaunchScanResult`), signals for observable events.
- **Abstract wrappers never report success for a missing vfunc.** Optional vfuncs have documented defaults; required ones fail loudly. New `GError`-returning wrappers report a missing vfunc as `LAUNCH_ERROR_NOT_SUPPORTED`.
- **Enums are append-only.** Values and nicks of `LaunchError` and every other public enum cross the control socket and the database; never reorder, renumber, rename or remove one.
- `g_return_if_fail()` / `g_return_val_if_fail()` are for programmer errors only, never for untrusted data (they abort the test run under `G_DEBUG=fatal-criticals`).
- New public functions that can fail on input take `GError **error` last.
- A `GPtrArray` returned with an element free function is annotated `(transfer container)`, never `(transfer full)`: unreffing the array frees the elements, and pygobject double-frees a `(transfer full)` one. Lists of objects are `GListModel`s.
- A method of a type that implements `GListModel` must not be called `get_item`, `get_n_items` or `get_item_type`: bindings would shadow the interface (hence `launch_library_get_item_by_id()`).

## Security

- Files written by other programs (Steam manifests, Lutris databases, desktop files, AppImages, ROM folders) and anything fetched from the network are untrusted input: bounded reads, validated types, no shell interpolation. Commands are built as argv vectors and never passed through `sh -c` unless the user wrote a shell command themselves.
- Scanning never executes what it scans: AppImage icons are read with `unsquashfs` at the squashfs offset, not by running the AppImage.
- The control socket lives in `$XDG_RUNTIME_DIR/librelaunch/` (directory 0700, socket 0600) and closes connections from other users (`SO_PEERCRED`). It is local-only.
- Plugins are opt-in (`plugins.enable` is empty by default). Lua and Tallow plugins run sandboxed with step and memory limits and per-capability grants; crispy plugins and `config.c` are trusted native code and are documented as such.
- Build hardening flags in `config.mk` are never removed.
- Media-server tokens never reach a command line, a log, the database or a control-socket answer: mpv gets them in a 0600 option file (`--include`), deleted when playback ends; the CLI reads secrets from stdin only. A new media backend keeps tokens out of image and stream URLs (headers), so the art cache key does not hold one.

## Media backends

- A new kind of media server is one `src/media/launch-media-<name>.c` implementing `LaunchMediaBackend`, added in `launch_media_manager_new()` (or by a plugin), plus its fake in `tests/media-fakes.h` and tests in `tests/test-media.c`. Do not add per-backend code to the clients, the CLI or the control methods: they work through the manager.
- Backends are called from worker threads with a copy of the server record: no mutable state, no library access. Anything touching the library runs in the manager on the main context.
- A media item's command is the player and a `librelaunch-media:` placeholder; resolving streams belongs in the launch hook, never in `build_command` (previews must not ask a server).

## Versioning

The version lives in `config.mk` (`VERSION_MAJOR`, `VERSION_MINOR`, `VERSION_MICRO`) and every release on master carries an annotated tag `v<MAJOR>.<MINOR>.<MICRO>` (e.g. `v0.2.0`) on the commit that sets it. `v0.0.1` is the baseline: the scaffold.

- **Micro** (+1): every change landing on master that changes what is built: bug fixes, patches, small features, new options or tools, polish (`fix`, `perf`, small `feat`, `refactor`). Changes that touch only docs, tests or tooling (`docs`, `test`, `ci`, `chore`) do not bump; they ride with the next release.
- **Minor** (+1, micro back to 0): a major feature (a new subsystem, a new provider family, a new frontend, a new plugin runtime), or anything that breaks compatibility: a control-protocol method or member, a config key, the C API or ABI of `librelaunch-1.0`, the GIR API, CLI verbs and output, the plugin API or manifest.
- **Major**: never bumped without asking the user first.
- The library soname and GIR namespace (`Launch-1.0`) are separate and change only with an incompatible API generation.

One bump per landing, the highest kind it contains: a run of commits that lands together bumps once (minor if any is a major feature, else micro).

- **Every landing is released at once.** Each landing on master that changes the build bumps, is tagged and is pushed immediately with its tag (once the repository has a remote); nothing that changes the build waits on master untagged. Tag only after `make release-check` passes with zero warnings (`make clean all`, `make tests`, `make DEBUG=1 ASAN=1 clean all tests`, `make GTK=0 lib`, `make layering-check`, `make docs-check`, and `make gui-smoke` when the GTK client is built); a fix a later run needs lands as its own micro.
- **Working in a worktree** (the usual case): branch work happens under `./trees/<topic>` (`git worktree add trees/<topic> -b <type>/<topic>`). When merging, bump in the merge commit itself (`git merge --no-ff --no-commit`), so the tag marks the merge and the branch never carries a version:

  ```bash
  git merge --no-ff --no-commit feat/steam-importer
  $EDITOR config.mk                        # bump VERSION_MINOR or VERSION_MICRO
  make release-check
  git commit                               # the message names the new version
  git tag -a v0.8.0 -m 'v0.8.0'
  git push origin master v0.8.0
  ```

- **Working directly on master**: bump `config.mk` in the change's own commit, or for a run of commits in the last one, then tag that commit and push it with the tag.
- Tag only a commit whose `config.mk` matches the tag, after its build and tests pass; never move or delete a pushed tag; a broken release is fixed by the next micro.
- **Dependencies are pinned to tags.** Each `deps/` submodule is bumped deliberately to a tagged upstream (`build(deps): orm-glib vX.Y.Z -- why`), and the suite runs against the new pin before the bump lands. A change needed in a dependency lands there first, tagged, and is then pinned; never patch a submodule in place.
- A version bump is always pushed with its tag. Anything else still waits for the user to ask.

## Workflow

- Conventional Commits with a scope: `feat(provider): ...`, `fix(gtk): ...`, `docs(control): ...`, `build(deps): ...`. `!` after the type for a breaking change.
- Docs are updated in the same change as the code, in org-mode under `docs/`, one paragraph per line (no hard wraps).
- Prefer reversible actions (`trash` over `rm`). Never force-push master.

## GTK4 and libadwaita

The GTK frontend is `clients/gtk/` (details in `docs/clients/gtk.org`). The library grid and lists are `GtkGridView`/`GtkListView`s bound to `LaunchLibrary` (a `GListModel`); keep them model-backed views, never a box of every row. These pitfalls are carried over from the sibling GTK clients:
- The `xvfb-run` wrapper gives the command a private `XDG_RUNTIME_DIR`, so a GTK instance under it serves a different control socket than your shell sees: export `LAUNCH_CONTROL_SOCKET` to one path for every process when testing the control socket by hand.

### Theming

- **Three display-wide CSS providers, each created once and reloaded in place** (`gtk_css_provider_load_from_string()` on the existing provider): `structure` (`GTK_STYLE_PROVIDER_PRIORITY_APPLICATION`), `palette` (the theme's `@define-color` lines, `PRIORITY_APPLICATION + 1`) and `user` (`~/.config/librelaunch/style.css`, `PRIORITY_USER`). Adding a fresh provider per theme change leaves styles stuck after the first switch.
- The colour scheme follows the theme's variant through `AdwStyleManager`. The `system` theme emits no palette CSS so libadwaita's own colours apply.
- Structural CSS references named colours only (libadwaita names plus `launch_*`), never hex, so every palette applies to librelaunch's own widgets.

### Widgets that do not do what they look like they do

- **`AdwActionRow` is not activatable** unless an `activatable-widget` (a different widget) is set; drive lists from `::row-selected`.
- `AdwSwitchRow`, `AdwSpinRow` and `AdwComboRow` derive from `AdwActionRow`; `AdwEntryRow` and `AdwExpanderRow` do not.
- `AdwPreferencesGroup` cannot enumerate its rows; keep your own `GPtrArray`.
- A `GtkListBox` in a popover fires `::row-selected` the moment it opens. Context menus are plain `GtkButton`s.
- A popover parented to a leaf widget is one of its children; unparent it from `::destroy` (dispose) and hold it with `g_object_add_weak_pointer()`.
- A `GtkScrolledWindow` scrolls whatever takes keyboard focus into view; a list's origin is its first row. Park focus deliberately across rebuilds.

### Layout and drawing

- A wrapping `GtkLabel` reports the unwrapped string as its natural width; use `GTK_POLICY_NEVER` horizontally and clamp with `AdwClamp`.
- A size request is a floor, not a cap. Use an overlay child for something that must cost no width.
- `GtkPicture` takes its natural size from its paintable: decode cover art at card size, never a 4K hero image into a 200px card.
- GTK4 lays out from the frame clock, not the idle queue; a `GtkWidgetPaintable` must exist before the frame that fills it (the screenshot path waits on a timeout for this reason).
- GTK objects belong to the UI thread. Async completions check the selected item id and a view generation before applying, and never capture a raw widget pointer that can outlive the widget.

### Styling

- Emit no CSS rule at all for an appearance option left empty; `font-family: ;` is invalid and GTK drops the whole block.
- Untrusted text (titles, descriptions from metadata sources) never reaches Pango markup unescaped.
- Badges at caption size are bold so their strokes survive grayscale antialiasing.
