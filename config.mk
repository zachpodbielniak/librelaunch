# config.mk - Build configuration for librelaunch
#
# Copyright (C) 2026 Zach Podbielniak
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Three-file layout: this file describes the build, rules.mk holds the
# generic rules, the Makefile lists sources and targets.  Library first:
# nearly everything is librelaunch-1.0 (static + shared); the
# `librelaunch` binary is the frontends plus clients/main.c and is linked
# from the static archives only, so it runs from anywhere with nothing of
# ours beside it.

# -- Project ----------------------------------------------------------------
PROJECT_NAME  = librelaunch
VERSION_MAJOR = 0
VERSION_MINOR = 24
VERSION_MICRO = 0
VERSION       = $(VERSION_MAJOR).$(VERSION_MINOR).$(VERSION_MICRO)
API_VERSION   = 1.0

# -- Install paths ----------------------------------------------------------
PREFIX     ?= /usr/local
BINDIR     ?= $(PREFIX)/bin
LIBDIR     ?= $(PREFIX)/lib64
INCLUDEDIR ?= $(PREFIX)/include
DATADIR    ?= $(PREFIX)/share
MANDIR     ?= $(DATADIR)/man
SYSTEMD_USER_DIR ?= $(PREFIX)/lib/systemd/user
SYSCONFDIR ?= /etc
PKGCONFIGDIR = $(LIBDIR)/pkgconfig
GIRDIR       = $(DATADIR)/gir-1.0
TYPELIBDIR   = $(LIBDIR)/girepository-1.0

# -- Per-user install (make install-local) -----------------------------------
#
# The binaries are self-contained (see BIN_STATIC_LIBS), so a user install
# needs only them, the desktop entry and its icon.  The desktop entry is
# written with absolute paths to both, so it works whether or not
# LOCAL_BINDIR is on PATH.  Override either: make LOCAL_BINDIR=~/.local/bin
LOCAL_BINDIR  ?= $(HOME)/bin
LOCAL_DATADIR ?= $(or $(XDG_DATA_HOME),$(HOME)/.local/share)
APP_ID         = org.librelaunch.Launcher
ICON_SIZE      = 256
ICON_SUBDIR    = icons/hicolor/$(ICON_SIZE)x$(ICON_SIZE)/apps

# -- Toolchain and hardening ------------------------------------------------
#
# Zero warnings, and no -Wno-* escape hatch: an unused callback parameter
# is marked with (void)param in the code instead.
CC       = gcc
AR       = ar
CSTD     = -std=gnu89
WARNINGS = -Wall -Wextra -Wformat=2 -Wformat-security -Wshadow \
           -Wmissing-prototypes -Wstrict-prototypes -Wnull-dereference

# librelaunch parses files written by other programs (Steam manifests,
# Lutris databases, AppImages, desktop files) and data fetched from the
# network: hardening is never removed to silence something.
ARCH := $(shell uname -m)
HARDEN_CFLAGS  = -fstack-protector-strong -fstack-clash-protection
HARDEN_LDFLAGS = -Wl,-z,relro,-z,now -Wl,-z,noexecstack
ifeq ($(ARCH),x86_64)
    HARDEN_CFLAGS += -fcf-protection=full
endif
ifeq ($(ARCH),aarch64)
    HARDEN_CFLAGS += -mbranch-protection=standard
endif

CFLAGS_BASE = $(CSTD) $(WARNINGS) $(HARDEN_CFLAGS) -fPIC

DEBUG ?= 0
ASAN  ?= 0
UBSAN ?= 0

ifeq ($(DEBUG),1)
    BUILD_TYPE = debug
    CFLAGS_OPT = -O0 -g3 -DLAUNCH_DEBUG
else
    BUILD_TYPE = release
    CFLAGS_OPT = -O2 -g -DNDEBUG -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3
endif

ifeq ($(ASAN),1)
    CFLAGS_SAN  += -fsanitize=address -fno-omit-frame-pointer
    LDFLAGS_SAN += -fsanitize=address
