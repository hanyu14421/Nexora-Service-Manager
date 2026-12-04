#!/bin/sh
set -eu
CTL=$1
ctl() { "${CTL}" --socket "${NX_SOCKET_PATH}" "$@"; }
fail() { echo "start-post-commit: $*" >&2; exit 1; }
release_post() { touch "${NX_TEST_ROOT}/release-post" 2>/dev/null || :; }

wait_file() {
    path=$1
    i=0
    while [ "$i" -lt 200 ]; do
        [ -e "$path" ] && return 0
        i=$((i + 1))
        sleep 0.025
    done
    fail "timed out waiting for $path"
}

wait_state() {
    unit=$1
    expected=$2
    i=0
    while [ "$i" -lt 200 ]; do
        if ctl status "$unit" | grep "state=$expected" >/dev/null; then
            return 0
        fi
        i=$((i + 1))
        sleep 0.025
    done
    ctl inspect "$unit" >&2 || :
    fail "$unit did not reach $expected"
}

trap release_post EXIT
trap 'release_post; exit 1' HUP INT TERM

# The post hook is part of start readiness. A client deadline must not publish
# RUNNING while the real hook is still blocked.
if ctl --timeout 250 start gated >"${NX_TEST_ROOT}/gated-start.out" 2>&1; then
    fail "start unexpectedly completed while ExecStartPost was blocked"
else
    status=$?
fi
[ "$status" -eq 3 ] || fail "blocked start returned $status, expected timeout 3"
wait_file "${NX_TEST_ROOT}/post-entered"
ctl status gated | grep "state=STARTING" >/dev/null ||
    fail "Unit left STARTING before ExecStartPost completed"
if ctl status gated | grep "state=RUNNING" >/dev/null; then
    fail "Unit reported RUNNING while ExecStartPost was blocked"
fi

release_post
wait_state gated RUNNING
ctl stop gated
wait_state gated STOPPED

# A failing post hook must fail the start operation, not leave a false RUNNING
# state paired with a terminal operation.
if ctl --timeout 5000 start post-fail >"${NX_TEST_ROOT}/post-fail.out" 2>&1; then
    fail "ExecStartPost failure was reported as a successful start"
else
    status=$?
fi
if [ "$status" -ne 1 ] && [ "$status" -ne 3 ]; then
    cat "${NX_TEST_ROOT}/post-fail.out" >&2
    fail "failed post hook returned unexpected exit $status"
fi
wait_state post-fail FAILED
ctl status post-fail | grep "pending=none" >/dev/null ||
    fail "failed post hook left an unsettled operation"
