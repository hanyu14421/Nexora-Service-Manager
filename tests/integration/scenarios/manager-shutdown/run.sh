#!/bin/sh
set -eu
CTL=$1
ctl() { "${CTL}" --socket "${NX_SOCKET_PATH}" "$@"; }

ctl start shutdown
ctl status shutdown | grep "state=RUNNING" >/dev/null
pid=$(ctl inspect shutdown | sed -n 's/.*pid=\([0-9][0-9]*\).*/\1/p')
test -n "$pid"
printf '%s\n' "$pid" > "${NX_TEST_ROOT}/service.pid"
: > "${NX_TEST_ROOT}/expect-manager-stop"

# A Requires dependent must finish its stop path before its dependency.
ctl start shutdown-app
ctl status shutdown-app | grep "state=RUNNING" >/dev/null
ctl status shutdown-base | grep "state=RUNNING" >/dev/null
: > "${NX_TEST_ROOT}/expect-manager-stop-order"
