#!/bin/sh
# lazy-calendar.sh SRC: lazycalendar.js against a stand-in of the date menu's calendar (lazy-calendar.js beside it)
set -eu
src=$1
here=$(cd "$(dirname "$0")" && pwd)
t=$(mktemp -d)
trap 'rm -rf "${t:?}"' EXIT
cp "$src/lazycalendar.js" "$t/lazycalendar.js"
cp "$here/lazy-calendar.js" "$t/test.js"
gjs -m "$t/test.js"
