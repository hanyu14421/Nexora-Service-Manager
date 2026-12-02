#!/bin/sh
set -eu
CTL=$1
ctl() { "${CTL}" --socket "${NX_SOCKET_PATH}" "$@"; }

ctl enable boot
ctl is-enabled boot >/dev/null
test -f "${NX_BOOT_DIR}/boot"
ctl disable boot
if ctl is-enabled boot >/dev/null 2>&1; then
    echo "unit remained enabled after disable" >&2
    exit 1
fi
test ! -e "${NX_BOOT_DIR}/boot"
