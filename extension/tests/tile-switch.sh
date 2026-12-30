#!/bin/sh
# tile-switch.sh SOURCE_DIR: the quick settings switches that take a while (tileswitch.js), driven by tile-switch.js
# against stand-ins of NetworkManager, BlueZ and gsd's rfkill on a clock of the test's own. No shell, no bus, no
# device.
set -eu
src=$1
here=$(cd "$(dirname "$0")" && pwd)
t=$(mktemp -d)
trap 'rm -rf "${t:?}"' EXIT
cp "$src/tileswitch.js" "$t/"
cp "$here/tile-switch.js" "$t/test.js"
cd "$t"
gjs -m "$t/test.js"
