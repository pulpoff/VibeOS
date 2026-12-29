glib = dependency('glib-2.0')
gtk = dependency('gtk4', version: '>=4.14')
vibeos = dependency('vibeos-1')
spongy = dependency('spongy-gtk-1')
gst = dependency('gstreamer-1.0', version: '>=1.22')
gstapp = dependency('gstreamer-app-1.0')
gstvideo = dependency('gstreamer-video-1.0')
pixbuf = dependency('gdk-pixbuf-2.0')

wallet_store = static_library(
  'wallet-store',
  'wallet-store.c',
  dependencies: [glib],
  include_directories: include_directories('.'),
)

executable(
  'vibeos-wallet',
  'main.c',
  'wallet-scan.c',
  link_with: wallet_store,
  dependencies: [glib, gtk, vibeos, spongy, gst, gstapp, gstvideo, pixbuf],
  include_directories: include_directories('.'),
  install: true,
)

executable(
  'vibeos-walletd',
  'wallet-hce.c',
  link_with: wallet_store,
  dependencies: [glib],
  include_directories: include_directories('.'),
  install: true,
  install_dir: get_option('prefix') / 'libexec',
)
