#!/bin/sh
set -eu
ROOT=${0%/units/stop-gate.sh}
: >"${ROOT}/stop-entered"
while [ ! -e "${ROOT}/release-stop" ]; do
    sleep 0.02
done
