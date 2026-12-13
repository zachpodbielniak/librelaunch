#!/usr/bin/env bash
# launch-demo-library.sh - fill a scratch library with demo items
#
# Copyright (C) 2026 Zach Podbielniak
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Used by `make screenshots`.  Every title is invented; the "programs" are
# tiny scripts in the scratch directory.  Run it only with HOME pointing at
# a scratch directory: it writes that HOME's library.

set -euo pipefail

usage () {
	cat <<'EOF'
Usage: launch-demo-library.sh BINARY SCRATCH_DIR

Fills the library of the current $HOME with demo items through the
librelaunch CLI, for screenshots and manual testing.

Example:
  HOME=build/release/screenshot-home tools/launch-demo-library.sh \
      build/release/librelaunch build/release/screenshot-home

License: AGPL-3.0-or-later
EOF
}

# a do-nothing program for one demo item; prints its path
make_program () {
	local scratch="${1}"
	local title="${2}"
	local path="${scratch}/bin/${title// /-}.sh"

	printf '#!/bin/sh\nexit 0\n' > "${path}"
	chmod +x "${path}"
	echo "${path}"
}

demo () {
	if [[ $# -ne 2 ]]
	then
		usage
		exit 1
	fi

	local bin="${1}"
	local scratch="${2}"
	local program
	local db="${HOME}/.local/share/librelaunch/library.db"
	local title kind tags desc id
	local -a games

	if [[ "${HOME}" != "${scratch}"* ]]
	then
		echo "launch-demo-library.sh: HOME must be the scratch directory" >&2
		exit 1
	fi

	mkdir -p "${scratch}/bin"

	# title | kind | tags | description
	games=(
		"Starfall Odyssey|game|space,rpg,open-world|Chart a dying galaxy one jump at a time; every star you visit remembers you."
		"Hollow Lanterns|game|metroidvania,indie|Light the drowned city lamp by lamp before the tide takes the last of it."
		"Neon Courier|game|racing,synthwave|Deliver contraband through a city that never stops changing its streets."
		"Deepwell|game|roguelike,horror|Every descent is shorter than the last. Nobody has reached the bottom."
		"Ashen Crown|game|rpg,strategy|A succession war fought in letters, poisons and very few battles."
		"Pixel Garden|game|cozy,farming|Grow a garden one pixel at a time on a balcony in the clouds."
		"Tidecaller|game|action,co-op|Command the sea itself to hold the line against what comes from the deep."
		"Quantum Kitchen|game|puzzle,co-op|Cook dinner for diners who exist in several states at once."
		"Frostbound|game|survival,open-world|A winter that will not end and a map that redraws itself every night."
		"Clockwork Harbor|game|strategy,city-builder|Build a port city where every crane is a puzzle and every ship a deadline."
		"Velvet Circuit|game|racing,arcade|Arcade racing on tracks woven from light."
		"Ember and Oak|game|rpg,cozy|A blacksmith's village, a forest that listens, and a dragon who wants a job."
		"Skyrail Express|game|simulation|Run the last airborne railway across a continent of floating islands."
		"Moonlit Arcade|game|arcade,retro|Twelve cabinets, one night, and the high score of a ghost."
		"Rogue Cartographer|game|roguelike,exploration|Map the unmappable; the map fights back."
		"Signal Lost|game|horror,mystery|A radio station at the edge of the world receives a broadcast from tomorrow."
		"Glass Orchard|game|puzzle,indie|Grow fruit made of light by bending it through glass trees."
		"Iron Tide|game|strategy,war|Naval strategy at the scale of continents."
	)

	for entry in "${games[@]}"
	do
		IFS='|' read -r title kind tags desc <<< "${entry}"
		program=$(make_program "${scratch}" "${title}")
		id=$("${bin}" add "${program}" --title "${title}" --kind "${kind}")
		"${bin}" edit "${id}" --description "${desc}" >/dev/null
		# shellcheck disable=SC2086
		"${bin}" tag "${id}" ${tags//,/ } >/dev/null
	done

	# a few apps with theme icons
	for entry in "Terminal|utilities-terminal|tools" "Text Editor|accessories-text-editor|tools" \
	             "Image Studio|applications-graphics|creative" "Music Box|audio-x-generic|creative" \
	             "Web Browser|web-browser|internet" "Mail|mail-send-receive|internet"
	do
		IFS='|' read -r title kind tags <<< "${entry}"
		program=$(make_program "${scratch}" "${title}")
		id=$("${bin}" add "${program}" --title "${title}" --kind app)
		"${bin}" edit "${id}" --icon "${kind}" >/dev/null
		"${bin}" tag "${id}" "${tags}" >/dev/null
	done

	# favourites, ratings, statuses
	"${bin}" edit "Starfall Odyssey" --favorite --rating 10 --status playing >/dev/null
	"${bin}" edit "Hollow Lanterns" --favorite --rating 9 --status completed >/dev/null
	"${bin}" edit "Deepwell" --favorite --rating 8 --status playing >/dev/null
	"${bin}" edit "Pixel Garden" --rating 7 --status backlog >/dev/null
	"${bin}" edit "Ember and Oak" --favorite --rating 9 --status backlog >/dev/null
	"${bin}" edit "Frostbound" --status abandoned --rating 5 >/dev/null

	# profiles, notes, links, details, a collection, a smart collection
	"${bin}" profile add "Starfall Odyssey" "gamescope 1440p HDR" -w gamemode \
		-w "gamescope -W 2560 -H 1440 -r 144 --hdr-enabled -f" -e DXVK_HUD=fps >/dev/null
	"${bin}" profile add "Starfall Odyssey" "Steam Deck size" -w "gamescope -W 1280 -H 800 -f" >/dev/null
	"${bin}" profile add "Starfall Odyssey" "offline, no mods" --sandbox nonet --arg=--no-mods >/dev/null
	"${bin}" note "Starfall Odyssey" "Ship upgrades: hull 3/5, drive 4/5. Next: the Vesper nebula." >/dev/null
	"${bin}" note "Starfall Odyssey" "Do not trust the merchant at Kel station." >/dev/null
	"${bin}" link "Starfall Odyssey" "https://example.org/starfall/wiki" --label "Community wiki" --kind wiki >/dev/null
	"${bin}" link "Starfall Odyssey" "https://example.org/starfall/mods" --label "Mod list" --kind guide >/dev/null
	"${bin}" meta "Starfall Odyssey" developer "Example Studio" >/dev/null
	"${bin}" meta "Starfall Odyssey" release_date "2026-03-14" >/dev/null
	"${bin}" meta "Starfall Odyssey" genres "RPG, Space, Exploration" >/dev/null
	"${bin}" meta "Starfall Odyssey" players "1" >/dev/null
	"${bin}" collection create "Couch co-op" >/dev/null
	"${bin}" collection add "Couch co-op" "Tidecaller" "Quantum Kitchen" >/dev/null
	"${bin}" collection create "Unplayed" --query 'items | filter launch_count == 0 and kind == "game"' >/dev/null
	"${bin}" collection create "Top rated" --query 'items | filter rating >= 8 | sort rating DESC' >/dev/null

	# compatibility verdicts, as the protondb and steam-compat sources store them
	"${bin}" meta "Starfall Odyssey" protondb_tier "platinum" >/dev/null
	"${bin}" meta "Starfall Odyssey" deck_compat "verified" >/dev/null
	"${bin}" meta "Starfall Odyssey" steamos_compat "playable" >/dev/null
	"${bin}" meta "Starfall Odyssey" machine_compat "verified" >/dev/null
	"${bin}" meta "Starfall Odyssey" frame_compat "verified" >/dev/null

	# save games: folders added by hand, and two backups in different formats
	mkdir -p "${scratch}/saves/starfall/slots" "${scratch}/saves/lanterns"
	printf 'slot one\n' > "${scratch}/saves/starfall/slots/slot1.sav"
	printf 'slot two\n' > "${scratch}/saves/starfall/slots/slot2.sav"
	printf 'map=vesper\n' > "${scratch}/saves/starfall/progress.ini"
	printf 'lanterns\n' > "${scratch}/saves/lanterns/save.dat"
	"${bin}" saves path "Starfall Odyssey" add "${scratch}/saves/starfall" >/dev/null
	"${bin}" saves path "Hollow Lanterns" add "${scratch}/saves/lanterns" >/dev/null
	"${bin}" saves backup "Starfall Odyssey" "Hollow Lanterns" --format=zip >/dev/null
	printf 'slot one, later\n' > "${scratch}/saves/starfall/slots/slot1.sav"
	"${bin}" saves backup "Starfall Odyssey" --format=tar.zst >/dev/null

	# history: a few launches, then realistic playtimes (demo data only)
	for title in "Starfall Odyssey" "Hollow Lanterns" "Deepwell" "Neon Courier" "Moonlit Arcade"
	do
		"${bin}" launch "${title}" --quiet >/dev/null 2>&1
	done
	if command -v sqlite3 >/dev/null 2>&1
	then
		sqlite3 "${db}" <<'EOF'
UPDATE items SET playtime = 412 * 60, last_played = strftime('%s', 'now') - 3600 WHERE title = 'Starfall Odyssey';
UPDATE items SET playtime = 1880 * 60, last_played = strftime('%s', 'now') - 86400 WHERE title = 'Hollow Lanterns';
UPDATE items SET playtime = 95 * 60, last_played = strftime('%s', 'now') - 7200 WHERE title = 'Deepwell';
UPDATE items SET playtime = 37 * 60, last_played = strftime('%s', 'now') - 172800 WHERE title = 'Neon Courier';
UPDATE items SET playtime = 12 * 60, last_played = strftime('%s', 'now') - 400000 WHERE title = 'Moonlit Arcade';
UPDATE sessions SET ended_at = started_at + 5400 WHERE item_id = (SELECT id FROM items WHERE title = 'Starfall Odyssey');
-- twelve weeks of ended sessions, for the Stats page (a fixed pattern, not random)
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 60),
games(k, title) AS (VALUES (0, 'Starfall Odyssey'), (1, 'Hollow Lanterns'), (2, 'Deepwell'),
                           (3, 'Neon Courier'), (4, 'Moonlit Arcade'))
INSERT INTO sessions (item_id, started_at, ended_at, exit_status)
SELECT (SELECT id FROM items WHERE title = games.title),
       strftime('%s', 'now') - (n.i * 33 + 7) * 3600,
       strftime('%s', 'now') - (n.i * 33 + 7) * 3600 + (1800 + ((n.i * 37 + games.k * 13) % 7) * 1500) / (games.k + 1),
       0
FROM n JOIN games ON games.k = (n.i * 7) % 5;
EOF
	fi
}

demo "$@"
