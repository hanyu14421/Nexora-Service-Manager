#!/bin/sh
set -eu

CTL=$1
ctl() { "${CTL}" --socket "${NX_SOCKET_PATH}" "$@"; }
fail() { echo "start-post-cancel: $*" >&2; exit 1; }

wait_file() {
    path=$1
    i=0
    while [ "$i" -lt 240 ]; do
        [ -e "$path" ] && return 0
        i=$((i + 1))
        sleep 0.025
    done
    fail "timed out waiting for $path"
}

wait_state() {
    expected=$1
    i=0
    while [ "$i" -lt 240 ]; do
        if ctl status gated | grep "state=$expected" >/dev/null; then
            return 0
        fi
        i=$((i + 1))
        sleep 0.025
    done
    ctl inspect gated >&2 || :
    fail "Unit did not reach $expected"
}

generation() {
    ctl inspect gated | sed -n 's/.*gen=\([0-9][0-9]*\).*/\1/p'
}

wait_pid_gone() {
    pid=$1
    i=0
    while [ "$i" -lt 160 ]; do
        if ! kill -0 "$pid" 2>/dev/null; then
            return 0
        fi
        i=$((i + 1))
        sleep 0.025
    done
    fail "cancelled ExecStartPost process $pid is still alive"
}

# The first ExecStartPost is a real, blocked child. A client timeout does not
# cancel the Manager operation; an explicit STOP must cancel and reap that
# hook, settle the old START generation, and prevent it from publishing RUNNING.
if ctl --timeout 250 start gated >"${NX_TEST_ROOT}/first-start.out" 2>&1; then
    fail "START unexpectedly completed while its post hook was blocked"
else
    status=$?
fi
[ "$status" -eq 3 ] || fail "blocked START returned $status, expected timeout 3"
wait_file "${NX_TEST_ROOT}/post-entered"
wait_state STARTING
old_generation=$(generation)
[ -n "$old_generation" ] || fail "could not read the blocked START generation"
old_hook_pid=$(cat "${NX_TEST_ROOT}/post.pid")

ctl stop gated
wait_state STOPPED
wait_pid_gone "$old_hook_pid"

stopped_generation=$(generation)
[ -n "$stopped_generation" ] || fail "could not read the settled STOP generation"
[ "$stopped_generation" -gt "$old_generation" ] ||
    fail "STOP did not fence the blocked START generation"

# A fresh START must own a strictly newer generation. The fixture's second
# post hook exits immediately, so this proves the Unit can recover after the
# cancelled hook has been reaped.
ctl start gated
wait_state RUNNING
new_generation=$(generation)
[ -n "$new_generation" ] || fail "could not read the fresh START generation"
[ "$new_generation" -gt "$stopped_generation" ] ||
    fail "fresh START reused an older generation"
ctl inspect gated | grep 'job=0' >/dev/null ||
    fail "fresh START left a stale job generation attached"

ctl stop gated
wait_state STOPPED
echo "start-post-cancel: cancellation, reap, and fresh-generation recovery passed"
