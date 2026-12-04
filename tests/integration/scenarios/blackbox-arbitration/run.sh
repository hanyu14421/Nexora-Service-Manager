#!/bin/sh
set -eu

CTL=$1
release_all() {
    : >"${NX_TEST_ROOT}/release-start"
    : >"${NX_TEST_ROOT}/release-stop"
    : >"${NX_TEST_ROOT}/release-dependency-start"
    : >"${NX_TEST_ROOT}/release-base-stop"
}
trap release_all EXIT
trap 'exit 1' HUP INT TERM

ctl() { "${CTL}" --socket "${NX_SOCKET_PATH}" "$@"; }
fail() { echo "blackbox-arbitration: $*" >&2; exit 1; }

wait_file() {
    path=$1
    i=0
    while [ "$i" -lt 400 ]; do
        [ -e "$path" ] && return 0
        i=$((i + 1))
        sleep 0.025
    done
    fail "timed out waiting for file: $path"
}

expect_state() {
    unit=$1
    expected=$2
    i=0
    while [ "$i" -lt 400 ]; do
        if ctl status "$unit" | grep "state=$expected" >/dev/null; then
            return 0
        fi
        i=$((i + 1))
        sleep 0.025
    done
    ctl inspect "$unit" >&2 || :
    fail "$unit did not reach $expected"
}

expect_field() {
    unit=$1
    field=$2
    expected=$3
    i=0
    while [ "$i" -lt 400 ]; do
        if ctl status "$unit" | grep "$field=$expected" >/dev/null; then
            return 0
        fi
        i=$((i + 1))
        sleep 0.025
    done
    ctl inspect "$unit" >&2 || :
    fail "$unit did not reach $field=$expected"
}

generation() {
    ctl inspect "$1" | sed -n 's/.*gen=\([0-9][0-9]*\).*/\1/p'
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
    [ "$actual" -eq "$expected" ] || fail "$label exited with status $actual, expected $expected"
}

expect_success() {
    pid=$1
    label=$2
    if wait "$pid"; then
        return 0
    else
        status=$?
    fi
    fail "$label exited with status $status"
}

expect_exit_one() {
    pid=$1
    label=$2
    if wait "$pid"; then
        fail "$label unexpectedly reported success"
    else
        status=$?
    fi
    [ "$status" -eq 1 ] || fail "$label returned $status, expected 1"
}

# CLI validation must reject malformed invocations before reaching the Manager.
if ctl start >/dev/null 2>&1; then fail "start without a Unit was accepted"; else
    status=$?
    [ "$status" -eq 2 ] || fail "missing Unit returned $status, expected usage 2"
fi
if ctl start base extra >/dev/null 2>&1; then fail "extra CLI argument was accepted"; else
    status=$?
    [ "$status" -eq 2 ] || fail "extra argument returned $status, expected usage 2"
fi
if ctl --timeout 0 ping >/dev/null 2>&1; then fail "zero timeout was accepted"; else
    status=$?
    [ "$status" -eq 2 ] || fail "zero timeout returned $status, expected usage 2"
fi

# STARTING -> STOP: the start client first reaches its 250ms wait deadline; the Manager's
# asynchronous start remains live and is then cancelled through a separate STOP request.
ctl start start-gated >"${NX_TEST_ROOT}/start-cancel.out" 2>&1 &
start_pid=$!
wait_file "${NX_TEST_ROOT}/start-entered"
expect_state start-gated STARTING
expect_status "$start_pid" 3 "start client deadline while ExecStartPre is blocked"
ctl stop start-gated
expect_state start-gated STOPPED
[ ! -e "${NX_TEST_ROOT}/start-exec-ran" ] ||
    fail "ExecStart ran after STARTING was cancelled"

# STOPPING -> START -> STOP: last request wins while a real ExecStop hook is parked.
ctl start stop-gated
rm -f "${NX_TEST_ROOT}/stop-entered" "${NX_TEST_ROOT}/release-stop"
ctl stop stop-gated >"${NX_TEST_ROOT}/stop-first.out" 2>&1 &
stop_first=$!
wait_file "${NX_TEST_ROOT}/stop-entered"
expect_state stop-gated STOPPING

