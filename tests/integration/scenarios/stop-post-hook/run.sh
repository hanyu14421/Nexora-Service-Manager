#!/bin/sh
set -eu
CTL=$1
ctl() { "${CTL}" --socket "${NX_SOCKET_PATH}" "$@"; }

ctl start post
ctl status post | grep "state=RUNNING" >/dev/null
ctl stop post
ctl status post | grep "state=STOPPED" >/dev/null

i=0
while [ "$i" -lt 50 ]; do
    if [ -f "${NX_TEST_ROOT}/stop-post-ran" ]; then
        break
    fi
    i=$((i + 1))
    sleep 0.1
done

if [ ! -f "${NX_TEST_ROOT}/stop-post-ran" ]; then
    echo "ExecStopPost did not run after stop completion" >&2
    exit 1
fi

ctl start post-fail
ctl stop post-fail
ctl status post-fail | grep "state=STOPPED" >/dev/null
