#!/bin/sh
set -eu
CTL=$1
ctl() { "${CTL}" --socket "${NX_SOCKET_PATH}" "$@"; }

ctl start short >/dev/null 2>&1 || true

i=0
while [ "$i" -lt 100 ]; do
    state=$(ctl status short 2>/dev/null || true)
    if printf '%s\n' "$state" | grep "state=STOPPED" | grep "desired=STOPPED" | grep "restarts=1" >/dev/null; then
        exit 0
    fi
    i=$((i + 1))
    sleep 0.1
done

echo "Restart=always did not restart a clean exit exactly within its budget" >&2
ctl inspect short >&2 || true
exit 1
