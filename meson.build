project(
  'xorg-video-wildcat',
  ['c', 'cpp'],
  version: '0.1.3',
  meson_version: '>= 0.60',
  default_options: [
    'buildtype=debug',
    'c_std=gnu11',
    'cpp_std=c++23',
    'warning_level=3',
    'werror=true',
    'b_lto=false',
  ],
)

# The Xorg SDK contains deprecated compatibility inlines with intentionally
# unused parameters.  Keep warnings-as-errors for our code without promoting
# those SDK headers to build failures.
add_project_arguments(
  '-Wno-unused-parameter',
  '-Wno-pedantic',
  language: 'c',
)

xorg_dep = dependency('xorg-server', version: '>= 21.1')
libdrm_dep = dependency('libdrm', version: '>= 2.4.89')
pixman_dep = dependency('pixman-1')
# The DRM interface is the kernel driver's to define; xvr-1200-drm-dev installs it.
xvr1200_drm_dep = dependency('xvr-1200-drm', version: '>= 1.55')

inc = include_directories('include', 'src')

libwildcat = static_library(
  'wildcat',
  files(
    'lib/wildcat_device.c',
    'lib/wildcat_bo.c',
    'lib/wildcat_dirty.c',
    'lib/wildcat_2d.c',
    'lib/wildcat_endian.c',
  ),
  include_directories: inc,
  dependencies: [libdrm_dep, xvr1200_drm_dep],
  install: true,
)

install_headers(
  'include/wildcat/wildcat.h',
  subdir: 'wildcat',
)

shared_module(
  'wildcat_drv',
  files(
    'src/wildcat_driver.c',
    'src/wildcat_kms.c',
    'src/wildcat_screen.c',
    'src/wildcat_exa.c',
    'src/wildcat_pixmap.c',
    'src/wildcat_dri2.c',
    'src/wildcat_dri3.c',
    'src/wildcat_present.c',
    'src/wildcat_x11.c',
    'src/wildcat_cursor.c',
    'src/wildcat_options.c',
  ),
  name_prefix: '',
  include_directories: inc,
  dependencies: [xorg_dep, libdrm_dep, pixman_dep, xvr1200_drm_dep],
  link_with: libwildcat,
  install: true,
  install_dir: join_paths(get_option('libdir'), 'xorg/modules/drivers'),
)

# Autoconfiguration: match the "wildcat" DRM driver so a config-less Xorg
# picks this DDX instead of glint/modesetting (see conf/10-wildcat.conf).
install_data(
  'conf/10-wildcat.conf',
  install_dir: join_paths(get_option('datadir'), 'X11/xorg.conf.d'),
)

subdir('tests')
