#!/bin/sh
set -eu

# Only the first start is blocked. The PID remains stable across exec, letting
# the scenario verify that STOPPED is not published while the old hook is owned.
if [ ! -e "${NX_TEST_ROOT}/post-first-started" ]; then
    : > "${NX_TEST_ROOT}/post-first-started"
    printf '%s\n' "$$" > "${NX_TEST_ROOT}/post.pid"
    : > "${NX_TEST_ROOT}/post-entered"
    exec /bin/sleep 300
fi

exit 0