endif
ifeq ($(UBSAN),1)
    CFLAGS_SAN  += -fsanitize=undefined -fno-sanitize-recover=undefined
    LDFLAGS_SAN += -fsanitize=undefined
endif

BUILDDIR = build
OUTDIR   = $(BUILDDIR)/$(BUILD_TYPE)
OBJDIR   = $(OUTDIR)/obj
BUILD_FLAGS_STAMP = $(OUTDIR)/.build-flags
# Defined here, not in rules.mk: the Makefile names it as an order-only
# prerequisite before rules.mk is included, and prerequisite lists are
# expanded when read.
OBJ_DIRS_STAMP = $(OBJDIR)/.dirs-stamp

# -- Library dependencies (no toolkit here, ever) ---------------------------
LIB_PKG_DEPS = glib-2.0 gobject-2.0 gio-2.0 gio-unix-2.0 gmodule-2.0 json-glib-1.0 \
               yaml-0.1 libsoup-3.0 sqlite3 libarchive

LIB_PKG_CFLAGS := $(patsubst -I/%,-isystem /%,$(shell pkg-config --cflags $(LIB_PKG_DEPS) 2>/dev/null))
LIB_PKG_LIBS   := $(shell pkg-config --libs $(LIB_PKG_DEPS) 2>/dev/null)

# -- Vendored dependencies (deps/, git submodules pinned to tags) -----------
#
# Always built release with sanitizers off: their trees are theirs to
# debug.  Every one is linked from its static archive, once per process,
# so each GType registers exactly once.
DEPS_DIR      = deps
DEP_MAKEFLAGS = DEBUG=0 ASAN=0 UBSAN=0

YAML_GLIB_DIR = $(DEPS_DIR)/yaml-glib
YAML_GLIB_LIB = $(YAML_GLIB_DIR)/build/release/libyaml-glib-1.0.a

# orm-glib: the SQLite engine and versioned migrations behind the store.
ORM_GLIB_DIR  = $(DEPS_DIR)/orm-glib
ORM_GLIB_API  = $(shell sed -n 's/^VERSION_MAJOR *:= *//p' $(ORM_GLIB_DIR)/config.mk 2>/dev/null).$(shell sed -n 's/^VERSION_MINOR *:= *//p' $(ORM_GLIB_DIR)/config.mk 2>/dev/null)
ORM_GLIB_LIB  = $(ORM_GLIB_DIR)/build/release/liborm-glib-$(ORM_GLIB_API).a
ORM_GLIB_MAKEFLAGS = DEBUG=0 ENABLE_SQLITE=1

# liblql: the query language behind smart collections and `query`.
# Built against our own yaml-glib so there is one copy in the tree.
LQL_DIR       = $(DEPS_DIR)/libre-query-language
LQL_OUT       = $(LQL_DIR)/build/release
LQL_LIB       = $(LQL_OUT)/liblql-1.0.a
LQL_MAKEFLAGS = DEBUG=0 SANITIZE=0 GIR=0 YAML_GLIB_DIR=$(abspath $(YAML_GLIB_DIR))

# crispy: compiles the optional ~/.config/librelaunch/config.c and the
# crispy (.c) plugins at run time with gcc.
CRISPY_DIR    = $(DEPS_DIR)/crispy
CRISPY_LIB    = $(CRISPY_DIR)/build/release/libcrispy.a

# mcp-glib: only librelaunchctl links it (`librelaunchctl mcp`).
MCP_GLIB_DIR  = $(DEPS_DIR)/mcp-glib
MCP_GLIB_LIB  = $(MCP_GLIB_DIR)/build/libmcp-glib-1.0.a

# Tallow plugins run on the suet VM from deps/tallow.
TALLOW_DIR      = $(DEPS_DIR)/tallow
TALLOW_OUT      = $(TALLOW_DIR)/build/release
TALLOW_SUBMAKE  = HAVE_GMP=0 HAVE_DEX=0 LUA=none GCCJIT=0
TALLOW_RT_LIB   = $(TALLOW_OUT)/libtallow-rt-1.0.a
TALLOW_SUET_LIB = $(TALLOW_OUT)/libtallow-suet-1.0.a

