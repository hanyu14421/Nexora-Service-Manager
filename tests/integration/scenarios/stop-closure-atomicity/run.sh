#!/bin/sh
set -eu
CTL=$1
fail() { echo "stop-closure-atomicity: $*" >&2; exit 1; }
ctl() { "${CTL}" --socket "${NX_SOCKET_PATH}" "$@"; }

# The graph validator accepts this 10-Unit Requires chain (registry capacity is
# 16), while the Manager's closure planner intentionally caps traversal depth
# at 8. Start the leaf so every Unit in the chain is genuinely RUNNING.
ctl start depth-09
for i in 00 01 02 03 04 05 06 07 08 09; do
    unit="depth-${i}"
    ctl status "${unit}" | grep 'state=RUNNING' >/dev/null ||
        fail "${unit} did not start"
    ctl status "${unit}" | grep 'desired=RUNNING' >/dev/null ||
        fail "${unit} did not retain RUNNING intent before rejection"
done

# Both STOP and RESTART must reject the same over-depth closure before
# publishing any root desired state or dependent scheduling intent.
if ctl restart depth-00 >"${NX_TEST_ROOT}/restart.out" 2>&1; then
    fail "restart accepted a closure deeper than the supported bound"
fi
for i in 00 01 02 03 04 05 06 07 08 09; do
    unit="depth-${i}"
    ctl status "${unit}" | grep 'state=RUNNING' >/dev/null ||
        fail "${unit} changed state after rejected restart"
    ctl status "${unit}" | grep 'desired=RUNNING' >/dev/null ||
        fail "${unit} desired changed after rejected restart"
done

if ctl stop depth-00 >"${NX_TEST_ROOT}/stop.out" 2>&1; then
    fail "stop accepted a closure deeper than the supported bound"
fi
for i in 00 01 02 03 04 05 06 07 08 09; do
    unit="depth-${i}"
    ctl status "${unit}" | grep 'state=RUNNING' >/dev/null ||
        fail "${unit} changed state after rejected closure"
    ctl status "${unit}" | grep 'desired=RUNNING' >/dev/null ||
        fail "${unit} desired state changed after rejected closure"
done

echo "stop-closure-atomicity: all scenarios passed"
