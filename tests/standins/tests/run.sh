#!/bin/sh
# run.sh SCRIPT: a test of the stand-ins with the system's python3, isolated (-I), from the runfiles' root.
set -e
cd "${TEST_SRCDIR:-.}/${TEST_WORKSPACE:-_main}" 2>/dev/null || true
export TMPDIR="${TEST_TMPDIR:-${TMPDIR:-/tmp}}"
exec /usr/bin/python3 -I "$1"
