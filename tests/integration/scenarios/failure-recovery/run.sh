#!/bin/sh
set -eu
CTL=$1
ctl() { "${CTL}" --socket "${NX_SOCKET_PATH}" "$@"; }

ctl start fail >/dev/null 2>&1 || true

i=0
while [ "$i" -lt 100 ]; do
    if ctl status fail | grep "state=FAILED" >/dev/null; then
        break
    fi
    i=$((i + 1))
    sleep 0.1
done
if [ "$i" -ge 100 ]; then
    echo "failing service did not reach FAILED" >&2
    ctl status fail >&2 || true
    exit 1
fi

ctl failures | grep "failed=fail" >/dev/null
ctl reset-failed fail
ctl status fail | grep "state=STOPPED" >/dev/null
ctl inspect fail | grep "restarts=0" >/dev/null
if ctl failures | grep "failed=fail" >/dev/null; then
    echo "reset-failed left the Unit in the failure list" >&2
    exit 1
fi
