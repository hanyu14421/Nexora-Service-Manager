#!/bin/sh
set -eu
ROOT=${0%/units/dependency-stop-gate.sh}
: >"${ROOT}/base-stop-entered"
while [ ! -e "${ROOT}/release-base-stop" ]; do
    sleep 0.02
done
