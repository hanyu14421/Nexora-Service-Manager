#!/bin/sh
set -eu

# Hold only the first generation. The second invocation is a positive marker
# that the queued START did not run until the old Hook had been collected.
if [ ! -e "${NX_TEST_ROOT}/pre-first-started" ]; then
    : >"${NX_TEST_ROOT}/pre-first-started"
    printf '%s\n' "$$" >"${NX_TEST_ROOT}/pre.pid"
    : >"${NX_TEST_ROOT}/pre-entered"
    exec /bin/sleep 300
fi

: >"${NX_TEST_ROOT}/pre-second-entered"
