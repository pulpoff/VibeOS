project(
  'vibeos-esim', 'c',
  version: '0.1.0',
  meson_version: '>=1.0',
  default_options: [
    'warning_level=2',
    'c_std=gnu11',
    'buildtype=release',
  ],
)

add_project_arguments('-Wno-unused-parameter', '-Wno-missing-field-initializers', language: 'c')

datadir = get_option('prefix') / get_option('datadir')
bindir = get_option('prefix') / get_option('bindir')
libexecdir = get_option('prefix') / get_option('libexecdir')

add_project_arguments('-DESIM_CTL="@0@"'.format(bindir / 'vibeos-esimctl'), language: 'c')

deps = [
  dependency('gtk4', version: '>= 4.14'),
  dependency('vibeos-1'),
  dependency('spongy-gtk-1'),
  dependency('json-glib-1.0'),
]

executable(
  'vibeos-esim',
  'src/main.c',
  dependencies: deps,
  install: true,
)

install_data(
  'backend/vibeos-esimctl',
  install_dir: bindir,
  install_mode: 'rwxr-xr-x',
)
install_data(
  'backend/uim_remote_bridge.py',
  'backend/freeeuicc_stdio.py',
  'backend/run_lpac_stdio.py',
  install_dir: libexecdir / 'vibeos-esim',
  install_mode: 'rwxr-xr-x',
)

install_data(
  'data/vibeos.Esim.desktop',
  install_dir: datadir / 'applications',
)
install_data(
  'data/vibeos.Esim.svg',
  install_dir: datadir / 'icons/hicolor/scalable/apps',
)
install_data(
  'data/vibeos.Esim.metainfo.xml',
  install_dir: datadir / 'metainfo',
)

configure_file(
  input: 'data/vibeos.Esim.service.in',
  output: 'vibeos.Esim.service',
  configuration: configuration_data({'bindir': bindir}),
  install_dir: datadir / 'dbus-1/services',
)

configure_file(
  input: 'data/vibeos-esimd.service.in',
  output: 'vibeos-esimd.service',
  configuration: configuration_data({'bindir': bindir}),
  install_dir: get_option('prefix') / 'lib/systemd/user',
)
