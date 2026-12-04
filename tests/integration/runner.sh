#!/bin/sh
set -eu

MANAGER=$1
CTL=$2
SCENARIOS=$3

run_scenario() (
    SCENARIO=$1
    ROOT=$(mktemp -d "${TMPDIR:-/tmp}/nx-igr-XXXXXX")
    MPID=

    cleanup() {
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
                echo "Manager exited with status ${manager_status} during scenario cleanup" >&2
                if [ -f "${ROOT}/manager.log" ]; then
                    cat "${ROOT}/manager.log" >&2
                fi
                cleanup_status=1
            fi
        fi
        if [ -f "${ROOT}/expect-manager-stop-order" ] &&
           { [ ! -f "${ROOT}/dependent-stop-ran" ] ||
             [ ! -f "${ROOT}/base-stop-ran" ]; }; then
            echo "Manager shutdown violated reverse Requires stop ordering" >&2
            if [ -f "${ROOT}/manager.log" ]; then
                cat "${ROOT}/manager.log" >&2
            fi
            cleanup_status=1
        fi
        if [ -f "${ROOT}/expect-manager-stop" ] &&
           [ ! -f "${ROOT}/manager-stop-ran" ]; then
            echo "Manager shutdown did not execute the active Unit's stop path" >&2
            if [ -f "${ROOT}/manager.log" ]; then
                cat "${ROOT}/manager.log" >&2
            fi
            if [ -f "${ROOT}/service.pid" ]; then
                service_pid=$(cat "${ROOT}/service.pid")
                if kill -0 "${service_pid}" 2>/dev/null; then
                    if ! kill -TERM "${service_pid}"; then
                        echo "failed to stop leaked service pid ${service_pid}" >&2
                        cleanup_status=1
                    fi
                fi
            fi
            cleanup_status=1
        fi
        if [ -n "${ROOT}" ] && [ -d "${ROOT}" ]; then
            if ! rm -rf "${ROOT}"; then
                echo "failed to remove scenario temporary directory ${ROOT}" >&2
                cleanup_status=1
            fi
        fi
        if [ "${cleanup_status}" -ne 0 ]; then
            exit 1
        fi
    }
    trap cleanup EXIT
    trap 'exit 1' HUP INT TERM

    mkdir -p "${ROOT}/units" "${ROOT}/boot" "${ROOT}/notify" "${ROOT}/cgroup"
    cp -R "${SCENARIO}/units/." "${ROOT}/units/"
    for unit_file in "${ROOT}"/units/*.service; do
        sed "s|@NX_TEST_ROOT@|${ROOT}|g" "${unit_file}" > "${unit_file}.tmp"
        mv "${unit_file}.tmp" "${unit_file}"
    done

    export NX_TEST_ROOT="${ROOT}"
    export NX_UNIT_FILE="${ROOT}/units"
    export NX_SOCKET_PATH="${ROOT}/control.sock"
    export NX_BOOT_DIR="${ROOT}/boot"
    export NX_CGROUP_ROOT="${ROOT}/cgroup"
    export NX_NOTIFY_DIR="${ROOT}/notify"

    "${MANAGER}" --serve >"${ROOT}/manager.log" 2>&1 &
    MPID=$!

    i=0
    while [ "${i}" -lt 100 ]; do
        if "${CTL}" --socket "${NX_SOCKET_PATH}" ping >/dev/null 2>&1; then
            break
        fi
        i=$((i + 1))
        sleep 0.1
    done
    if [ "${i}" -ge 100 ]; then
        echo "scenario $(basename "${SCENARIO}"): manager did not become ready" >&2
        cat "${ROOT}/manager.log" >&2
        exit 1
    fi

    if ! sh "${SCENARIO}/run.sh" "${CTL}"; then
        echo "scenario $(basename "${SCENARIO}") failed; manager log follows" >&2
        cat "${ROOT}/manager.log" >&2
        exit 1
    fi
    echo "scenario $(basename "${SCENARIO}"): ok"
)

failures=0
for scenario in "${SCENARIOS}"/*; do
    [ -d "${scenario}" ] || continue
    if run_scenario "${scenario}"; then
        :
    else
        failures=$((failures + 1))
    fi
done

if [ "${failures}" -ne 0 ]; then
    echo "${failures} integration scenario(s) failed" >&2
    exit 1
fi
