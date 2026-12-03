#!/bin/sh
set -eu

MANAGER=$1
CTL=$2

ROOT=$(mktemp -d)
MPID=
cleanup() {
    original_status=$?
    trap - EXIT
    cleanup_status=0
    if [ -n "${MPID}" ]; then
        if kill -0 "${MPID}" 2>/dev/null; then
            if ! kill -TERM "${MPID}"; then
                echo "failed to send SIGTERM to Manager pid ${MPID}" >&2
                cleanup_status=1
            fi
        fi
        if wait "${MPID}"; then
            :
        else
            manager_status=$?
            echo "Manager exited with status ${manager_status} during cleanup" >&2
            cat "${ROOT}/manager.log" >&2
            cleanup_status=1
        fi
    fi
    if ! rm -rf "${ROOT}"; then
        echo "failed to remove integration temporary directory ${ROOT}" >&2
        cleanup_status=1
    fi
    if [ "${cleanup_status}" -ne 0 ]; then
        exit 1
    fi
    exit "${original_status}"
}
trap cleanup EXIT
trap 'exit 1' INT TERM

mkdir -p "${ROOT}/units" "${ROOT}/boot"
cat > "${ROOT}/units/base.service" <<'UNIT'
[Unit]
Description=Base worker
[Service]
Type=simple
ExecStart=/bin/sleep 300
UNIT
cat > "${ROOT}/units/app.service" <<'UNIT'
[Unit]
Description=Application
Requires=base
After=base
[Service]
Type=simple
ExecStart=/bin/sleep 300
UNIT
cat > "${ROOT}/units/fail.service" <<'UNIT'
[Service]
Type=simple
ExecStart=/bin/false
Restart=none
UNIT

export NX_UNIT_FILE="${ROOT}/units"
export NX_SOCKET_PATH="${ROOT}/control.sock"
export NX_BOOT_DIR="${ROOT}/boot"
export NX_CGROUP_ROOT="${ROOT}/cgroup"
export NX_NOTIFY_DIR="${ROOT}/notify"

"${MANAGER}" --serve >"${ROOT}/manager.log" 2>&1 &
MPID=$!

i=0
while [ "$i" -lt 100 ]; do
    if "${CTL}" --socket "${NX_SOCKET_PATH}" ping >/dev/null 2>&1; then
        break
    fi
    i=$((i + 1))
    sleep 0.1
done
if [ "$i" -ge 100 ]; then
    echo "manager did not become ready" >&2
    cat "${ROOT}/manager.log" >&2
    exit 1
fi

check() {
    if ! "$@"; then
        echo "command failed: $*" >&2
        exit 1
    fi
}

expect_state() {
    unit=$1
    state=$2
    i=0
    while [ "$i" -lt 100 ]; do
        if "${CTL}" --socket "${NX_SOCKET_PATH}" status "${unit}" | grep "state=${state}"; then
            return 0
        fi
        i=$((i + 1))
        sleep 0.1
    done
    echo "${unit} did not reach ${state}" >&2
    "${CTL}" --socket "${NX_SOCKET_PATH}" status "${unit}" >&2
    exit 1
}

check "${CTL}" --socket "${NX_SOCKET_PATH}" list-units
check "${CTL}" --socket "${NX_SOCKET_PATH}" start app
expect_state app RUNNING
expect_state base RUNNING
check "${CTL}" --socket "${NX_SOCKET_PATH}" is-active app
if ! "${CTL}" --socket "${NX_SOCKET_PATH}" list-dependencies app | grep "requires=base" >/dev/null; then
    echo "dependency output missing" >&2
    exit 1
fi
check "${CTL}" --socket "${NX_SOCKET_PATH}" restart base
expect_state base RUNNING
# 依赖者必须随被依赖者重启回到 RUNNING，而不是被永久断开
expect_state app RUNNING
check "${CTL}" --socket "${NX_SOCKET_PATH}" stop app
expect_state app STOPPED
check "${CTL}" --socket "${NX_SOCKET_PATH}" stop base
expect_state base STOPPED

failure_output="${ROOT}/failure-start.out"
if "${CTL}" --socket "${NX_SOCKET_PATH}" start fail >"${failure_output}" 2>&1; then
    echo "failing service start unexpectedly succeeded" >&2
    cat "${failure_output}" >&2
    exit 1
else
    failure_status=$?
fi
if [ "${failure_status}" -ne 1 ]; then
    echo "failing service start returned ${failure_status}, expected 1" >&2
    cat "${failure_output}" >&2
    exit 1
fi
grep "state=FAILED" "${failure_output}" >/dev/null
inspection=$("${CTL}" --socket "${NX_SOCKET_PATH}" inspect fail)
printf "%s\n" "${inspection}" | grep "state=FAILED" >/dev/null
expect_state fail FAILED
if ! "${CTL}" --socket "${NX_SOCKET_PATH}" failures | grep "failed=fail" >/dev/null; then
    echo "failure list missing" >&2
    exit 1
fi
check "${CTL}" --socket "${NX_SOCKET_PATH}" reset-failed fail
expect_state fail STOPPED

check "${CTL}" --socket "${NX_SOCKET_PATH}" daemon-reload
check "${CTL}" --socket "${NX_SOCKET_PATH}" enable base
check "${CTL}" --socket "${NX_SOCKET_PATH}" is-enabled base
check "${CTL}" --socket "${NX_SOCKET_PATH}" disable base
if "${CTL}" --socket "${NX_SOCKET_PATH}" is-enabled base >/dev/null 2>&1; then
    echo "base should be disabled" >&2
    exit 1
fi

echo "integration ok"
