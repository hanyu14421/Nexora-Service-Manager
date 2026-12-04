#!/bin/sh
set -eu
test -f "${NX_TEST_ROOT}/dependent-stop-ran"
: > "${NX_TEST_ROOT}/base-stop-ran"
