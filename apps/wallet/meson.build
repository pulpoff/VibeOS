project(
  'vibeos-wallet', 'c',
  version: '0.1.0',
  meson_version: '>=1.0',
  default_options: [
    'warning_level=2',
    'c_std=gnu11',
    'buildtype=release',
  ],
)

add_project_arguments('-Wno-unused-parameter', language: 'c')

datadir = get_option('prefix') / get_option('datadir')
bindir = get_option('prefix') / get_option('bindir')
libexecdir = get_option('prefix') / 'libexec'

subdir('src')

install_data(
  'data/vibeos.Wallet.desktop',
  install_dir: datadir / 'applications',
)
install_data(
  'data/vibeos.Wallet.svg',
  install_dir: datadir / 'icons/hicolor/scalable/apps',
)
install_data(
  'data/vibeos.Wallet.metainfo.xml',
  install_dir: datadir / 'metainfo',
)
install_data(
  'data/vibeos-walletd.service',
  install_dir: get_option('prefix') / 'lib/systemd/system',
)

configure_file(
  input: 'data/vibeos.Wallet.service.in',
  output: 'vibeos.Wallet.service',
  configuration: configuration_data({'bindir': bindir}),
  install_dir: datadir / 'dbus-1/services',
)
