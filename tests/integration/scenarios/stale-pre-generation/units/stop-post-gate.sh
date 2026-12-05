#!/bin/sh
set -eu
if [ ! -e "${NX_TEST_ROOT}/stop-post-first-started" ]; then
    : >"${NX_TEST_ROOT}/stop-post-first-started"
    printf '%s\n' "$$" >"${NX_TEST_ROOT}/stop-post.pid"
    : >"${NX_TEST_ROOT}/stop-post-entered"
    exec /bin/sleep 300
fi
