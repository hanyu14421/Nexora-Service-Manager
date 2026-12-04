#!/bin/sh
set -eu
CTL=$1
ctl() { "${CTL}" --socket "${NX_SOCKET_PATH}" "$@"; }
fail() { echo "manager-exit-responsiveness: $*" >&2; exit 1; }
release_group() { touch "${NX_TEST_ROOT}/release-group" 2>/dev/null || :; }

trap release_group EXIT
trap 'release_group; exit 1' HUP INT TERM

ctl start orphan-group
i=0
while [ "$i" -lt 240 ]; do
    [ -e "${NX_TEST_ROOT}/group-term-entered" ] && break
    i=$((i + 1))
    sleep 0.025
done
[ "$i" -lt 240 ] || fail "service process group never entered exit cleanup"

# The Manager must keep servicing independent IPC while an exited main process
# has surviving group members. Exit cleanup belongs in the event-driven cleanup
# path, not a synchronous multi-hundred-millisecond wait on the IPC thread.
if ctl --timeout 150 ping >/dev/null 2>&1; then
    :
else
    status=$?
    fail "Manager stopped servicing ping during process-group cleanup (exit $status)"
fi

release_group
i=0
while [ "$i" -lt 120 ]; do
    if ctl status orphan-group | grep "state=STOPPED" >/dev/null; then
        exit 0
    fi
    i=$((i + 1))
    sleep 0.025
done
ctl inspect orphan-group >&2 || :
fail "orphan process group cleanup did not converge"
