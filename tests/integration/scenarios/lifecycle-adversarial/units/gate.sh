#!/bin/sh
set -eu
phase=$1
: > "${NX_TEST_ROOT}/${phase}-entered"
i=0
while [ ! -e "${NX_TEST_ROOT}/release-${phase}" ]; do
    i=$((i + 1))
    [ "$i" -lt 1000 ] || exit 124
    sleep 0.01
done
