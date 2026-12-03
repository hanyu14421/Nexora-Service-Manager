#!/bin/sh
set -eu
ROOT=${0%/units/mark-start.sh}
: >"${ROOT}/start-exec-ran"
exec /bin/sleep 300
