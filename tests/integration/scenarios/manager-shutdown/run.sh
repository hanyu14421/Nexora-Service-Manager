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
