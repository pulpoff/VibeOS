#!/bin/sh
# closed-windows.sh SRC: gc.js's LetGoOfClosedWindows against stand-in windows (closed-windows.js beside it)
set -eu
src=$1
here=$(cd "$(dirname "$0")" && pwd)
t=$(mktemp -d)
trap 'rm -rf "${t:?}"' EXIT
cp "$src/gc.js" "$t/gc.js"
cp "$here/closed-windows.js" "$t/test.js"
status=0
gjs -m "$t/test.js" >"$t/out" 2>&1 || status=$?
cat "$t/out"
[ "$status" = 0 ] && ! grep -q CRITICAL "$t/out"
