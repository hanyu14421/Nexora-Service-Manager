#!/bin/sh
set -eu
CTL=$1
ctl() { "${CTL}" --socket "${NX_SOCKET_PATH}" "$@"; }

wait_state() {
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

ctl start app
wait_state root RUNNING
wait_state app RUNNING

# The earlier explicit STOP owns the stop closure. Hold the client in the
# background so a RESTART can arrive while the root is still deactivating.
(ctl stop root >"${NX_TEST_ROOT}/stop-client.log" 2>&1; echo $? >"${NX_TEST_ROOT}/stop-client.rc") &
stop_pid=$!

i=0
while [ "$i" -lt 200 ]; do
    if ctl status root | grep "state=STOPPING" >/dev/null; then
        break
    fi
    i=$((i + 1))
    sleep 0.02
done
if [ "$i" -ge 200 ]; then
    echo "root never entered STOPPING; late restart policy was not exercised" >&2
    ctl status root >&2
    exit 1
fi

ctl restart root
wait_state root RUNNING
# The dependent was stopped by the earlier explicit STOP, not by this late
# RESTART transaction; it must stay down until explicitly started again.
wait_state app STOPPED

if wait "$stop_pid"; then
    :
else
    # The original stop client races the late restart; its final status is not
    # part of this scenario's contract.
    :
fi
