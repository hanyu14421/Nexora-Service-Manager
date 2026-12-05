#!/bin/sh
set -eu

# Park only the first stop. A START arriving during this barrier must remain
# queued until the Manager has completed the old STOP operation.
if [ ! -e "${NX_TEST_ROOT}/stop-post-first-started" ]; then
    : > "${NX_TEST_ROOT}/stop-post-first-started"
    printf '%s\n' "$$" > "${NX_TEST_ROOT}/stop-post.pid"
    : > "${NX_TEST_ROOT}/stop-post-entered"
    while [ ! -e "${NX_TEST_ROOT}/release-stop-post" ]; do
        sleep 0.025
    done
fi

exit 0
