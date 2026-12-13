# Makefile - librelaunch: an app and game launcher (librelaunch-1.0 + binaries)
#
# Copyright (C) 2026 Zach Podbielniak
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# `make` builds deps, librelaunch-1.0, `librelaunch` and `librelaunchctl`;
# `make tests` builds and runs the hermetic suite; `make help` lists every
# target.

include config.mk

GIT_SHA := $(shell git rev-parse --short HEAD 2>/dev/null || echo unknown)$(shell \
             git diff --quiet HEAD 2>/dev/null || echo -dirty)

# -- librelaunch-1.0 sources (all logic lives here) -------------------------
LIB_SOURCES = \
	src/core/launch-error.c \
	src/core/launch-version.c \
	src/core/launch-enums.c \
	src/core/launch-app.c \
	src/core/launch-health.c \
	src/core/launch-log.c \
	src/core/launch-desktop-entry.c \
	src/input/launch-gamepad.c \
	src/saves/launch-save-manifest.c \
	src/saves/launch-save-paths.c \
	src/saves/launch-save-archive.c \
	src/saves/launch-saves.c \
	src/gowl/launch-gowl.c \
	src/media/launch-media-types.c \
	src/media/launch-media-backend.c \
	src/media/launch-media-http.c \
	src/media/launch-media-jellyfin.c \
	src/media/launch-media-plex.c \
	src/media/launch-media-player.c \
	src/media/launch-media-manager.c \
	src/config/launch-config-schema.c \
	src/config/launch-config.c \
	src/config/launch-config-c.c \
	src/config/launch-crispy.c \
	src/model/launch-item.c \
	src/model/launch-profile.c \
	src/model/launch-records.c \
	src/store/launch-store.c \
	src/store/launch-library.c \
	src/store/launch-library-records.c \
	src/store/launch-library-saves.c \
	src/store/launch-library-media.c \
	src/store/launch-library-picks.c \
	src/store/launch-library-stats.c \
	src/store/launch-library-transfer.c \
	src/launch/launch-command.c \
	src/launch/launch-session.c \
	src/interfaces/launch-importer.c \
	src/provider/launch-provider.c \
	src/provider/launch-provider-registry.c \
	src/provider/launch-provider-desktop.c \
	src/provider/launch-provider-appimage.c \
	src/provider/launch-vdf.c \
	src/provider/launch-provider-steam.c \
	src/provider/launch-provider-lutris.c \
	src/provider/launch-provider-emulator.c \
	src/provider/launch-provider-wine.c \
	src/provider/launch-provider-source.c \
	src/provider/launch-provider-heroic.c \
	src/provider/launch-provider-itch.c \
	src/provider/launch-provider-bottles.c \
	src/provider/launch-provider-media.c \
	src/launch/launch-process.c \
	src/launch/launch-runner.c \
	src/core/launch-service.c \
	src/lql/launch-query.c \
	src/keys/launch-keymap.c \
	src/keys/launch-commands.c \
	src/theme/launch-theme.c \
	src/info/launch-secrets.c \
	src/info/launch-http.c \
	src/info/launch-art-cache.c \
	src/info/launch-info-provider.c \
	src/info/launch-info-steam.c \
	src/info/launch-info-steamgriddb.c \
	src/info/launch-info-igdb.c \
	src/info/launch-info-screenscraper.c \
	src/info/launch-info-libretro.c \
	src/info/launch-info-appstream.c \
	src/info/launch-info-wikipedia.c \
	src/info/launch-info-compat.c \
	src/info/launch-metadata.c \
	src/plugin/launch-plugin.c \
	src/plugin/launch-plugin-runtime.c \
	src/plugin/launch-plugin-host.c \
	src/plugin/launch-lua-runtime.c \
	src/plugin/launch-suet-runtime.c \
	src/plugin/launch-native-runtime.c \
	src/plugin/launch-script-provider.c \
	src/plugin/launch-plugin-manager.c \
	src/control/launch-json.c \
	src/control/launch-control-server.c \
	src/control/launch-control-methods.c \
	src/control/launch-control-client.c \
	src/control/launch-control-provider.c \
	src/frontend/launch-frontend.c \
	src/frontend/launch-frontend-registry.c

PUBLIC_HEADERS = \
	src/librelaunch.h \
	src/core/launch-types.h \
	src/core/launch-version.h \
	src/core/launch-error.h \
	src/core/launch-enums.h \
	src/gowl/launch-gowl.h \
	src/saves/launch-saves.h \
	src/media/launch-media-types.h \
	src/media/launch-media-backend.h \
	src/media/launch-media-manager.h \
	src/input/launch-gamepad.h \
	src/core/launch-desktop-entry.h \
	src/core/launch-log.h \
	src/core/launch-app.h \
	src/config/launch-config-schema.h \
	src/config/launch-config.h \
	src/model/launch-item.h \
	src/model/launch-profile.h \
	src/model/launch-records.h \
	src/store/launch-library.h \
	src/launch/launch-command.h \
	src/launch/launch-session.h \
	src/interfaces/launch-importer.h \
	src/provider/launch-provider.h \
	src/provider/launch-provider-registry.h \
	src/provider/launch-vdf.h \
	src/launch/launch-process.h \
	src/launch/launch-runner.h \
	src/provider/launch-builtin-providers.h \
	src/core/launch-service.h \
	src/core/launch-health.h \
	src/lql/launch-query.h \
	src/keys/launch-keymap.h \
	src/keys/launch-commands.h \
	src/theme/launch-theme.h \
	src/info/launch-secrets.h \
	src/info/launch-art-cache.h \
	src/info/launch-info-provider.h \
	src/info/launch-compat.h \
	src/info/launch-metadata.h \
	src/plugin/launch-plugin.h \
	src/plugin/launch-plugin-runtime.h \
	src/plugin/launch-plugin-manager.h \
	src/control/launch-json.h \
	src/control/launch-control-server.h \
	src/control/launch-control-client.h \
	src/control/launch-control-provider.h \
	src/frontend/launch-frontend.h \
	src/frontend/launch-frontend-registry.h

GENERATED_HEADERS = $(OUTDIR)/launch-version-generated.h $(OUTDIR)/launch-default-config.h \
                    $(OUTDIR)/launch-crispy-flags.h $(OUTDIR)/launch-tallow-host.h

