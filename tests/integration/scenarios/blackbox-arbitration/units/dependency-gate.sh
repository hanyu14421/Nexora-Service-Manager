#!/bin/sh
set -eu
ROOT=${0%/units/dependency-gate.sh}
: >"${ROOT}/dependency-start-entered"
while [ ! -e "${ROOT}/release-dependency-start" ]; do
    sleep 0.02
done
