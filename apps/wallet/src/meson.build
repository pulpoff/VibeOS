glib = dependency('glib-2.0')
gtk = dependency('gtk4', version: '>=4.14')
vibeos = dependency('vibeos-1')
spongy = dependency('spongy-gtk-1')
gst = dependency('gstreamer-1.0', version: '>=1.22')
gstapp = dependency('gstreamer-app-1.0')
gstvideo = dependency('gstreamer-video-1.0')
m = meson.get_compiler('c').find_library('m')

wallet_store = static_library(
  'wallet-store',
  'wallet-store.c',
  dependencies: [glib],
  include_directories: include_directories('.'),
)

resources = import('gnome').compile_resources(
  'wallet-resources',
  '../data/wallet.gresource.xml',
  source_dir: '../data',
)

# the camera is opened and shown by the Camera app's own code
camera_inc = include_directories('../../camera/src')
camera = static_library(
  'wallet-camera',
  '../../camera/src/cam-devices.c',
  '../../camera/src/cam-pipeline.c',
  '../../camera/src/cam-shutdown.c',
  '../../camera/src/cam-startup.c',
  '../../camera/src/cam-viewfinder.c',
  c_args: ['-Wno-missing-field-initializers', '-Wno-sign-compare'],
  dependencies: [glib, gtk, vibeos, spongy, gst, gstapp, gstvideo, m],
  include_directories: camera_inc,
)

executable(
  'vibeos-wallet',
  'main.c',
  'wallet-add.c',
  'wallet-scan.c',
  'wallet-scan-image.c',
  'wallet-scan-text.c',
  resources,
  link_with: [wallet_store, camera],
  dependencies: [glib, gtk, vibeos, spongy, gst, gstvideo],
  include_directories: [include_directories('.'), camera_inc],
  install: true,
)

# what is read off a card, without a camera or tesseract
test('scan-text', executable('test-scan-text', '../tests/test-scan-text.c', 'wallet-scan-text.c',
                             dependencies: [glib], include_directories: include_directories('.')))

executable(
  'vibeos-walletd',
  'wallet-hce.c',
  link_with: wallet_store,
  dependencies: [glib],
  include_directories: include_directories('.'),
  install: true,
  install_dir: get_option('prefix') / 'libexec',
)