# -- frontends (presentation only) ------------------------------------------
CLIENT_SOURCES = clients/main.c \
	$(wildcard clients/cli/*.c) \
	$(wildcard clients/daemon/*.c) \
	$(wildcard clients/tui/*.c) \
	$(if $(filter 1,$(GTK)),$(wildcard clients/gtk/*.c))

# -- librelaunchctl (control-socket client; no librelaunch library) ---------
CTL_SOURCES  = $(wildcard tools/librelaunchctl/*.c)
CTL_CFLAGS   = $(CFLAGS_BASE) $(CFLAGS_OPT) $(CFLAGS_SAN) $(LIB_PKG_CFLAGS) \
               -isystem $(MCP_GLIB_DIR)/src -isystem $(MCP_GLIB_DIR)/build \
               -DG_LOG_DOMAIN=\"LaunchCtl\" -DGLIB_VERSION_MIN_REQUIRED=GLIB_VERSION_2_80 -I$(OUTDIR) \
               -DLAUNCH_CTL_VERSION=\"$(VERSION)\"

LIB_OBJECTS    = $(patsubst src/%.c,$(OBJDIR)/lib/%.o,$(LIB_SOURCES))
CLIENT_OBJECTS = $(patsubst clients/%.c,$(OBJDIR)/clients/%.o,$(CLIENT_SOURCES))

# main.c registers only the frontends whose sources are built
CLIENT_ALL_CFLAGS += $(if $(wildcard clients/cli/*.c),-DLAUNCH_HAVE_CLI_FRONTEND=1) \
                     $(if $(wildcard clients/daemon/*.c),-DLAUNCH_HAVE_DAEMON_FRONTEND=1) \
                     $(if $(wildcard clients/tui/*.c),-DLAUNCH_HAVE_TUI_FRONTEND=1) \
                     $(if $(and $(filter 1,$(GTK)),$(wildcard clients/gtk/*.c)),-DLAUNCH_HAVE_GTK_FRONTEND=1)
CTL_OBJECTS    = $(patsubst tools/librelaunchctl/%.c,$(OBJDIR)/ctl/%.o,$(CTL_SOURCES))
TEST_SOURCES   = $(wildcard tests/test-*.c)
TEST_BINS      = $(patsubst tests/%.c,$(OUTDIR)/tests/%,$(TEST_SOURCES))

DEP_LIBS = $(YAML_GLIB_LIB) $(ORM_GLIB_LIB) $(LQL_LIB) $(CRISPY_LIB) \
           $(if $(filter 1,$(SUET)),$(TALLOW_SUET_LIB) $(TALLOW_RT_LIB))

.DEFAULT_GOAL := all

ifneq ($(filter clean clean-all,$(MAKECMDGOALS)),)
ifneq ($(filter-out clean clean-all clean-deps,$(MAKECMDGOALS)),)
.NOTPARALLEL:
endif
endif

.PHONY: all  ## Build deps, librelaunch-1.0 (static, shared, .pc, GIR), librelaunch and librelaunchctl
all: check-deps $(LIB_STATIC) $(LIB_SHARED) $(PC_FILE) $(BIN_TARGET) $(if $(CTL_SOURCES),$(CTL_TARGET)) \
     $(if $(filter 1,$(GIR)),$(TYPELIB_FILE))

.PHONY: lib  ## Build librelaunch-1.0 only (static, shared, .pc)
lib: check-deps $(LIB_STATIC) $(LIB_SHARED) $(PC_FILE)

# -- generated headers ------------------------------------------------------
$(OUTDIR)/launch-version-generated.h: config.mk $(BUILD_FLAGS_STAMP) | $(OBJ_DIRS_STAMP)
	@printf '%s\n' '/* Generated from config.mk -- do not edit. */' \
		'#define LAUNCH_MAJOR_VERSION ($(VERSION_MAJOR))' \
		'#define LAUNCH_MINOR_VERSION ($(VERSION_MINOR))' \
		'#define LAUNCH_MICRO_VERSION ($(VERSION_MICRO))' \
		'#define LAUNCH_VERSION_STRING "$(VERSION)"' \
		'#define LAUNCH_API_VERSION_STRING "$(API_VERSION)"' \
		'#define LAUNCH_GIT_SHA "$(GIT_SHA)"' > $@.tmp
	@if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv -f $@.tmp $@; fi

# data/default-config.yaml and data/default-config.c embedded as C strings:
# the binary carries its own defaults and --generate-yaml-config /
# --generate-c-config print exactly these files.
# Include paths a C file needs beyond GLib to include <librelaunch.h>
# (the public headers use json-glib): handed to crispy for config.c.
$(OUTDIR)/launch-crispy-flags.h: config.mk $(BUILD_FLAGS_STAMP) | $(OBJ_DIRS_STAMP)
	@printf '%s\n' '/* Generated by the Makefile -- do not edit. */' \
		'#define LAUNCH_PUBLIC_DEP_CFLAGS "$(shell pkg-config --cflags json-glib-1.0 2>/dev/null)"' > $@.tmp
	@if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv -f $@.tmp $@; fi

# src/plugin/launch-tallow-host.tlw, the `launch` module a Tallow plugin
# imports, embedded as a C string: an installed library needs no file for it.
$(OUTDIR)/launch-tallow-host.h: src/plugin/launch-tallow-host.tlw | $(OBJ_DIRS_STAMP)
	@echo '/* Generated from $< -- do not edit. */' > $@.tmp
	@echo 'static const gchar launch_tallow_host_source[] =' >> $@.tmp
	@sed 's/\\/\\\\/g; s/"/\\"/g; s/^/"/; s/$$/\\n"/' $< >> $@.tmp
	@echo ';' >> $@.tmp
	@mv -f $@.tmp $@

$(OUTDIR)/launch-default-config.h: data/default-config.yaml data/default-config.c | $(OBJ_DIRS_STAMP)
	@echo '/* Generated from data/default-config.{yaml,c} -- do not edit. */' > $@.tmp
	@echo 'static const gchar launch_default_config_yaml[] =' >> $@.tmp
	@sed 's/\\/\\\\/g; s/"/\\"/g; s/^/"/; s/$$/\\n"/' data/default-config.yaml >> $@.tmp
	@echo ';' >> $@.tmp
	@echo 'static const gchar launch_default_config_c[] =' >> $@.tmp
	@sed 's/\\/\\\\/g; s/"/\\"/g; s/^/"/; s/$$/\\n"/' data/default-config.c >> $@.tmp
	@echo ';' >> $@.tmp
	@mv -f $@.tmp $@

# launch-genconfig renders the generated files from the schema alone, so
# it links only the schema's objects (it must build before those files
# exist).
GENCONFIG_OBJECTS = $(OBJDIR)/lib/config/launch-config-schema.o $(OBJDIR)/lib/core/launch-enums.o \
                    $(OBJDIR)/lib/core/launch-error.o
$(GENCONFIG): tools/launch-genconfig.c $(GENCONFIG_OBJECTS) | $(OBJ_DIRS_STAMP)
	$(CC) $(LIB_CFLAGS) -o $@ $^ $(LIB_PKG_LIBS)

.PHONY: config-files  ## Regenerate data/default-config.{yaml,c} and docs/configuration/options.org from the schema
config-files: $(GENCONFIG)
	$(GENCONFIG) --yaml data/default-config.yaml --c data/default-config.c --org docs/configuration/options.org

# -- dependencies -----------------------------------------------------------
.PHONY: check-deps  ## Name any missing package or submodule instead of failing obscurely
check-deps:
	@missing=""; for p in $(LIB_PKG_DEPS); do pkg-config --exists $$p || missing="$$missing $$p"; done; \
	if [ -n "$$missing" ]; then echo "librelaunch: missing pkg-config packages:$$missing" >&2; \
		echo "librelaunch: docs/getting-started/building.org lists the Fedora package names" >&2; exit 1; fi
	@for d in $(YAML_GLIB_DIR) $(ORM_GLIB_DIR) $(LQL_DIR) $(CRISPY_DIR) $(MCP_GLIB_DIR) $(TALLOW_DIR); do \
		test -f $$d/Makefile || { echo "librelaunch: $$d missing; run: git submodule update --init" >&2; exit 1; }; done

# The dependency sub-makes always run (FORCE): they are incremental, so an
# up-to-date dependency is a no-op and a submodule bump is rebuilt instead
# of linking a stale archive.
$(YAML_GLIB_LIB): FORCE
	$(MAKE) --no-print-directory -C $(YAML_GLIB_DIR) $(DEP_MAKEFLAGS) lib

$(ORM_GLIB_LIB): FORCE
	$(MAKE) --no-print-directory -C $(ORM_GLIB_DIR) $(ORM_GLIB_MAKEFLAGS) lib

# liblql builds against our yaml-glib, so that sub-make goes first: two
# sub-makes in one yaml-glib tree at once would race.
$(LQL_LIB): FORCE | $(YAML_GLIB_LIB)
	$(MAKE) --no-print-directory -C $(LQL_DIR) $(LQL_MAKEFLAGS) static

$(CRISPY_LIB): FORCE
	$(MAKE) --no-print-directory -C $(CRISPY_DIR) DEBUG=0 lib

$(MCP_GLIB_LIB): FORCE
	$(MAKE) --no-print-directory -C $(MCP_GLIB_DIR) DEBUG=0 all

$(TALLOW_SUET_LIB) $(TALLOW_RT_LIB) &: FORCE
	$(MAKE) --no-print-directory -C $(TALLOW_DIR) $(DEP_MAKEFLAGS) $(TALLOW_SUBMAKE) runtime suet

.PHONY: deps  ## Build the vendored dependencies
deps: $(DEP_LIBS) $(MCP_GLIB_LIB)

# -- librelaunch-1.0 --------------------------------------------------------
$(LIB_STATIC): $(LIB_OBJECTS)
	@rm -f $@
	$(AR) rcs $@ $^

# The dependency archives are linked in privately (--exclude-libs) so they
# never clash with a consumer's own copy.  The Tallow runtime is the
# exception: suet looks its symbols up at run time, so they stay exported.
$(LIB_SHARED): $(LIB_OBJECTS) $(DEP_LIBS)
	$(CC) -shared -Wl,-soname,$(LIB_SONAME) \
		-Wl,--exclude-libs,libyaml-glib-1.0.a:liblql-1.0.a:liborm-glib-$(ORM_GLIB_API).a:libcrispy.a \
		-o $@ $(LIB_OBJECTS) -Wl,--start-group $(YAML_GLIB_LIB) $(LQL_LIB) $(ORM_GLIB_LIB) $(CRISPY_LIB) \
		$(TALLOW_LINK) -Wl,--end-group $(LIB_LDFLAGS)
	@ln -sf $(notdir $@) $(OUTDIR)/$(LIB_SONAME)
	@ln -sf $(LIB_SONAME) $(OUTDIR)/$(LIB_BASENAME).so

$(PC_FILE): librelaunch.pc.in config.mk | $(OBJ_DIRS_STAMP)
	sed -e 's|@PREFIX@|$(PREFIX)|' -e 's|@LIBDIR@|$(LIBDIR)|' -e 's|@INCLUDEDIR@|$(INCLUDEDIR)|' \
	    -e 's|@VERSION@|$(VERSION)|' -e 's|@API_VERSION@|$(API_VERSION)|' $< > $@

# -- the binaries -----------------------------------------------------------
#
# Self-contained: librelaunch and deps/ from their static archives, only
# system libraries shared (config.mk, "The binary is self-contained").
$(BIN_TARGET): $(CLIENT_OBJECTS) $(LIB_STATIC) $(DEP_LIBS)
	$(CC) -o $@ $(CLIENT_OBJECTS) $(LDFLAGS_SAN) $(HARDEN_LDFLAGS) -pie \
		$(BIN_STATIC_LIBS) $(LIB_PKG_LIBS) $(OPT_LIBS) $(CLIENT_LIBS) -ldl -lm

$(CTL_TARGET): $(CTL_OBJECTS) $(MCP_GLIB_LIB)
	$(CC) -o $@ $(CTL_OBJECTS) $(LDFLAGS_SAN) $(HARDEN_LDFLAGS) -pie $(MCP_GLIB_LIB) \
		$(shell pkg-config --libs glib-2.0 gobject-2.0 gio-2.0 gio-unix-2.0 json-glib-1.0 libsoup-3.0 2>/dev/null) -lm

.PHONY: ctl  ## Build librelaunchctl only (no GTK, SQLite or LQL needed)
ctl: $(CTL_TARGET)

# -- introspection ----------------------------------------------------------
$(GIR_FILE): $(LIB_SHARED) $(PUBLIC_HEADERS) $(LIB_SOURCES)
	LD_LIBRARY_PATH=$(OUTDIR) $(GIR_SCANNER) --quiet --warn-all --warn-error \
		--namespace=$(GIR_NAMESPACE) --nsversion=$(API_VERSION) \
		--identifier-prefix=Launch --symbol-prefix=launch \
		--library=relaunch-$(API_VERSION) --library-path=$(OUTDIR) \
		--include=GLib-2.0 --include=GObject-2.0 --include=Gio-2.0 --include=Json-1.0 \
		--pkg=glib-2.0 --pkg=gobject-2.0 --pkg=gio-2.0 --pkg=gio-unix-2.0 --pkg=json-glib-1.0 \
		--c-include=librelaunch.h -DLAUNCH_COMPILATION \
		-Isrc -I$(OUTDIR) $(subst -isystem ,-I,$(DEP_INCLUDES)) \
		--output=$@ $(PUBLIC_HEADERS) $(LIB_SOURCES)

$(TYPELIB_FILE): $(GIR_FILE)
	$(GIR_COMPILER) --output=$@ $<

.PHONY: gir  ## Build Launch-1.0.gir and .typelib
gir: $(TYPELIB_FILE)

GI_HOME = $(OUTDIR)/gi-home
.PHONY: gi-check  ## Exercise Launch-1.0.typelib from python3-gobject (no display)
gi-check: $(TYPELIB_FILE)
	@test -n "$(OUTDIR)" && rm -rf "$(GI_HOME)" && mkdir -p "$(GI_HOME)/config"
	env -u DISPLAY -u WAYLAND_DISPLAY HOME=$(abspath $(GI_HOME)) XDG_CONFIG_HOME=$(abspath $(GI_HOME))/config \
		XDG_DATA_HOME=$(abspath $(GI_HOME))/data XDG_CACHE_HOME=$(abspath $(GI_HOME))/cache \
		GI_TYPELIB_PATH=$(CURDIR)/$(OUTDIR) LD_LIBRARY_PATH=$(CURDIR)/$(OUTDIR) \
		python3 -I tests/gi/gi-smoke.py

# -- tests ------------------------------------------------------------------
#
# Builds AND runs every tests/test-*.c in a private HOME/XDG/TMPDIR (no
# display, no session bus, no network), then checks every binary ran.
# Each binary runs under an address-space cap (TEST_MEMORY_LIMIT, KiB;
# 0 = none); ASan reserves terabytes of address space, so it runs uncapped.
ifeq ($(ASAN),1)
TEST_MEMORY_LIMIT ?= 0
else
TEST_MEMORY_LIMIT ?= 4194304
endif

.PHONY: tests test  ## Build and run the hermetic test suite (test is an alias)
tests test: $(TEST_BINS)
	@ran=0; failed=0; \
	for t in $(TEST_BINS); do \
		sandbox=$$(mktemp -d "$${TMPDIR:-/tmp}/librelaunch-test.XXXXXX"); \
		mkdir -p "$$sandbox/home" "$$sandbox/tmp" "$$sandbox/run"; chmod 700 "$$sandbox/run"; \
		if ( if [ "$(TEST_MEMORY_LIMIT)" != 0 ]; then ulimit -v $(TEST_MEMORY_LIMIT); fi; \
		     exec env -i PATH="$$PATH" HOME="$$sandbox/home" TMPDIR="$$sandbox/tmp" \
			XDG_CONFIG_HOME="$$sandbox/home/.config" XDG_DATA_HOME="$$sandbox/home/.local/share" \
			XDG_CACHE_HOME="$$sandbox/home/.cache" XDG_STATE_HOME="$$sandbox/home/.local/state" \
			XDG_CONFIG_DIRS="$$sandbox/etc-xdg" XDG_DATA_DIRS="$$sandbox/usr-share" \
			XDG_RUNTIME_DIR="$$sandbox/run" G_DEBUG=fatal-criticals \
			LAUNCH_TEST_SRCDIR="$(CURDIR)" LAUNCH_TEST_BIN="$(CURDIR)/$(BIN_TARGET)" \
			LAUNCH_TEST_CTL="$(CURDIR)/$(CTL_TARGET)" $$t ); then :; else failed=$$((failed + 1)); echo "FAIL: $$t"; fi; \
		ran=$$((ran + 1)); rm -rf "$$sandbox"; \
	done; \
	expected=$(words $(TEST_BINS)); \
	if [ $$ran -ne $$expected ]; then echo "tests: only $$ran of $$expected binaries ran" >&2; exit 1; fi; \
	if [ $$failed -ne 0 ]; then echo "tests: $$failed of $$ran binaries failed" >&2; exit 1; fi; \
	echo "tests: all $$ran binaries passed"

.PHONY: test-integration  ## Opt-in: a real systemd scope launch, librelaunchctl watch, MCP handshake
test-integration: $(BIN_TARGET) $(CTL_TARGET)
	@tests/integration/run.sh $(BIN_TARGET) $(CTL_TARGET)

# Each run gets a fresh directory under the build tree (make clean removes them).
.PHONY: emacs-check  ## Byte-compile librelaunch.el (warnings are errors) and run its ERT tests
emacs-check: $(BIN_TARGET)
	@if ! command -v emacs >/dev/null; then echo "emacs-check: skipped: no emacs"; exit 0; fi; \
	mkdir -p $(OUTDIR)/emacs-check; \
	work=$$(mktemp -d "$(CURDIR)/$(OUTDIR)/emacs-check/run.XXXXXX"); \
	mkdir -p "$$work/home" "$$work/run"; chmod 700 "$$work/run"; \
	cp clients/emacs/librelaunch.el "$$work/"; \
	emacs -Q --batch --eval '(setq byte-compile-error-on-warn t)' -f batch-byte-compile "$$work/librelaunch.el" || exit 1; \
	env -i PATH="$$PATH" HOME="$$work/home" XDG_CONFIG_HOME="$$work/home/.config" \
		XDG_DATA_HOME="$$work/home/.local/share" XDG_CACHE_HOME="$$work/home/.cache" \
		XDG_STATE_HOME="$$work/home/.local/state" XDG_RUNTIME_DIR="$$work/run" \
		LAUNCH_CONTROL_SOCKET="$$work/run/control.sock" LAUNCH_TEST_BIN="$(CURDIR)/$(BIN_TARGET)" \
		emacs -Q --batch -L "$$work" -L clients/emacs/test -l librelaunch-test -f ert-run-tests-batch-and-exit

# Tests that drive the real binaries need them built first.
$(OUTDIR)/tests/test-main: $(BIN_TARGET)
$(OUTDIR)/tests/test-cli: $(BIN_TARGET)
$(OUTDIR)/tests/test-tui: $(BIN_TARGET)
$(OUTDIR)/tests/test-ctl: $(BIN_TARGET) $(CTL_TARGET)
$(OUTDIR)/tests/test-control: $(BIN_TARGET)
$(OUTDIR)/tests/test-media: $(OUTDIR)/tests/fake-mpv
$(OUTDIR)/tests/test-media-clients: $(BIN_TARGET)

# The test media servers around a command, for the screenshot demo.
$(OUTDIR)/tests/fake-media-server: tests/helpers/fake-media-server.c tests/media-fakes.h tests/launch-test-util.h \
		$(LIB_SHARED) $(BUILD_FLAGS_STAMP) $(GENERATED_HEADERS) | $(OBJ_DIRS_STAMP)
	$(CC) $(CLIENT_ALL_CFLAGS) -Itests $< -o $@ -Wl,-rpath,'$$ORIGIN/..' -Wl,-rpath-link,$(OUTDIR) -L$(OUTDIR) \
		-l:$(LIB_SONAME) $(LIB_PKG_LIBS) $(LDFLAGS_SAN)

# A stand-in for mpv speaking its JSON IPC (tests/helpers/fake-mpv.c).
$(OUTDIR)/tests/fake-mpv: tests/helpers/fake-mpv.c $(BUILD_FLAGS_STAMP) | $(OBJ_DIRS_STAMP)
	$(CC) $(CFLAGS_BASE) $(CFLAGS_OPT) $(CFLAGS_SAN) $(LIB_PKG_CFLAGS) $< -o $@ \
		$(shell pkg-config --libs gio-2.0 gio-unix-2.0) $(LDFLAGS_SAN)

# -- checks -----------------------------------------------------------------
.PHONY: layering-check  ## Fail if clients/ reaches past <librelaunch.h> or src/ uses a toolkit
layering-check:
	@bad=0; \
	if grep -rnE '#include *[<"](lql\.h|lql-|orm\.h|orm-|yaml-glib|yaml-|crispy|tallow|mcp-)' clients/ $(PUBLIC_HEADERS); then \
		echo "layering-check: clients/ and public headers must not include a vendored dependency" >&2; bad=1; fi; \
	if grep -rnE '(^|[^a-z_])(lql|orm|yaml|crispy|tallow_suet)_[a-z_]+ *\(' clients/; then \
		echo "layering-check: clients/ must not call a vendored dependency; add it to librelaunch" >&2; bad=1; fi; \
	if grep -rnE '#include *<(gtk|adwaita)' src/; then \
		echo "layering-check: src/ (librelaunch) must not include a toolkit header" >&2; bad=1; fi; \
	if grep -rn 'LAUNCH_COMPILATION' clients/ $(or $(wildcard tools/librelaunchctl),/dev/null); then \
		echo "layering-check: clients/ must not define LAUNCH_COMPILATION" >&2; bad=1; fi; \
	if grep -rnE '#include *[<"](librelaunch|core/launch|gtk|adwaita|lql|orm)' $(or $(wildcard tools/librelaunchctl),/dev/null); then \
		echo "layering-check: librelaunchctl talks to the socket only; it links no librelaunch" >&2; bad=1; fi; \
	if [ $$bad -eq 0 ]; then echo "layering-check: ok"; fi; exit $$bad

.PHONY: docs-check  ## Fail if a public header is not mentioned anywhere in docs/
docs-check:
	@bad=0; for h in $(PUBLIC_HEADERS); do b=$$(basename $$h); \
		grep -rqF "$$b" docs || { echo "docs-check: $$b is not documented in docs/" >&2; bad=1; }; done; \
	exit $$bad

.PHONY: check-submodules  ## Warn when a submodule is not at the recorded commit
check-submodules:
	@git submodule status | awk '/^[+-]/ { print "warning: submodule " $$2 " is not at the recorded commit" }'

# The release gate from AGENTS.md (Versioning), in order; never `-j clean all`.
.PHONY: release-check  ## Run the full release gate (clean build, tests, ASan, layering, docs)
release-check:
	$(MAKE) clean
	$(MAKE) all
	$(MAKE) tests
	$(MAKE) DEBUG=1 ASAN=1 clean
	$(MAKE) DEBUG=1 ASAN=1 all
	$(MAKE) DEBUG=1 ASAN=1 tests
	$(MAKE) GTK=0 lib
	$(MAKE) layering-check
	$(MAKE) docs-check
	$(if $(and $(filter 1,$(GTK)),$(wildcard clients/gtk/*.c)),$(MAKE) gui-smoke)
	$(MAKE) emacs-check

# -- screenshots and GUI smoke tests: headless only -----------------------
#
# Every GUI run goes through xvfb-run on a private display, with a scratch
# HOME holding a demo library (tools/launch-demo-library.sh): never the
# developer's display or library.
XVFB_RUN   ?= xvfb-run
SHOT_SIZE  ?= 1600x1000
SHOT_HOME   = $(abspath $(OUTDIR)/screenshot-home)
SHOT_ENV    = env HOME=$(SHOT_HOME) XDG_CONFIG_HOME=$(SHOT_HOME)/.config XDG_DATA_HOME=$(SHOT_HOME)/.local/share \
              XDG_CACHE_HOME=$(SHOT_HOME)/.cache XDG_STATE_HOME=$(SHOT_HOME)/.local/state LAUNCH_CONFIG= LAUNCH_C_CONFIG= \
              XDG_RUNTIME_DIR=$(SHOT_HOME)/run GOWL_SOCKET=$(SHOT_HOME)/no-gowl.sock
SHOT_DIR   ?= docs/images

.PHONY: demo-library  ## Build a scratch demo library under build/ (used by screenshots)
demo-library: $(BIN_TARGET)
	@test -n "$(OUTDIR)" && rm -rf "$(SHOT_HOME)" && mkdir -p "$(SHOT_HOME)/themes" "$(SHOT_HOME)/run"
	@# its own runtime directory: never your running instance's control socket
	@chmod 700 "$(SHOT_HOME)/run"
	$(SHOT_ENV) tools/launch-demo-library.sh $(abspath $(BIN_TARGET)) $(SHOT_HOME)
	@for t in catppuccin-mocha catppuccin-latte gruvbox-dark nord dracula tokyo-night; do \
		printf 'ui:\n  theme: %s\n' "$$t" > "$(SHOT_HOME)/themes/$$t.yaml"; done

# shoot NAME PAGE THEME [extra args]
# (each shot gets a fresh copy of its theme's config: a shot that changes
# a setting, like the list view, must not leak into the next one)
define shoot
	cp $(SHOT_HOME)/themes/$(3).yaml $(SHOT_HOME)/shot.yaml
	$(XVFB_RUN) -a --size $(SHOT_SIZE) $(SHOT_ENV) LAUNCH_SCREENSHOT=$(abspath $(SHOT_DIR))/$(1).png \
		LAUNCH_SCREENSHOT_PAGE=$(2) LAUNCH_SCREENSHOT_SIZE=$(SHOT_SIZE) \
		$(abspath $(BIN_TARGET)) --no-c-config --config $(SHOT_HOME)/shot.yaml $(4) --frontend gtk
endef

# The media pages: the demo library plus the test suite's fake servers
# (tests/helpers/fake-media-server, loopback only, invented titles), in a
# home inside the demo home (demo-library starts it afresh).
MEDIA_SHOT_PORT ?= 47826
SHOT_MEDIA_HOME  = $(SHOT_HOME)/media
# (no session bus and a private runtime dir: the demo tokens go to a 0600
# file in the scratch home, never to your keyring)
SHOT_MEDIA_ENV   = env -u DBUS_SESSION_BUS_ADDRESS HOME=$(SHOT_MEDIA_HOME) XDG_CONFIG_HOME=$(SHOT_MEDIA_HOME)/.config \
                   XDG_DATA_HOME=$(SHOT_MEDIA_HOME)/.local/share XDG_CACHE_HOME=$(SHOT_MEDIA_HOME)/.cache \
                   XDG_STATE_HOME=$(SHOT_MEDIA_HOME)/.local/state XDG_RUNTIME_DIR=$(SHOT_MEDIA_HOME)/run \
                   LAUNCH_CONFIG= LAUNCH_C_CONFIG= GOWL_SOCKET=$(SHOT_HOME)/no-gowl.sock \
                   FAKE_MEDIA_PORT=$(MEDIA_SHOT_PORT) FAKE_MEDIA_NO_IMAGES=1 GIO_USE_PROXY_RESOLVER=dummy
FAKE_MEDIA       = $(abspath $(OUTDIR)/tests/fake-media-server)

.PHONY: demo-media  ## Add the fake media servers to a copy of the demo library (used by screenshots)
demo-media: demo-library $(OUTDIR)/tests/fake-media-server
	@mkdir -p $(SHOT_MEDIA_HOME)/.local/share $(SHOT_MEDIA_HOME)/.config $(SHOT_MEDIA_HOME)/run
	@chmod 700 $(SHOT_MEDIA_HOME)/run
	cp -a $(SHOT_HOME)/.local/share/librelaunch $(SHOT_MEDIA_HOME)/.local/share/
	$(SHOT_MEDIA_ENV) $(FAKE_MEDIA) tools/launch-demo-media.sh $(abspath $(BIN_TARGET)) $(SHOT_MEDIA_HOME)

# shoot_media NAME PAGE: a page of the media demo, with the fakes running
define shoot_media
	cp $(SHOT_HOME)/themes/catppuccin-mocha.yaml $(SHOT_MEDIA_HOME)/shot.yaml
	$(SHOT_MEDIA_ENV) $(FAKE_MEDIA) $(XVFB_RUN) -a --size $(SHOT_SIZE) env LAUNCH_SCREENSHOT=$(abspath $(SHOT_DIR))/$(1).png \
		LAUNCH_SCREENSHOT_PAGE=$(2) LAUNCH_SCREENSHOT_SIZE=$(SHOT_SIZE) \
		$(abspath $(BIN_TARGET)) --no-c-config --config $(SHOT_MEDIA_HOME)/shot.yaml --frontend gtk
endef

.PHONY: screenshots  ## Render docs/images/*.png from a demo library on a headless display (xvfb-run)
screenshots: demo-library demo-media
	@mkdir -p $(SHOT_DIR)
	$(call shoot,grid,grid,catppuccin-mocha)
	$(call shoot,detail,detail,catppuccin-mocha)
	$(call shoot,list,list,catppuccin-mocha)
	$(call shoot,whichkey,whichkey,catppuccin-mocha)
	$(call shoot,minibuffer,minibuffer,catppuccin-mocha)
	$(call shoot,prefs,prefs,catppuccin-mocha)
	$(call shoot,profile-editor,profile-editor,catppuccin-mocha)
	$(call shoot,lql,lql,catppuccin-mocha)
	$(call shoot,couch,couch,catppuccin-mocha)
	$(call shoot,saves,saves,catppuccin-mocha)
	$(call shoot,add-item,add-item,catppuccin-mocha)
	$(call shoot,health,health,catppuccin-mocha)
	$(call shoot,stats,stats,catppuccin-mocha)
	$(call shoot,art-picker,art-picker,catppuccin-mocha)
	$(call shoot,welcome,welcome,catppuccin-mocha)
	$(call shoot_media,media,media)
	$(call shoot_media,media-servers,media-servers)
	$(call shoot_media,continue,continue)
	$(call shoot_media,media-libraries,media-libraries)
	$(call shoot,theme-nord,grid,nord)
	$(call shoot,theme-gruvbox,grid,gruvbox-dark)
	$(call shoot,theme-latte,grid,catppuccin-latte)
	$(call shoot,theme-tokyo-night,detail,tokyo-night)
	$(XVFB_RUN) -a --size 900x700 $(SHOT_ENV) LAUNCH_SCREENSHOT=$(abspath $(SHOT_DIR))/picker.png \
		LAUNCH_SCREENSHOT_SIZE=640x520 $(abspath $(BIN_TARGET)) --no-c-config \
		--config $(SHOT_HOME)/themes/catppuccin-mocha.yaml --picker

.PHONY: gui-smoke  ## Render the main pages headless (xvfb-run) and check the PNGs are real images
gui-smoke: demo-library demo-media
	@mkdir -p $(OUTDIR)/gui-smoke
	@$(MAKE) --no-print-directory SHOT_DIR=$(OUTDIR)/gui-smoke screenshots-only
	@for f in grid detail list whichkey minibuffer prefs profile-editor lql couch saves add-item edit-item item-menu health stats art-picker welcome media media-servers continue media-libraries toggle-view; do \
		p="$(OUTDIR)/gui-smoke/$$f.png"; \
		test -s "$$p" || { echo "gui-smoke: $$p was not written" >&2; exit 1; }; \
		head -c 8 "$$p" | od -An -tx1 | grep -q '89 50 4e 47' || { echo "gui-smoke: $$p is not a PNG" >&2; exit 1; }; \
		w=$$(od -An -tu1 -j16 -N4 "$$p" | awk '{ print $$1 * 16777216 + $$2 * 65536 + $$3 * 256 + $$4 }'); \
		test "$$w" -eq "$(firstword $(subst x, ,$(SHOT_SIZE)))" || { \
			echo "gui-smoke: $$p is $$w pixels wide, not $(SHOT_SIZE): something sets a minimum width" >&2; exit 1; }; \
	done; echo "gui-smoke: all pages rendered at $(SHOT_SIZE)"

.PHONY: screenshots-only
screenshots-only:
	@mkdir -p $(SHOT_DIR)
	$(call shoot,grid,grid,catppuccin-mocha)
	$(call shoot,detail,detail,catppuccin-mocha)
	$(call shoot,list,list,catppuccin-mocha)
	$(call shoot,whichkey,whichkey,catppuccin-mocha)
	$(call shoot,minibuffer,minibuffer,catppuccin-mocha)
	$(call shoot,prefs,prefs,catppuccin-mocha)
	$(call shoot,profile-editor,profile-editor,catppuccin-mocha)
	$(call shoot,lql,lql,catppuccin-mocha)
	$(call shoot,couch,couch,catppuccin-mocha)
	$(call shoot,saves,saves,catppuccin-mocha)
	$(call shoot,add-item,add-item,catppuccin-mocha)
	$(call shoot,health,health,catppuccin-mocha)
	$(call shoot,stats,stats,catppuccin-mocha)
	$(call shoot,art-picker,art-picker,catppuccin-mocha)
	$(call shoot,welcome,welcome,catppuccin-mocha)
	$(call shoot,item-menu,item-menu,catppuccin-mocha)
	$(call shoot,edit-item,edit-item,catppuccin-mocha)
	$(call shoot_media,media,media)
	$(call shoot_media,media-servers,media-servers)
	$(call shoot_media,continue,continue)
	$(call shoot_media,media-libraries,media-libraries)
	$(call shoot,toggle-view,toggle-view,catppuccin-mocha)

.PHONY: version  ## Print the version from config.mk
version:
	@echo $(VERSION)

.PHONY: run  ## Build and run librelaunch (ARGS="list") -- GUI runs only under xvfb-run when testing
run: all
	$(BIN_TARGET) $(ARGS)

# -- install ----------------------------------------------------------------
.PHONY: install  ## Install binaries, librelaunch-1.0, headers, .pc, GIR and data under PREFIX
install: all
	install -d $(DESTDIR)$(BINDIR) $(DESTDIR)$(LIBDIR) $(DESTDIR)$(PKGCONFIGDIR) \
		$(DESTDIR)$(INCLUDEDIR)/librelaunch-$(API_VERSION) $(DESTDIR)$(DATADIR)/librelaunch
	install -m 0755 $(BIN_TARGET) $(DESTDIR)$(BINDIR)/
	$(if $(CTL_SOURCES),install -m 0755 $(CTL_TARGET) $(DESTDIR)$(BINDIR)/)
	install -m 0644 $(LIB_STATIC) $(DESTDIR)$(LIBDIR)/
	install -m 0755 $(LIB_SHARED) $(DESTDIR)$(LIBDIR)/
	ln -sf $(notdir $(LIB_SHARED)) $(DESTDIR)$(LIBDIR)/$(LIB_SONAME)
	ln -sf $(LIB_SONAME) $(DESTDIR)$(LIBDIR)/$(LIB_BASENAME).so
	install -m 0644 $(PC_FILE) $(DESTDIR)$(PKGCONFIGDIR)/
	for h in $(PUBLIC_HEADERS); do d=$$(dirname $${h#src/}); \
		install -d $(DESTDIR)$(INCLUDEDIR)/librelaunch-$(API_VERSION)/$$d; \
		install -m 0644 $$h $(DESTDIR)$(INCLUDEDIR)/librelaunch-$(API_VERSION)/$$d/; done
	install -m 0644 $(OUTDIR)/launch-version-generated.h $(DESTDIR)$(INCLUDEDIR)/librelaunch-$(API_VERSION)/
	if [ -d data/themes ]; then install -d $(DESTDIR)$(DATADIR)/librelaunch/themes; \
		install -m 0644 data/themes/*.css $(DESTDIR)$(DATADIR)/librelaunch/themes/; fi
	install -d $(DESTDIR)$(MANDIR)/man1 $(DESTDIR)$(SYSTEMD_USER_DIR)
	# the example plugins (found, never loaded until enabled) and Tallow's std library
	for p in data/plugins/examples/*/; do n=$$(basename $$p); install -d $(DESTDIR)$(DATADIR)/librelaunch/plugins/$$n; \
		install -m 0644 $$p* $(DESTDIR)$(DATADIR)/librelaunch/plugins/$$n/; done
	if [ -d $(TALLOW_DIR)/std ]; then cd $(TALLOW_DIR)/std && find . -name '*.tlw' \
		-exec install -D -m 0644 {} $(DESTDIR)$(DATADIR)/librelaunch/tallow-std/{} \; ; fi
	install -m 0644 data/librelaunchctl.1 $(DESTDIR)$(MANDIR)/man1/
	install -D -m 0644 clients/emacs/librelaunch.el $(DESTDIR)$(DATADIR)/emacs/site-lisp/librelaunch.el
	install -D -m 0644 data/org.librelaunch.Launcher.desktop $(DESTDIR)$(DATADIR)/applications/org.librelaunch.Launcher.desktop
	install -D -m 0644 data/logo-$(ICON_SIZE).png $(DESTDIR)$(DATADIR)/$(ICON_SUBDIR)/$(APP_ID).png
	sed 's|@BINDIR@|$(BINDIR)|g' data/systemd/librelaunch.service > $(DESTDIR)$(SYSTEMD_USER_DIR)/librelaunch.service
	sed 's|@BINDIR@|$(BINDIR)|g' data/systemd/librelaunch-saves.service \
		> $(DESTDIR)$(SYSTEMD_USER_DIR)/librelaunch-saves.service
	install -m 0644 data/systemd/librelaunch-saves.timer $(DESTDIR)$(SYSTEMD_USER_DIR)/
	if [ -f $(TYPELIB_FILE) ]; then install -d $(DESTDIR)$(GIRDIR) $(DESTDIR)$(TYPELIBDIR); \
		install -m 0644 $(GIR_FILE) $(DESTDIR)$(GIRDIR)/; install -m 0644 $(TYPELIB_FILE) $(DESTDIR)$(TYPELIBDIR)/; fi

.PHONY: uninstall  ## Remove what install put under PREFIX
uninstall:
	rm -f $(DESTDIR)$(BINDIR)/librelaunch $(DESTDIR)$(BINDIR)/librelaunchctl
	rm -f $(DESTDIR)$(MANDIR)/man1/librelaunchctl.1 $(DESTDIR)$(SYSTEMD_USER_DIR)/librelaunch.service
	rm -f $(DESTDIR)$(SYSTEMD_USER_DIR)/librelaunch-saves.service $(DESTDIR)$(SYSTEMD_USER_DIR)/librelaunch-saves.timer
	rm -f $(DESTDIR)$(DATADIR)/applications/org.librelaunch.Launcher.desktop
	rm -f $(DESTDIR)$(DATADIR)/emacs/site-lisp/librelaunch.el
	rm -f $(DESTDIR)$(DATADIR)/$(ICON_SUBDIR)/$(APP_ID).png
	# the placeholder icon installs before v0.24.0 wrote
	rm -f $(DESTDIR)$(DATADIR)/icons/hicolor/scalable/apps/$(APP_ID).svg
	rm -f $(DESTDIR)$(LIBDIR)/$(LIB_BASENAME).* $(DESTDIR)$(PKGCONFIGDIR)/librelaunch-$(API_VERSION).pc
	rm -rf $(DESTDIR)$(INCLUDEDIR)/librelaunch-$(API_VERSION) $(DESTDIR)$(DATADIR)/librelaunch
	rm -f $(DESTDIR)$(GIRDIR)/$(GIR_NAMESPACE)-$(API_VERSION).gir $(DESTDIR)$(TYPELIBDIR)/$(GIR_NAMESPACE)-$(API_VERSION).typelib

# -- per-user install --------------------------------------------------------
# The desktop entry is data/$(APP_ID).desktop with Exec= and Icon= rewritten
# to absolute paths, quoted for the Exec key so a path with spaces still works.
# Every path is quoted in the recipes for the same reason.
LOCAL_APPSDIR = $(LOCAL_DATADIR)/applications
LOCAL_DESKTOP = $(LOCAL_APPSDIR)/$(APP_ID).desktop
LOCAL_ICON    = $(LOCAL_DATADIR)/$(ICON_SUBDIR)/$(APP_ID).png

.PHONY: install-local  ## Install librelaunch and librelaunchctl to LOCAL_BINDIR (~/bin), plus a desktop entry and icon
install-local: all
	install -d "$(DESTDIR)$(LOCAL_BINDIR)" "$(DESTDIR)$(LOCAL_APPSDIR)"
	install -m 0755 $(BIN_TARGET) "$(DESTDIR)$(LOCAL_BINDIR)/"
	$(if $(CTL_SOURCES),install -m 0755 $(CTL_TARGET) "$(DESTDIR)$(LOCAL_BINDIR)/")
	install -D -m 0644 data/logo-$(ICON_SIZE).png "$(DESTDIR)$(LOCAL_ICON)"
	sed -e 's|^Exec=librelaunch|Exec="$(LOCAL_BINDIR)/librelaunch"|' \
		-e 's|^Icon=.*|Icon=$(LOCAL_ICON)|' \
		data/$(APP_ID).desktop > "$(DESTDIR)$(LOCAL_DESKTOP)"
	chmod 0644 "$(DESTDIR)$(LOCAL_DESKTOP)"
	# let the desktop pick the entry up now; harmless when the tool is absent
	-command -v update-desktop-database >/dev/null && \
		update-desktop-database -q "$(DESTDIR)$(LOCAL_APPSDIR)"
	@case ":$$PATH:" in *":$(LOCAL_BINDIR):"*) ;; \
		*) echo "note: $(LOCAL_BINDIR) is not on PATH (the desktop entry works regardless)";; esac

.PHONY: uninstall-local  ## Remove what install-local wrote (same LOCAL_BINDIR / LOCAL_DATADIR)
uninstall-local:
	rm -f "$(DESTDIR)$(LOCAL_BINDIR)/librelaunch" "$(DESTDIR)$(LOCAL_BINDIR)/librelaunchctl"
	rm -f "$(DESTDIR)$(LOCAL_DESKTOP)" "$(DESTDIR)$(LOCAL_ICON)"
	-command -v update-desktop-database >/dev/null && \
		update-desktop-database -q "$(DESTDIR)$(LOCAL_APPSDIR)"

include rules.mk
