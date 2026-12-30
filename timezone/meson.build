# vibeos-timezone: the phone's time zone from the mobile network, as Android's "Use network-provided time zone"
# (vibeos-timezone.c); the choice (tz-pick.c) from Android's own tables (tz-tables.h, made by tools/tz-tables.py from
# AOSP's telephonylookup.txt and countryzones.txt) and tzdata's zone.tab
tz_deps = [dependency('gio-2.0', version: '>= 2.76')]
tz_pick = static_library('tz-pick', 'tz-pick.c', dependencies: tz_deps)
tz_daemon = executable('vibeos-timezone', 'vibeos-timezone.c', link_with: tz_pick, dependencies: tz_deps,
                       c_args: ['-DG_LOG_DOMAIN="vibeos-timezone"', '-DGETTEXT_PACKAGE="vibeos-timezone"',
                                '-DLOCALEDIR="@0@"'.format(get_option('prefix') / get_option('localedir'))],
                       install: true, install_dir: get_option('libexecdir'))
configure_file(input: 'data/vibeos-timezone.service.in', output: 'vibeos-timezone.service',
               configuration: {'path': get_option('prefix') / get_option('libexecdir') / 'vibeos-timezone'},
               install_dir: get_option('prefix') / 'lib' / 'systemd' / 'user')
install_data('data/vibeos.Timezone.gschema.xml', install_dir: get_option('datadir') / 'glib-2.0' / 'schemas')
subdir('po')

# the choice for a network's code and offset at fixed times, against this machine's tzdata (Build-Depends)
test('timezone-pick', executable('test-tz-pick', 'tests/test-tz-pick.c', link_with: tz_pick, dependencies: tz_deps,
                                 include_directories: include_directories('.')),
     env: ['G_DEBUG=fatal-warnings'])
# the service against stand-ins of ModemManager, timedated and the notifications on a bus of the test's own
# (tests/service.sh, tests/standin.py); skipped without dbus-run-session or python3-gi
test('timezone-service', find_program('sh'), args: [files('tests/service.sh'), tz_daemon, meson.current_source_dir()],
     timeout: 180, is_parallel: false)
