#!/bin/sh
# service.sh DAEMON SRCDIR: vibeos-timezone against stand-ins of ModemManager, timedated and the notification server
# (service.py) on a bus of the test's own. Skipped without dbus-run-session, glib-compile-schemas or python3-gi.
set -eu
command -v dbus-run-session > /dev/null && command -v glib-compile-schemas > /dev/null ||
  { echo "no dbus-run-session or glib-compile-schemas"; exit 77; }
python3 -I -c 'from gi.repository import Gio' 2> /dev/null || { echo "no python3-gi"; exit 77; }
exec dbus-run-session -- python3 -I "$2/tests/service.py" "$1" "$2"