# -- Optional features (auto-detected; NAME=0 turns one off) ---------------
#
#   LUA=0|1      LuaJIT plugins (pkg-config luajit)
#   SUET=0|1     Tallow plugins on the suet VM (libffi, girepository-2.0)
#   SECRET=0|1   libsecret for metadata API keys (else env / secrets.yaml)
LUA_PKG_DEPS     = luajit
LUA ?= $(shell pkg-config --exists $(LUA_PKG_DEPS) 2>/dev/null && echo 1 || echo 0)
TALLOW_SUET_PKGS = libffi gmodule-2.0 girepository-2.0
SUET ?= $(shell test -f $(TALLOW_DIR)/Makefile && pkg-config --exists $(TALLOW_SUET_PKGS) 2>/dev/null && echo 1 || echo 0)
SECRET_PKG_DEPS  = libsecret-1
SECRET ?= $(shell pkg-config --exists $(SECRET_PKG_DEPS) 2>/dev/null && echo 1 || echo 0)

OPT_PKG_DEPS = $(if $(filter 1,$(LUA)),$(LUA_PKG_DEPS)) $(if $(filter 1,$(SUET)),$(TALLOW_SUET_PKGS)) \
               $(if $(filter 1,$(SECRET)),$(SECRET_PKG_DEPS))
OPT_CFLAGS  := $(patsubst -I/%,-isystem /%,$(shell pkg-config --cflags $(OPT_PKG_DEPS) 2>/dev/null)) \
               $(if $(filter 1,$(LUA)),-DLAUNCH_HAVE_LUA=1) \
               $(if $(filter 1,$(SECRET)),-DLAUNCH_HAVE_SECRET=1)
OPT_LIBS    := $(shell pkg-config --libs $(OPT_PKG_DEPS) 2>/dev/null)

# suet resolves the Tallow runtime's functions with g_module_open(NULL),
# so the runtime archive is linked whole and exported: one runtime per
# process, as tallow requires.
ifeq ($(SUET),1)
    OPT_CFLAGS += -DLAUNCH_HAVE_SUET=1 \
                  -isystem $(TALLOW_DIR)/src/libtallow-suet -isystem $(TALLOW_DIR)/src/runtime \
                  -DLAUNCH_TALLOW_DEV_STD_DIR=\"$(abspath $(TALLOW_DIR))/std\"
    TALLOW_LINK = $(TALLOW_SUET_LIB) -Wl,--whole-archive $(TALLOW_RT_LIB) -Wl,--no-whole-archive
endif

# -- Frontends (binary only) ------------------------------------------------
#
# GTK=0 builds the CLI and daemon frontends only; a GTK=0 build of the
# library is part of the release gate (layering proof).
GTK_PKG_DEPS = gtk4 libadwaita-1
GTK ?= $(shell pkg-config --exists $(GTK_PKG_DEPS) 2>/dev/null && echo 1 || echo 0)

CLIENT_PKG_DEPS = $(if $(filter 1,$(GTK)),$(GTK_PKG_DEPS))
CLIENT_CFLAGS  := $(patsubst -I/%,-isystem /%,$(shell pkg-config --cflags $(CLIENT_PKG_DEPS) 2>/dev/null)) \
                  $(if $(filter 1,$(GTK)),-DLAUNCH_HAVE_GTK=1)
CLIENT_LIBS    := $(shell pkg-config --libs $(CLIENT_PKG_DEPS) 2>/dev/null)

# -- Library and binary names -----------------------------------------------
#
# The library file is librelaunch-1.0.{a,so}: the project name already
# starts with "lib", so consumers link it with -lrelaunch-1.0.
LIB_BASENAME = librelaunch-$(API_VERSION)
LIB_STATIC   = $(OUTDIR)/$(LIB_BASENAME).a
LIB_SONAME   = $(LIB_BASENAME).so.$(VERSION_MAJOR)
LIB_SHARED   = $(OUTDIR)/$(LIB_BASENAME).so.$(VERSION)
PC_FILE      = $(OUTDIR)/librelaunch-$(API_VERSION).pc
BIN_TARGET   = $(OUTDIR)/librelaunch
CTL_TARGET   = $(OUTDIR)/librelaunchctl
GENCONFIG    = $(OUTDIR)/launch-genconfig

