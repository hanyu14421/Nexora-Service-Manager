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
ctl status gated | grep 'state=STARTING' >/dev/null || fail "pre-hook barrier did not retain STARTING"
ctl stop gated
wait_state STOPPED

# P1/P2: hold ExecStartPost across a client timeout, then release it and race
# STOP followed by a fresh START. The previous generation must not complete
# or overwrite the newly accepted operation.
rm -f "${NX_TEST_ROOT}/pre-entered" "${NX_TEST_ROOT}/post-entered" \
      "${NX_TEST_ROOT}/release-pre" "${NX_TEST_ROOT}/release-post"
(ctl --timeout 250 start gated >"${NX_TEST_ROOT}/start-post.out" 2>&1 || : ) &
client=$!
wait_file "${NX_TEST_ROOT}/pre-entered"
touch "${NX_TEST_ROOT}/release-pre"
wait_file "${NX_TEST_ROOT}/post-entered"
ctl status gated | grep 'state=STARTING' >/dev/null || fail "post-hook barrier did not retain STARTING"
release_all
wait "$client" || :
wait_state RUNNING
ctl stop gated
wait_state STOPPED
ctl start gated
wait_state RUNNING
ctl stop gated
wait_state STOPPED

# P3: independent IPC clients must continue to make progress while lifecycle
# transitions and cleanup are being driven. Every probe has a bounded timeout.
i=1
while [ "$i" -le 16 ]; do
    (ctl --timeout 1000 ping >/dev/null) &
    i=$((i + 1))
done
wait
