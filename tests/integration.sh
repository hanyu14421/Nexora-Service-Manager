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
cat > "${ROOT}/units/linger.service" <<'UNIT'
[Unit]
Description=Lingering stop
[Service]
Type=simple
ExecStart=/bin/sleep 300
ExecStop=/bin/sleep 1
UNIT
cat > "${ROOT}/units/slow.service" <<'UNIT'
[Unit]
Description=Slow starter
[Service]
Type=simple
ExecStartPre=/bin/sleep 2
ExecStart=/bin/sleep 300
UNIT
cat > "${ROOT}/pre-one.sh" <<SH
#!/bin/sh
echo one >> "${ROOT}/pre-order"
SH
cat > "${ROOT}/pre-two.sh" <<SH
#!/bin/sh
echo two >> "${ROOT}/pre-order"
SH
cat > "${ROOT}/units/prechain.service" <<UNIT
[Service]
Type=simple
ExecStartPre=/bin/sh ${ROOT}/pre-one.sh
ExecStartPre=/bin/sh ${ROOT}/pre-two.sh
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

expect_status() {
    pid=$1
    expected=$2
    label=$3
    if wait "${pid}"; then
        actual=0
    else
        actual=$?
    fi
    if [ "${actual}" -ne "${expected}" ]; then
        echo "${label} exited with status ${actual}, expected ${expected}" >&2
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

# 多条 ExecStartPre 必须按文件中的顺序逐条执行，全部成功后才启动主进程
check "${CTL}" --socket "${NX_SOCKET_PATH}" start prechain
expect_state prechain RUNNING
pre_order=$(cat "${ROOT}/pre-order")
pre_expected=$(printf 'one\ntwo')
if [ "${pre_order}" != "${pre_expected}" ]; then
    echo "ExecStartPre order was: ${pre_order}" >&2
    exit 1
fi
check "${CTL}" --socket "${NX_SOCKET_PATH}" stop prechain
expect_state prechain STOPPED

# 仲裁：重复 start 必须幂等
check "${CTL}" --socket "${NX_SOCKET_PATH}" start app
expect_state app RUNNING
check "${CTL}" --socket "${NX_SOCKET_PATH}" start app
expect_state app RUNNING

# 仲裁：STOPPING 中收到 start，应在停止完成后重新启动
check "${CTL}" --socket "${NX_SOCKET_PATH}" start linger
expect_state linger RUNNING
"${CTL}" --socket "${NX_SOCKET_PATH}" stop linger >/dev/null 2>&1 &
stop_pid=$!
expect_state linger STOPPING
check "${CTL}" --socket "${NX_SOCKET_PATH}" start linger
expect_state linger RUNNING
expect_status "${stop_pid}" 1 "stop superseded by queued start"

# 仲裁：STOPPING 中收到 restart，合并为"停完再起"，不得拒绝
"${CTL}" --socket "${NX_SOCKET_PATH}" stop linger >/dev/null 2>&1 &
stop_pid=$!
expect_state linger STOPPING
check "${CTL}" --socket "${NX_SOCKET_PATH}" restart linger
expect_state linger RUNNING
expect_status "${stop_pid}" 1 "stop superseded by queued restart"
check "${CTL}" --socket "${NX_SOCKET_PATH}" stop linger
expect_state linger STOPPED

# 仲裁：STARTING 中收到 stop，必须受控取消并回到 STOPPED
"${CTL}" --socket "${NX_SOCKET_PATH}" start slow >"${ROOT}/slow-start.out" 2>&1 &
start_pid=$!
expect_state slow STARTING
expect_status "${start_pid}" 3 "start client deadline while STARTING"
check "${CTL}" --socket "${NX_SOCKET_PATH}" stop slow
expect_state slow STOPPED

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
# 仲裁：FAILED 上的显式 start 视为重试，仍受清理与限流约束
gen_before=$("${CTL}" --socket "${NX_SOCKET_PATH}" inspect fail | sed -nE 's/.*gen=([0-9]+).*/\1/p')
if "${CTL}" --socket "${NX_SOCKET_PATH}" start fail >/dev/null 2>&1; then
    echo "retry of failing service unexpectedly succeeded" >&2
    exit 1
fi
gen_after=$("${CTL}" --socket "${NX_SOCKET_PATH}" inspect fail | sed -nE 's/.*gen=([0-9]+).*/\1/p')
if [ "${gen_before}" = "${gen_after}" ]; then
    echo "retry did not start a new generation" >&2
    exit 1
fi
expect_state fail FAILED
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
