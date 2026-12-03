#!/bin/sh
set -eu
CTL=$1
ctl() { "${CTL}" --socket "${NX_SOCKET_PATH}" "$@"; }

output="${NX_TEST_ROOT}/delayed-start.out"
if ctl start delayed >"${output}" 2>&1; then
    echo "start reported success while the Unit was still STARTING" >&2
    cat "${output}" >&2
    exit 1
else
    status=$?
fi
if [ "${status}" -ne 1 ]; then
    echo "pending start returned ${status}, expected timeout exit status 1" >&2
    cat "${output}" >&2
    exit 1
fi
if ! grep "timed out" "${output}" >/dev/null ||
   ! grep "state=STARTING" "${output}" >/dev/null; then
    echo "pending start did not report an explicit STARTING timeout" >&2
    cat "${output}" >&2
    exit 1
fi

i=0
while [ "${i}" -lt 80 ]; do
    if ctl status delayed | grep "state=RUNNING" >/dev/null; then
        break
    fi
    i=$((i + 1))
    sleep 0.1
done
if [ "${i}" -ge 80 ]; then
    echo "delayed Unit did not finish starting after its pre-start command" >&2
    ctl inspect delayed >&2
    exit 1
fi

ctl stop delayed
i=0
while [ "${i}" -lt 50 ]; do
    if ctl status delayed | grep "state=STOPPED" >/dev/null; then
        exit 0
    fi
    i=$((i + 1))
    sleep 0.1
done
echo "delayed Unit did not stop cleanly" >&2
ctl inspect delayed >&2
exit 1
