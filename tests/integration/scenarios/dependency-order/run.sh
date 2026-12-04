#!/bin/sh
set -eu
CTL=$1
ctl() { "${CTL}" --socket "${NX_SOCKET_PATH}" "$@"; }

expect_state() {
    unit=$1
    state=$2
    i=0
    while [ "$i" -lt 100 ]; do
        if ctl status "$unit" | grep "state=$state" >/dev/null; then
            return 0
        fi
        i=$((i + 1))
        sleep 0.1
    done
    echo "$unit did not reach $state" >&2
    ctl status "$unit" >&2
    return 1
}

expect_field() {
    unit=$1
    field=$2
    i=0
    while [ "$i" -lt 100 ]; do
        if ctl status "$unit" | grep "$field" >/dev/null; then
            return 0
        fi
        i=$((i + 1))
        sleep 0.1
    done
    echo "$unit did not report $field" >&2
    ctl status "$unit" >&2
    return 1
}

ctl start app
expect_state base RUNNING
expect_state optional FAILED
expect_state app RUNNING
expect_field app "wants_failed=optional"
ctl start worker
expect_state worker RUNNING
ctl is-active app >/dev/null
ctl list-dependencies app | grep "requires=base" >/dev/null

ctl stop base
expect_state app STOPPED
expect_state worker STOPPED
expect_state base STOPPED
