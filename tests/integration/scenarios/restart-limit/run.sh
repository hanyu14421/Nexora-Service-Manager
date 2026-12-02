#!/bin/sh
set -eu
CTL=$1
ctl() { "${CTL}" --socket "${NX_SOCKET_PATH}" "$@"; }

ctl start crash >/dev/null 2>&1 || true

i=0
while [ "$i" -lt 80 ]; do
    state=$(ctl status crash 2>/dev/null || true)
    if printf '%s\n' "$state" | grep "state=FAILED" | grep "desired=STOPPED" >/dev/null; then
        if printf '%s\n' "$state" | grep "restarts=1" >/dev/null; then
            exit 0
        fi
    fi
    i=$((i + 1))
    sleep 0.1
done

echo "restart budget did not stop after one automatic restart" >&2
ctl inspect crash >&2 || true
exit 1
