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
library: Launch.Library = Launch.Library.open(":memory:")
item: Launch.Item = Launch.Item.new("Half-Life 2", Launch.ItemKind.GAME, "path", "/games/hl2")
check(library.add_item(item, None), "items can be added from bindings")
check(library.get_n_items() == 1 and library.get_item(0).get_title() == "Half-Life 2", "the library is a list model")
check(library.set_tags(item.get_id(), ["fps", "valve"]), "tags take a string list")
check(list(item.get_tags()) == ["fps", "valve"], "tags come back as a string list")
note: Launch.Note = library.add_note(item.get_id(), "* first run")
check(note.text == "* first run", "boxed records expose their fields")
check(len(library.list_notes(item.get_id())) == 1, "record lists reach bindings")
profiles = library.list_profiles(item.get_id())
check(profiles.get_n_items() == 1 and profiles.get_item(0).get_is_default(), "items start with a default profile")
# media servers: the manager, its backends and a server record
service: Launch.Service = Launch.Service.new(config, library)
media: Launch.MediaManager = Launch.MediaManager.new(config, library, service)
backends = media.list_backends()
check([b.get_id() for b in backends] == ["jellyfin", "plex"], "the built-in media backends reach bindings")
check(backends[1].get_capabilities() & Launch.MediaCapabilities.PIN, "media capabilities are flags")
server: Launch.MediaServer = media.new_server("jellyfin", "Home", "https://jf.example.org/")
check(server.url == "https://jf.example.org" and len(server.id) == 8, "a new media server record")
check(Launch.enum_to_nick(Launch.ItemKind.__gtype__, Launch.ItemKind.SHOW) == "show", "media item kinds")
entry: Launch.MediaEntry = Launch.MediaEntry.new("e2", Launch.MediaEntryKind.EPISODE, "The Long Haul")
check(entry.get_label().endswith("The Long Haul"), "media entries reach bindings")
check(len(media.list_servers(None)) == 0, "no media servers yet")
library_record: Launch.MediaLibrary = Launch.MediaLibrary.new("1a2b3c4d", "v1", "Music", Launch.MediaLibraryKind.MUSIC)
check(library_record.in_all_items and library_record.name == "Music", "media libraries reach bindings")
check(len(media.list_libraries(None)) == 0, "no media libraries yet")
check(app.item_in_all_items(item), "items show in All items by default")
check(config.set_string_list("all_items.hide_kinds", ["game"]), "All items rules take a string list")
check(not app.item_in_all_items(item), "an All items rule leaves an item out")
print("gi-smoke: ok (librelaunch %s)" % version)
