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
    if wait "$pid"; then
        actual=0
    else
        actual=$?
    fi
    [ "$actual" -eq "$expected" ] ||
        fail "$label returned $actual, expected $expected"
}

expect_success() {
    pid=$1
    label=$2
    if wait "$pid"; then
        return 0
    else
        status=$?
    fi
    fail "$label returned $status"
}

# The first ExecStartPost is a real, blocked child. A client timeout does not
# cancel the Manager operation; the later STOP must cancel and reap that Hook.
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
ctl ping

# STOP cancels the old START Hook, then parks in ExecStopPost. A START accepted
# during STOPPING must queue behind cleanup rather than replace the owned Hook.
ctl stop gated >"${NX_TEST_ROOT}/stop.out" 2>&1 &
stop_pid=$!
wait_file "${NX_TEST_ROOT}/stop-post-entered"
wait_state STOPPING
if kill -0 "$old_hook_pid" 2>/dev/null; then
    fail "old ExecStartPost process survived into STOPPING"
fi
stop_hook_pid=$(cat "${NX_TEST_ROOT}/stop-post.pid")
stop_generation=$(generation)
[ -n "$stop_generation" ] || fail "could not read the in-flight STOP generation"
ctl ping
if ! kill -0 "$stop_hook_pid" 2>/dev/null; then
    fail "ExecStopPost handle was not retained while its barrier was closed"
fi

ctl --timeout 3000 start gated >"${NX_TEST_ROOT}/queued-start.out" 2>&1 &
start_pid=$!
wait_desired_running
: >"${NX_TEST_ROOT}/release-stop-post"
expect_status "$stop_pid" 1 "STOP superseded by queued START"
expect_success "$start_pid" "queued START after cleanup"
wait_state RUNNING
if kill -0 "$stop_hook_pid" 2>/dev/null; then
    fail "completed STOP retained its ExecStopPost process"
fi

new_generation=$(generation)
[ -n "$new_generation" ] || fail "could not read the fresh START generation"
[ "$new_generation" -gt "$stop_generation" ] ||
    fail "queued START did not advance beyond the STOP generation"
[ "$new_generation" -gt "$old_generation" ] ||
    fail "fresh START reused the stale START generation"
ctl inspect gated | grep 'job=0' >/dev/null ||
    fail "fresh START left a stale job generation attached"

ctl stop gated
wait_state STOPPED
echo "start-post-cancel: stale Hook cancellation, queued START, and generation recovery passed"
