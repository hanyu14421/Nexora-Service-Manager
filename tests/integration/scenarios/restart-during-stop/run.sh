#!/bin/sh
set -eu

CTL=$1
ctl() { "${CTL}" --socket "${NX_SOCKET_PATH}" "$@"; }
fail() { echo "restart-during-stop: $*" >&2; exit 1; }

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

generation() {
    ctl inspect "$1" | sed -n 's/.*gen=\([0-9][0-9]*\).*/\1/p'
}

ctl start consumer
expect_state consumer RUNNING
expect_state provider RUNNING
provider_before=$(generation provider)

# The explicit stop is already committed: it stops consumer, then blocks in the
# provider's ExecStop hook. RESTART arrives while provider is STOPPING.
ctl stop provider &
stop_pid=$!
wait_file "${NX_TEST_ROOT}/provider-stop-active"
ctl status provider | grep "state=STOPPING" >/dev/null ||
    fail "provider is not STOPPING when the stop hook is running"
expect_state consumer STOPPED

ctl restart provider
# The queued restart supersedes the earlier stop: that stop client may observe
# either STOP_COMPLETE or the new RUNNING generation before its deadline.
if wait "$stop_pid"; then stop_status=0; else stop_status=$?; fi
case "$stop_status" in
    0|1) ;;
    *) fail "superseded stop client exited with status $stop_status" ;;
esac

expect_state provider RUNNING
provider_after=$(generation provider)
[ "$provider_after" -gt "$provider_before" ] ||
    fail "provider did not start a new generation after the queued restart"
expect_state consumer STOPPED

# An explicit consumer start still works after the late restart completed.
ctl start consumer
expect_state consumer RUNNING
