#!/bin/sh
set -eu
CTL=$1
ctl() { "${CTL}" --socket "${NX_SOCKET_PATH}" "$@"; }

start_output="${NX_TEST_ROOT}/restart-always-start.out"
if ctl start short >"${start_output}" 2>&1; then
    :
else
    start_status=$?
    echo "Restart=always initial start returned ${start_status}" >&2
    cat "${start_output}" >&2
    exit 1
fi
grep "state=RUNNING" "${start_output}" >/dev/null

i=0
while [ "$i" -lt 100 ]; do
    state=$(ctl status short)
    if printf '%s\n' "$state" | grep "state=STOPPED" | grep "desired=STOPPED" | grep "restarts=1" >/dev/null; then
        exit 0
    fi
    i=$((i + 1))
    sleep 0.1
done

echo "Restart=always did not restart a clean exit exactly within its budget" >&2
ctl inspect short >&2
exit 1
