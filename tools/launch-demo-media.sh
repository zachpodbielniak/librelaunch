#!/usr/bin/env bash
# launch-demo-media.sh - add the fake media servers to a demo library
#
# Copyright (C) 2026 Zach Podbielniak
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Used by `make screenshots`, run inside tests/helpers/fake-media-server
# (which sets $FAKE_MEDIA_BASE).  Every title the fake servers serve is
# invented.  Run it only with HOME pointing at a scratch directory.

set -euo pipefail

usage () {
	cat <<'USAGE'
Usage: fake-media-server launch-demo-media.sh BINARY SCRATCH_DIR

Adds two Jellyfin servers and a Plex server (the fakes of the test suite)
to the library of the current $HOME, and syncs two of them.

Example:
  FAKE_MEDIA_PORT=47826 build/release/tests/fake-media-server \
      tools/launch-demo-media.sh build/release/librelaunch build/release/screenshot-home/media

License: AGPL-3.0-or-later
USAGE
}

demo_media () {
	if [[ $# -ne 2 ]]
	then
		usage
		exit 1
	fi

	local bin="${1}"
	local scratch="${2}"

	if [[ "${HOME}" != "${scratch}"* ]]
	then
		echo "launch-demo-media.sh: HOME must be the scratch directory" >&2
		exit 1
	fi
	if [[ -z "${FAKE_MEDIA_BASE:-}" ]]
	then
		echo "launch-demo-media.sh: run it inside fake-media-server" >&2
		exit 1
	fi

	printf 'secret\n' | "${bin}" --no-c-config media server add jellyfin "${FAKE_MEDIA_BASE}/jf1" \
		--user zach --password-stdin --name "Living room" > /dev/null
	"${bin}" --no-c-config media server add jellyfin "${FAKE_MEDIA_BASE}/jf2" \
		--quick-connect --no-sync --name "Parents" > /dev/null 2>&1
	printf 'plex-server-token\n' | "${bin}" --no-c-config media server add plex "${FAKE_MEDIA_BASE}/plex1" \
		--token-stdin --name "Den" > /dev/null
}

demo_media "$@"
