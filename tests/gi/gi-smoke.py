# gi-smoke.py - exercise Launch-1.0.typelib from python3-gobject
#
# Copyright (C) 2026 Zach Podbielniak
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Run by `make gi-check` with GI_TYPELIB_PATH and LD_LIBRARY_PATH pointing
# at the build tree and no display.  It checks that the annotations give
# bindings usable ownership, not just that the typelib loads.

import gi

gi.require_version("Launch", "1.0")
from gi.repository import Launch  # noqa: E402


def check(condition: bool, what: str) -> None:
    if not condition:
        raise SystemExit("gi-smoke: " + what)


version: str = Launch.get_version_string()
check(version.count(".") == 2, "version string is MAJOR.MINOR.MICRO")
check("crispy" in Launch.get_features_string(), "feature string lists crispy")

app: Launch.App = Launch.App.new(None)
registry: Launch.FrontendRegistry = app.get_frontends()
check(registry.list().get_n_items() == 0, "a fresh app has no frontends")
check(registry.lookup("gtk") is None, "lookup of a missing frontend is None")

check(Launch.enum_to_nick(Launch.Error.__gtype__, Launch.Error.CONFLICT) == "conflict",
      "enum nicks reach bindings")
config: Launch.Config = app.get_config()
check(config.get_string("keys.profile") == "doom", "the default keymap is doom")
check(config.set_int("ui.card_size", 200), "setters work from bindings")
check(config.get_int("ui.card_size") == 200, "getters see setter changes")
check("ui.theme" in Launch.Config.schema_list_keys(), "schema keys reach bindings")
print("gi-smoke: ok (librelaunch %s)" % version)
