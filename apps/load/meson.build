project('vibeos-load', 'c', version: '1.0', meson_version: '>= 1.0',
        default_options: ['warning_level=2', 'c_std=gnu11', 'buildtype=release'])
libexecdir = get_option('prefix') / get_option('libexecdir')
add_project_arguments('-Wno-unused-parameter', '-Wno-missing-field-initializers',
                      '-DGETTEXT_PACKAGE="vibeos-load"', '-DG_LOG_DOMAIN="vibeos-load"',
                      '-DLOCALEDIR="@0@"'.format(get_option('prefix') / get_option('localedir')),
                      '-DLIBEXECDIR="@0@"'.format(libexecdir), language: 'c')

gnome = import('gnome')
i18n = import('i18n')
gio = [dependency('gio-2.0', version: '>= 2.76'), dependency('gio-unix-2.0')]
m = meson.get_compiler('c').find_library('m')
bindir = get_option('prefix') / get_option('bindir')
datadir = get_option('prefix') / get_option('datadir')
src = include_directories('src')

# what the tabs show, read from /proc and /sys under a root the tests point at their fixtures, and the actions on a
# process: no GTK, so the tests link it alone
core = static_library('load-core', 'src/load-sys.c', 'src/load-procs.c', 'src/load-fs.c', 'src/load-format.c',
                      'src/load-prefs.c', 'src/load-act.c', 'src/load-icons.c',
                      dependencies: [gio, m])

gtk = dependency('gtk4', version: '>= 4.14')
resources = gnome.compile_resources('load-resources', 'src/load.gresource.xml', source_dir: ['src', 'data'])
executable('vibeos-load', 'src/load-main.c', 'src/load-window.c', 'src/load-graph.c', 'src/load-resources.c',
           'src/load-proc-page.c', 'src/load-proc-sheet.c', 'src/load-fs-page.c', resources,
           link_with: core, install: true,
           dependencies: [gio, m, gtk, dependency('vibeos-1'), dependency('spongy-gtk-1')])

# another user's process (and a higher priority): the helper pkexec runs, after polkit asked (org.vibeos.load.policy)
helper = executable('vibeos-load-helper', 'src/load-helper.c', install: true, install_dir: get_option('libexecdir'))
policy = configuration_data({'libexecdir': libexecdir})
configure_file(input: 'data/org.vibeos.load.policy.in', output: 'org.vibeos.load.policy', configuration: policy,
               install_dir: datadir / 'polkit-1' / 'actions')

unit = configuration_data({'bindir': bindir})
configure_file(input: 'data/vibeos.Load.service.in', output: 'vibeos.Load.service',
               configuration: unit, install_dir: datadir / 'dbus-1/services')
i18n.merge_file(input: 'data/vibeos.Load.desktop.in', output: 'vibeos.Load.desktop', type: 'desktop',
                po_dir: 'po', install: true, install_dir: datadir / 'applications')
install_data('data/vibeos.Load.svg', install_dir: datadir / 'icons/hicolor/scalable/apps')
gnome.post_install(gtk_update_icon_cache: true, update_desktop_database: true)

# the translations, and their checks
subdir('po')

test_env = ['LANG=C.UTF-8', 'LANGUAGE=', 'LC_ALL=', 'LC_NUMERIC=', 'LC_MESSAGES=',
            'LOAD_FIXTURES=' + meson.current_source_dir() / 'tests/fixtures']
foreach name : ['load-sys', 'load-procs', 'load-fs', 'load-format', 'load-prefs']
  test(name, executable('test-' + name, 'tests/test-' + name + '.c', include_directories: src, link_with: core,
                        dependencies: [gio, m]),
       env: test_env)
endforeach
# the helper's checks of what it is asked, as root in a user namespace of the test's own (unshare -r: skipped where
# that is not allowed), against processes the test starts
test('load-helper', executable('test-load-helper', 'tests/test-load-helper.c', dependencies: [gio]),
     args: [helper.full_path()], depends: helper, env: test_env, timeout: 60)
