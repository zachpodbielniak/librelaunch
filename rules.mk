# rules.mk - Generic build rules for librelaunch
#
# Copyright (C) 2026 Zach Podbielniak
# SPDX-License-Identifier: AGPL-3.0-or-later

# One mkdir behind one stamp: parallel per-object mkdirs race.
OBJ_DIRS := $(sort $(dir $(LIB_OBJECTS) $(CLIENT_OBJECTS) $(CTL_OBJECTS))) $(OUTDIR)/tests

# Also depends on the flags stamp: GTK=0|1 changes the directory list
# without touching the Makefile.
$(OBJ_DIRS_STAMP): Makefile config.mk $(BUILD_FLAGS_STAMP)
	@mkdir -p $(OBJ_DIRS)
	@touch $@

# Objects rebuild when the flags change, not only when sources do.
.PHONY: FORCE
FORCE:

$(BUILD_FLAGS_STAMP): FORCE
	@mkdir -p $(OUTDIR)
	@printf '%s\n' "CC=$(CC)" "LIB_CFLAGS=$(LIB_CFLAGS)" "CLIENT=$(CLIENT_ALL_CFLAGS)" \
		"GTK=$(GTK)" "LUA=$(LUA)" "SUET=$(SUET)" "FLATPAK=$(FLATPAK)" "SECRET=$(SECRET)" > $@.tmp
	@if test -r $@ && cmp -s $@.tmp $@; then rm -f $@.tmp; else mv -f $@.tmp $@; fi

# Library objects: LAUNCH_COMPILATION, dependency include paths, no toolkit.
$(OBJDIR)/lib/%.o: src/%.c $(BUILD_FLAGS_STAMP) $(GENERATED_HEADERS) | $(OBJ_DIRS_STAMP) $(DEP_LIBS)
	$(CC) $(LIB_CFLAGS) -MMD -MP -c $< -o $@

# Client objects: the public <librelaunch.h> and a toolkit, nothing else.
$(OBJDIR)/clients/%.o: clients/%.c $(BUILD_FLAGS_STAMP) $(GENERATED_HEADERS) | $(OBJ_DIRS_STAMP)
	$(CC) $(CLIENT_ALL_CFLAGS) -MMD -MP -c $< -o $@

# librelaunchctl objects: GLib, json-glib and mcp-glib only.
$(OBJDIR)/ctl/%.o: tools/librelaunchctl/%.c $(BUILD_FLAGS_STAMP) $(GENERATED_HEADERS) | $(OBJ_DIRS_STAMP) $(MCP_GLIB_LIB)
	$(CC) $(CTL_CFLAGS) -MMD -MP -c $< -o $@

# Tests link the shared library like any consumer, through the public API
# only.  TEST_EXTRA_* add per-test flags (fixtures, private helpers).
$(OUTDIR)/tests/%: tests/%.c tests/launch-test-util.h $(LIB_SHARED) $(BUILD_FLAGS_STAMP) $(GENERATED_HEADERS) | $(OBJ_DIRS_STAMP)
	$(CC) $(CLIENT_ALL_CFLAGS) $(TEST_EXTRA_CFLAGS) -MMD -MP -Itests \
		-DLAUNCH_TEST_FIXTURES='"$(CURDIR)/tests/fixtures"' -DLAUNCH_SRCDIR='"$(CURDIR)"' \
		$< -o $@ -Wl,-rpath,'$$ORIGIN/..' -Wl,-rpath-link,$(OUTDIR) -L$(OUTDIR) -l:$(LIB_SONAME) \
		$(LIB_PKG_LIBS) $(TEST_EXTRA_LIBS) -lm $(LDFLAGS_SAN)

.PHONY: clean  ## Remove this build type's output (deps kept)
clean:
	rm -rf $(OUTDIR)

.PHONY: clean-deps  ## Clean the vendored dependencies
clean-deps:
	-$(MAKE) --no-print-directory -C $(YAML_GLIB_DIR) clean >/dev/null 2>&1
	-$(MAKE) --no-print-directory -C $(ORM_GLIB_DIR) clean >/dev/null 2>&1
	-$(MAKE) --no-print-directory -C $(LQL_DIR) clean >/dev/null 2>&1
	-$(MAKE) --no-print-directory -C $(CRISPY_DIR) clean >/dev/null 2>&1
	-$(MAKE) --no-print-directory -C $(MCP_GLIB_DIR) clean >/dev/null 2>&1
	-$(MAKE) --no-print-directory -C $(TALLOW_DIR) clean >/dev/null 2>&1

.PHONY: clean-all  ## Remove every build artifact, deps included
clean-all: clean-deps
	rm -rf $(BUILDDIR)

.PHONY: help  ## Show this help
help:
	@echo "librelaunch $(VERSION) build system"
	@echo ""
	@echo "Targets:"
	@awk '/^\.PHONY:/ { line = $$0; desc = ""; i = index(line, "##"); \
		if (i > 0) { desc = substr(line, i + 2); line = substr(line, 1, i - 1); \
		sub(/^[ \t]+/, "", desc); } sub(/^\.PHONY:/, "", line); \
		n = split(line, t, "[ \t]+"); \
		for (j = 1; j <= n; j++) { if (t[j] == "" || t[j] ~ /\$$/ || seen[t[j]]++) continue; \
		printf "  %-17s %s\n", t[j], (desc == "" ? "(undocumented)" : desc); } }' Makefile rules.mk
	@echo ""
	@echo "Options: DEBUG=1 ASAN=1 UBSAN=1 GIR=0|1 GTK=0|1 LUA=0|1 SUET=0|1 FLATPAK=0|1 SECRET=0|1 PREFIX=/path"

-include $(shell find $(OUTDIR) -name '*.d' 2>/dev/null)
