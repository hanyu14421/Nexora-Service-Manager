#!/bin/sh
set -eu
CTL=$1
ctl() { "${CTL}" --socket "${NX_SOCKET_PATH}" "$@"; }

ctl start base
ctl status base | grep "state=RUNNING" >/dev/null

cat > "${NX_UNIT_FILE}/invalid.service" <<'UNIT'
[Service]
ExecStart=relative/path
UNIT
reload_output="${NX_TEST_ROOT}/reload-invalid.out"
if ctl daemon-reload >"${reload_output}" 2>&1; then
    echo "daemon-reload accepted an invalid unit" >&2
    cat "${reload_output}" >&2
    exit 1
else
    reload_status=$?
fi
if [ "${reload_status}" -ne 1 ]; then
    echo "invalid daemon-reload returned ${reload_status}, expected 1" >&2
    cat "${reload_output}" >&2
    exit 1
fi
ctl status base | grep "state=RUNNING" >/dev/null
ctl list-units | grep "base" >/dev/null
rm "${NX_UNIT_FILE}/invalid.service"

cat > "${NX_UNIT_FILE}/extra.service" <<'UNIT'
[Service]
Type=simple
ExecStart=/bin/sleep 30
UNIT
rm "${NX_UNIT_FILE}/base.service"
reload_output="${NX_TEST_ROOT}/reload-running-removal.out"
if ctl daemon-reload >"${reload_output}" 2>&1; then
    echo "daemon-reload removed a running unit" >&2
    cat "${reload_output}" >&2
    exit 1
else
    reload_status=$?
fi
if [ "${reload_status}" -ne 1 ]; then
    echo "running-unit removal reload returned ${reload_status}, expected 1" >&2
    cat "${reload_output}" >&2
    exit 1
fi
ctl status base | grep "state=RUNNING" >/dev/null

ctl stop base
ctl daemon-reload
ctl list-units | grep "extra" >/dev/null
if ctl status base >/dev/null 2>&1; then
    echo "removed unit remains registered" >&2
    exit 1
else
    status_code=$?
fi
if [ "${status_code}" -ne 1 ]; then
    echo "removed unit status returned ${status_code}, expected 1" >&2
    exit 1
fi
