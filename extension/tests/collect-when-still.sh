#!/bin/sh
# collect-when-still.sh SRC: gc.js against a stand-in stage, on a bus of its own (collect-when-still.js beside it)
set -eu
src=$1
here=$(cd "$(dirname "$0")" && pwd)
t=$(mktemp -d)
trap 'rm -rf "${t:?}"' EXIT
cp "$src/gc.js" "$t/gc.js"
cp "$here/collect-when-still.js" "$t/test.js"
status=0
GIO_USE_VFS=local dbus-run-session -- gjs -m "$t/test.js" >"$t/out" 2>&1 || status=$?
cat "$t/out"
[ "$status" = 0 ] && ! grep -q CRITICAL "$t/out"
