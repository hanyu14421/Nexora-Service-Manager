#!/bin/sh
set -eu
CTL=$1
ctl() { "${CTL}" --socket "${NX_SOCKET_PATH}" "$@"; }

start_output="${NX_TEST_ROOT}/failure-start.out"
if ctl start fail >"${start_output}" 2>&1; then
    echo "failing service start unexpectedly succeeded" >&2
    cat "${start_output}" >&2
    exit 1
else
    start_status=$?
fi
if [ "${start_status}" -ne 1 ]; then
    echo "failing service start returned ${start_status}, expected 1" >&2
    cat "${start_output}" >&2
    exit 1
fi
if ! grep "state=FAILED" "${start_output}" >/dev/null; then
    echo "start failure did not report the FAILED state" >&2
    cat "${start_output}" >&2
    exit 1
fi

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
    exit 1
fi

failures=$(ctl failures)
printf "%s\\n" "${failures}" | grep "failed=fail" >/dev/null
ctl reset-failed fail
status=$(ctl status fail)
printf "%s\\n" "${status}" | grep "state=STOPPED" >/dev/null
inspection=$(ctl inspect fail)
printf "%s\\n" "${inspection}" | grep "restarts=0" >/dev/null
failures=$(ctl failures)
if printf "%s\\n" "${failures}" | grep "failed=fail" >/dev/null; then
    echo "reset-failed left the Unit in the failure list" >&2
    exit 1
fi
