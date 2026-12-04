#!/bin/sh
set -eu
(
    trap ' : >"${NX_TEST_ROOT}/group-term-entered"; while [ ! -e "${NX_TEST_ROOT}/release-group" ]; do sleep 0.01; done' TERM
    while :; do sleep 1; done
) &
sleep 1
exit 0
