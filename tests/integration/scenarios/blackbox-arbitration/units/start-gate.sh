#!/bin/sh
set -eu
ROOT=${0%/units/start-gate.sh}
: >"${ROOT}/start-entered"
while [ ! -e "${ROOT}/release-start" ]; do
    sleep 0.02
done