ctl start stop-gated >"${NX_TEST_ROOT}/start-queued.out" 2>&1 &
start_queued=$!
expect_field stop-gated desired RUNNING

ctl stop stop-gated >"${NX_TEST_ROOT}/stop-last.out" 2>&1 &
stop_last=$!
expect_field stop-gated desired STOPPED
: >"${NX_TEST_ROOT}/release-stop"
expect_success "$stop_first" "first stop"
expect_exit_one "$start_queued" "queued start cancelled by final stop"
expect_success "$stop_last" "final stop"
expect_state stop-gated STOPPED

# STOPPING -> START: the queued start must run only after the old stop fully releases.
rm -f "${NX_TEST_ROOT}/stop-entered" "${NX_TEST_ROOT}/release-stop"
ctl start stop-gated
ctl stop stop-gated >"${NX_TEST_ROOT}/stop-restart.out" 2>&1 &
stop_restart=$!
wait_file "${NX_TEST_ROOT}/stop-entered"
expect_state stop-gated STOPPING
ctl start stop-gated >"${NX_TEST_ROOT}/start-after-stop.out" 2>&1 &
start_after_stop=$!
expect_field stop-gated desired RUNNING
: >"${NX_TEST_ROOT}/release-stop"
expect_exit_one "$stop_restart" "stop superseded by queued start"
expect_success "$start_after_stop" "queued start"
expect_state stop-gated RUNNING
ctl stop stop-gated
expect_state stop-gated STOPPED

# Shared dependency restart must reconnect every dependent, not just the first one.
ctl start app-a
expect_state base RUNNING
expect_state app-a RUNNING
ctl start app-b
expect_state app-b RUNNING
base_before=$(generation base)
b_before=$(generation app-b)
test -n "$base_before" && test -n "$b_before" ||
    fail "could not read pre-restart generations"

rm -f "${NX_TEST_ROOT}/base-stop-entered" "${NX_TEST_ROOT}/release-base-stop"
ctl restart base >"${NX_TEST_ROOT}/base-restart.out" 2>&1 &
base_restart=$!
wait_file "${NX_TEST_ROOT}/base-stop-entered"
expect_state app-a STOPPED
expect_state app-b STOPPED

# Cancel exactly one parked dependent while the shared dependency is held in
# its real ExecStop hook. The sibling must retain its reconnect gate.
a_parked=$(generation app-a)
b_parked=$(generation app-b)
ctl stop app-a
expect_field app-a desired STOPPED
: >"${NX_TEST_ROOT}/release-base-stop"
expect_success "$base_restart" "shared dependency restart"
expect_state base RUNNING
expect_state app-a STOPPED
expect_state app-b RUNNING
base_after=$(generation base)
a_after=$(generation app-a)
b_after=$(generation app-b)
[ "$base_after" -gt "$base_before" ] || fail "base generation did not advance"
[ "$a_after" -eq "$a_parked" ] || fail "explicitly stopped app-a unexpectedly reconnected"
[ "$b_after" -gt "$b_parked" ] || fail "app-b did not reconnect in a new generation"
ctl stop base
expect_state app-a STOPPED
expect_state app-b STOPPED
expect_state base STOPPED

# A later failed Requires entry must not be hidden by an earlier STARTING entry.
ctl start dependent >"${NX_TEST_ROOT}/dependent-start.out" 2>&1 &
dependent_start=$!
wait_file "${NX_TEST_ROOT}/dependency-start-entered"
expect_state a-slow STARTING
expect_state z-broken FAILED
expect_state dependent FAILED
expect_exit_one "$dependent_start" "dependent start with failed Requires"
: >"${NX_TEST_ROOT}/release-dependency-start"
expect_state a-slow RUNNING
ctl stop a-slow
expect_state a-slow STOPPED

# Wants is best-effort: a failed optional dependency must not fail the consumer.
ctl start optional-consumer
expect_state optional-broken FAILED
expect_state optional-consumer RUNNING
ctl stop optional-consumer
expect_state optional-consumer STOPPED

echo "blackbox-arbitration: all scenarios passed"
