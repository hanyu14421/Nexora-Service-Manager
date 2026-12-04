#!/bin/sh
set -eu
: >"${NX_TEST_ROOT}/post-entered"
while [ ! -e "${NX_TEST_ROOT}/release-post" ]; do
    sleep 0.02
done
