#!/bin/sh
set -eu

CTL=$1
ctl() { "${CTL}" --socket "${NX_SOCKET_PATH}" "$@"; }
fail() { echo "stale-pre-generation: $*" >&2; exit 1; }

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

wait_desired_running() {
    i=0
    while [ "$i" -lt 240 ]; do
        if ctl status gated | grep 'desired=RUNNING' >/dev/null; then
            return 0
        fi
        i=$((i + 1))
        sleep 0.025
    done
    ctl inspect gated >&2 || :
    fail "queued START did not publish desired=RUNNING"
}

expect_status() {
    pid=$1
    expected=$2
    label=$3
    if wait "$pid"; then actual=0; else actual=$?; fi
    [ "$actual" -eq "$expected" ] ||
        fail "$label returned $actual, expected $expected"
}

expect_success() {
    pid=$1
    label=$2
    if wait "$pid"; then return 0; else status=$?; fi
    fail "$label returned $status"
}

release_all() {
    : >"${NX_TEST_ROOT}/release-pre" 2>/dev/null || :
    : >"${NX_TEST_ROOT}/release-stop-post" 2>/dev/null || :
}
trap release_all EXIT
trap 'release_all; exit 1' HUP INT TERM

# The old START is deliberately left inside a real ExecStartPre child. The
# client deadline does not cancel it; a separate STOP must take ownership and
# reap the Hook before a later generation may run.
if ctl --timeout 250 start gated >"${NX_TEST_ROOT}/first-start.out" 2>&1; then
    fail "START unexpectedly completed while ExecStartPre was blocked"
else
    status=$?
fi
[ "$status" -eq 3 ] || fail "blocked START returned $status, expected timeout 3"
wait_file "${NX_TEST_ROOT}/pre-entered"
wait_state STARTING
old_generation=$(generation)
[ -n "$old_generation" ] || fail "could not read stale START generation"
old_hook_pid=$(cat "${NX_TEST_ROOT}/pre.pid")
[ -n "$old_hook_pid" ] || fail "ExecStartPre did not publish its PID"

# STOP cancels the stale pre-hook. ExecStopPost is then held open so the new
# START can be accepted as intent while the previous generation still owns
# STOPPING. It must not launch ExecStartPre early or overwrite stop ownership.
ctl stop gated >"${NX_TEST_ROOT}/stop.out" 2>&1 &
stop_pid=$!
wait_file "${NX_TEST_ROOT}/stop-post-entered"
wait_state STOPPING
if kill -0 "$old_hook_pid" 2>/dev/null; then
    fail "stale ExecStartPre process survived into STOPPING"
fi
stop_hook_pid=$(cat "${NX_TEST_ROOT}/stop-post.pid")
stop_generation=$(generation)
[ -n "$stop_generation" ] || fail "could not read STOP generation"
[ "$stop_generation" -gt "$old_generation" ] ||
    fail "STOP did not advance beyond stale START generation"
if ! kill -0 "$stop_hook_pid" 2>/dev/null; then
    fail "ExecStopPost handle was not retained while its barrier was closed"
fi

ctl --timeout 3000 start gated >"${NX_TEST_ROOT}/queued-start.out" 2>&1 &
start_pid=$!
wait_desired_running
wait_state STOPPING
[ ! -e "${NX_TEST_ROOT}/pre-second-entered" ] ||
    fail "queued START ran ExecStartPre before STOP cleanup completed"
[ ! -e "${NX_TEST_ROOT}/start-ran" ] ||
    fail "queued START launched ExecStart before STOP cleanup completed"
ctl ping

: >"${NX_TEST_ROOT}/release-stop-post"
expect_status "$stop_pid" 1 "STOP superseded by queued START"
expect_success "$start_pid" "queued START after stale pre-hook cleanup"
wait_state RUNNING
wait_file "${NX_TEST_ROOT}/pre-second-entered"
wait_file "${NX_TEST_ROOT}/start-ran"

new_generation=$(generation)
[ -n "$new_generation" ] || fail "could not read fresh START generation"
[ "$new_generation" -gt "$stop_generation" ] ||
    fail "fresh START did not advance beyond STOP generation"
[ "$new_generation" -gt "$old_generation" ] ||
    fail "fresh START reused stale START generation"
ctl inspect gated | grep 'job=0' >/dev/null ||
    fail "fresh START retained a stale job generation"
if kill -0 "$stop_hook_pid" 2>/dev/null; then
    fail "completed STOP retained its ExecStopPost process"
fi
if kill -0 "$old_hook_pid" 2>/dev/null; then
    fail "old ExecStartPre process reappeared after fresh START"
fi

ctl stop gated
wait_state STOPPED
echo "stale-pre-generation: stale pre-hook ownership, queued START, and generation handoff passed"
