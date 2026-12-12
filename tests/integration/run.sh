#!/usr/bin/env bash
# run.sh - opt-in integration tests against the real system
#
# Copyright (C) 2026 Zach Podbielniak
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# What the hermetic suite stubs out, for real: a launch in a systemd user
# scope, `librelaunchctl watch` seeing it start and end, and the MCP
# handshake.  The library, config and control socket are private; only
# the user's systemd manager (over the session bus) is shared.
#
#   make test-integration
#   tests/integration/run.sh build/release/librelaunch build/release/librelaunchctl

set -euo pipefail

# the background processes cleanup() stops
daemon_pid=''
watch_pid=''
sandbox=''

usage () {
	echo 'run.sh requires 2 positional arguments'
	echo 'run.sh <librelaunch> <librelaunchctl>'
	exit 2
}

fail () {
	echo "test-integration: FAIL: ${1}" >&2
	exit 1
}

ok () {
	echo "test-integration: ok: ${1}"
}

main () {
	if [[ $# -ne 2 ]]
	then
		usage
	fi

	local bin
	local ctl
	bin="$(realpath "${1}")"
	ctl="$(realpath "${2}")"

	if ! command -v systemd-run >/dev/null || ! systemctl --user is-system-running >/dev/null 2>&1 \
		&& [[ "$(systemctl --user is-system-running 2>/dev/null || true)" != degraded ]]
	then
		echo 'test-integration: skipped: no systemd user manager'
		exit 0
	fi

	sandbox="$(mktemp -d "${TMPDIR:-/tmp}/librelaunch-integration.XXXXXX")"
	daemon_pid=''
	watch_pid=''
	cleanup () {
		[[ -n "${watch_pid}" ]] && kill "${watch_pid}" 2>/dev/null || true
		[[ -n "${daemon_pid}" ]] && kill "${daemon_pid}" 2>/dev/null || true
		wait 2>/dev/null || true
		rm -rf "${sandbox}"
	}
	trap cleanup EXIT

	export XDG_CONFIG_HOME="${sandbox}/config"
	export XDG_DATA_HOME="${sandbox}/data"
	export XDG_CACHE_HOME="${sandbox}/cache"
	export XDG_STATE_HOME="${sandbox}/state"
	export LAUNCH_CONTROL_SOCKET="${sandbox}/control.sock"
	mkdir -p "${XDG_CONFIG_HOME}" "${XDG_DATA_HOME}"

	# -- 1. a launch in a real systemd user scope (no primary instance) --
	"${bin}" add /bin/sh --title 'Integration Sleeper' >/dev/null
	"${bin}" profile add 'Integration Sleeper' scoped -a -c -a 'sleep 1; exit 3' >/dev/null
	"${bin}" launch 'Integration Sleeper' -p scoped -q || fail 'the scoped launch failed'
	local status
	local history
	history="$("${bin}" query 'sessions' --format=json)"
	grep -q 'librelaunch-' <<<"${history}" || fail "the session recorded no systemd scope: ${history}"
	grep -q '"exit_status" *: *3' <<<"${history}" || fail "the session recorded no exit status 3: ${history}"
	ok 'launch in a systemd user scope, exit status recorded'

	# -- 2. a daemon, `librelaunchctl watch`, and a launch through the socket --
	"${bin}" --daemon >"${sandbox}/daemon.log" 2>&1 &
	daemon_pid=$!
	local tries=0
	until "${ctl}" info >/dev/null 2>&1
	do
		tries=$((tries + 1))
		[[ ${tries} -lt 50 ]] || fail "the daemon never answered: $(cat "${sandbox}/daemon.log")"
		sleep 0.1
	done
	"${ctl}" -j watch session >"${sandbox}/watch.log" 2>&1 &
	watch_pid=$!
	sleep 0.3
	status=0
	"${ctl}" launch 'Integration Sleeper' scoped --wait >/dev/null || status=$?
	[[ ${status} -ne 0 ]] || fail 'librelaunchctl launch --wait did not pass the exit status on'
	sleep 0.3
	grep -q 'started' "${sandbox}/watch.log" || fail "watch saw no session start: $(cat "${sandbox}/watch.log")"
	grep -q 'ended\|exited' "${sandbox}/watch.log" || fail "watch saw no session end: $(cat "${sandbox}/watch.log")"
	ok 'librelaunchctl watch follows a launch through the daemon'

	# -- 3. the MCP handshake and tools/list --
	local reply
	reply="$( { printf '%s\n' \
		'{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"it","version":"1"}}}' \
		'{"jsonrpc":"2.0","method":"notifications/initialized"}' \
		'{"jsonrpc":"2.0","id":2,"method":"tools/list"}'; sleep 1; } | "${ctl}" mcp 2>/dev/null )"
	grep -q '"id":2' <<<"${reply}" || fail "no tools/list reply: ${reply}"
	grep -q 'launch' <<<"${reply}" || fail "tools/list has no launch tool: ${reply}"
	ok 'MCP initialize and tools/list'

	"${ctl}" quit >/dev/null 2>&1 || true
	echo 'test-integration: all passed'
}

main "$@"
