#!/bin/sh
set -eu
if [ ! -e "${NX_TEST_ROOT}/stop-post-first-started" ]; then
    : >"${NX_TEST_ROOT}/stop-post-first-started"
    printf '%s\n' "$$" >"${NX_TEST_ROOT}/stop-post.pid"
    : >"${NX_TEST_ROOT}/stop-post-entered"
    while [ ! -e "${NX_TEST_ROOT}/release-stop-post" ]; do
        sleep 0.025
    done
fi