# -- The binary is self-contained -------------------------------------------
#
# `librelaunch` is linked from the static archives (librelaunch, yaml-glib,
# liblql, orm-glib, crispy, the Tallow runtime): no rpath, nothing of ours
# looked up at run time.  --export-dynamic lets a crispy config.c or a
# crispy plugin (compiled with gcc at run time and dlopen()ed) resolve the
# librelaunch API from the binary itself, and lets suet find the Tallow
# runtime.  A group, because the archives call each other both ways.
BIN_STATIC_LIBS = -Wl,--export-dynamic \
                  -Wl,--start-group $(LIB_STATIC) $(YAML_GLIB_LIB) $(LQL_LIB) $(ORM_GLIB_LIB) \
                  $(CRISPY_LIB) $(TALLOW_LINK) -Wl,--end-group

# -- Introspection ----------------------------------------------------------
GIR_SCANNER  = g-ir-scanner
GIR_COMPILER = g-ir-compiler
ifeq ($(origin GIR),undefined)
    ifneq ($(filter 1,$(ASAN) $(UBSAN)),)
        GIR := 0
    else ifeq ($(shell command -v $(GIR_SCANNER) 2>/dev/null),)
        GIR := 0
    else
        GIR := 1
    endif
endif
GIR_NAMESPACE = Launch
GIR_FILE      = $(OUTDIR)/$(GIR_NAMESPACE)-$(API_VERSION).gir
TYPELIB_FILE  = $(OUTDIR)/$(GIR_NAMESPACE)-$(API_VERSION).typelib

# -- Combined flags ---------------------------------------------------------
DEP_INCLUDES = -isystem $(YAML_GLIB_DIR)/src \
               -isystem $(ORM_GLIB_DIR)/src -DORM_ENABLE_SQLITE \
               -isystem $(LQL_DIR)/src -isystem $(LQL_OUT)/include \
               -isystem $(CRISPY_DIR)/src

LIB_CFLAGS = $(CFLAGS_BASE) $(CFLAGS_OPT) $(CFLAGS_SAN) $(LIB_PKG_CFLAGS) $(OPT_CFLAGS) $(DEP_INCLUDES) \
             -DLAUNCH_COMPILATION -DG_LOG_DOMAIN=\"Launch\" \
             -DGLIB_VERSION_MIN_REQUIRED=GLIB_VERSION_2_80 \
             -DLAUNCH_SYSCONFDIR=\"$(SYSCONFDIR)\" -DLAUNCH_DATADIR=\"$(DATADIR)/librelaunch\" \
             -DLAUNCH_INCLUDEDIR=\"$(INCLUDEDIR)/librelaunch-$(API_VERSION)\" \
             -DLAUNCH_DEV_SRCDIR=\"$(abspath .)\" -DLAUNCH_DEV_OUTDIR=\"$(abspath $(OUTDIR))\" \
             -Isrc -I$(OUTDIR)

# Clients see only <librelaunch.h> plus their toolkit: no
# LAUNCH_COMPILATION, no dependency include paths beyond what the public
# headers need (make layering-check enforces the rest).
CLIENT_ALL_CFLAGS = $(CFLAGS_BASE) $(CFLAGS_OPT) $(CFLAGS_SAN) $(LIB_PKG_CFLAGS) $(CLIENT_CFLAGS) \
                    -DG_LOG_DOMAIN=\"LaunchClient\" -DGLIB_VERSION_MIN_REQUIRED=GLIB_VERSION_2_80 \
                    -Isrc -Iclients -I$(OUTDIR)

LIB_LDFLAGS = $(LDFLAGS_SAN) $(HARDEN_LDFLAGS) $(LIB_PKG_LIBS) $(OPT_LIBS) -ldl -lm
