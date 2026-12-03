#!/bin/sh
set -eu
CTL=$1
ctl() { "${CTL}" --socket "${NX_SOCKET_PATH}" "$@"; }

start_output="${NX_TEST_ROOT}/restart-limit-start.out"
if ctl start crash >"${start_output}" 2>&1; then
    echo "failing service start unexpectedly succeeded" >&2
    cat "${start_output}" >&2
    exit 1
else
    start_status=$?
fi
if [ "${start_status}" -ne 1 ]; then
    echo "restart-limit start returned ${start_status}, expected 1" >&2
    cat "${start_output}" >&2
    exit 1
fi
grep "state=FAILED" "${start_output}" >/dev/null

i=0
while [ "$i" -lt 80 ]; do
    state=$(ctl status crash)
    if printf '%s\n' "$state" | grep "state=FAILED" | grep "desired=STOPPED" >/dev/null; then
        if printf '%s\n' "$state" | grep "restarts=1" >/dev/null; then
            exit 0
        fi
    fi
    i=$((i + 1))
    sleep 0.1
done

echo "restart budget did not stop after one automatic restart" >&2
ctl inspect crash >&2
exit 1
