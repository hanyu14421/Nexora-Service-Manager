#!/bin/sh
set -eu
CTL=$1
ctl() { "${CTL}" --socket "${NX_SOCKET_PATH}" "$@"; }

expect_state() {
    state=$1
    i=0
    while [ "$i" -lt 100 ]; do
        if ctl status demo | grep "state=$state" >/dev/null; then
            return 0
        fi
        i=$((i + 1))
        sleep 0.1
    done
    ctl status demo >&2
    echo "demo did not reach $state" >&2
    return 1
}

generation() {
    ctl inspect demo | sed -n 's/.*gen=\([0-9][0-9]*\).*/\1/p'
}

ctl ping >/dev/null
test -n "$(ctl version)"
ctl capabilities | grep "cgroup" >/dev/null
ctl capabilities | grep "pidfd=" >/dev/null
ctl start demo
expect_state RUNNING
ctl list | grep "demo" >/dev/null
ctl show demo | grep "name=demo" >/dev/null
gen1=$(generation)
ctl reload demo
expect_state RUNNING
gen_reload=$(generation)
test "$gen_reload" = "$gen1"

ctl restart demo
expect_state RUNNING
gen2=$(generation)
test "$gen2" -gt "$gen1"

ctl try-restart demo
expect_state RUNNING
gen3=$(generation)
test "$gen3" -gt "$gen2"

ctl stop demo
expect_state STOPPED
gen4=$(generation)
ctl try-restart demo
expect_state STOPPED
gen5=$(generation)
test "$gen5" = "$gen4"
