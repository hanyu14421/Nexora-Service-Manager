#!/bin/sh
set -eu
CTL=$1
ctl() { "${CTL}" --socket "${NX_SOCKET_PATH}" "$@"; }
fail() { echo "lifecycle-adversarial: $*" >&2; exit 1; }
release_all() { touch "${NX_TEST_ROOT}/release-pre" "${NX_TEST_ROOT}/release-post" 2>/dev/null || :; }
wait_file() {
    path=$1
    i=0
    while [ "$i" -lt 200 ]; do
        [ -e "$path" ] && return 0
        i=$((i + 1))
        sleep 0.025
    done
    fail "timed out waiting for $path"
}
assert_job_generation() {
    expected=$1
    ctl inspect gated | awk -v expected="$expected" '
        { for (i = 1; i <= NF; ++i) {
            if ($i ~ /^gen=/) gen = substr($i, 5)
            if ($i ~ /^job=/) job = substr($i, 5)
        } }
        END {
            if (expected == "active") { if (job == "" || job == "0" || gen != job) exit 1 }
            else if (job != expected) exit 1
        }'
}
wait_state() {
    expected=$1
    i=0
    while [ "$i" -lt 200 ]; do
        if ctl status gated | grep "state=$expected" >/dev/null; then return 0; fi
        i=$((i + 1))
        sleep 0.025
    done
    ctl inspect gated >&2 || :
    fail "Unit did not reach $expected"
}
trap release_all EXIT
trap 'release_all; exit 1' HUP INT TERM

# P0: a timed-out START remains an in-flight operation; STOP must cancel it
# without allowing the old START to publish RUNNING later.
if ctl --timeout 250 start gated >"${NX_TEST_ROOT}/start-pre.out" 2>&1; then
    fail "START unexpectedly completed while ExecStartPre was blocked"
else
    rc=$?
fi
[ "$rc" -eq 3 ] || fail "blocked START returned $rc, expected timeout 3"
wait_file "${NX_TEST_ROOT}/pre-entered"
assert_job_generation active || fail "ExecStartPre job is not bound to the active generation"
ctl status gated | grep 'state=STARTING' >/dev/null || fail "pre-hook barrier did not retain STARTING"
ctl stop gated
wait_state STOPPED

# P1/P2: hold ExecStartPost across a client deadline, then release it. The
# generation must settle before a subsequent START is allowed to own the Unit.
rm -f "${NX_TEST_ROOT}/pre-entered" "${NX_TEST_ROOT}/post-entered" \
      "${NX_TEST_ROOT}/release-pre" "${NX_TEST_ROOT}/release-post"
(
    if ctl --timeout 250 start gated >"${NX_TEST_ROOT}/start-post.out" 2>&1; then
        rc=0
    else
        rc=$?
    fi
    printf '%s\n' "$rc" >"${NX_TEST_ROOT}/start-post.rc"
) &
client=$!
wait_file "${NX_TEST_ROOT}/pre-entered"
touch "${NX_TEST_ROOT}/release-pre"
wait_file "${NX_TEST_ROOT}/post-entered"
assert_job_generation active || fail "ExecStartPost job is not bound to the active generation"
ctl status gated | grep 'state=STARTING' >/dev/null || fail "post-hook barrier did not retain STARTING"

# P3: concurrent independent IPC requests must complete while a real hook
# remains blocked. The hook is released only after all probes have returned.
i=1
pids=
while [ "$i" -le 16 ]; do
    (ctl --timeout 1000 ping >/dev/null) &
    pids="$pids $!"
    i=$((i + 1))
done
for pid in $pids; do
    wait "$pid" || fail "concurrent IPC ping failed"
done
release_all
wait "$client" || :
[ "$(cat "${NX_TEST_ROOT}/start-post.rc")" -eq 3 ] ||
    fail "blocked ExecStartPost did not preserve the client timeout contract"
wait_state RUNNING
assert_job_generation 0 || fail "completed START still exposes a pending job generation"
ctl stop gated
wait_state STOPPED
ctl start gated
wait_state RUNNING
ctl stop gated
wait_state STOPPED
