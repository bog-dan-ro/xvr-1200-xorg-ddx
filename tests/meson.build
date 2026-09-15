unit_bo = executable(
  'wildcat-unit-bo',
  'unit/test_bo.c',
  include_directories: inc,
  dependencies: libdrm_dep,
  link_with: libwildcat,
)
test('wildcat-unit-bo', unit_bo)

unit_uapi = executable(
  'wildcat-unit-uapi',
  'unit/test_uapi_layout.c',
  include_directories: inc,
  dependencies: libdrm_dep,
)
test('wildcat-unit-uapi', unit_uapi)

x11_dep = dependency('x11')
xext_dep = dependency('xext')
xrandr_dep = dependency('xrandr')
xcb_dep = dependency('xcb')
xcb_dri3_dep = dependency('xcb-dri3')
xcb_present_dep = dependency('xcb-present')
xcursor_dep = dependency('xcursor')

executable(
  'wildcat-pattern-compare',
  'xorg/pattern_compare.c',
  dependencies: [x11_dep, xext_dep],
)

executable(
  'wildcat-dri3-prime-pixmap',
  'xorg/dri3_prime_pixmap.c',
  include_directories: inc,
  dependencies: [libdrm_dep, xcb_dep, xcb_dri3_dep],
  link_with: libwildcat,
)

executable(
  'wildcat-present-copy',
  'xorg/present_copy.c',
  dependencies: [xcb_dep, xcb_present_dep],
)

executable(
  'wildcat-present-request-alignment',
  'xorg/present_request_alignment.c',
  dependencies: [xcb_dep, xcb_present_dep],
)

executable(
  'wildcat-cursor-oracle',
  'xorg/cursor_oracle.c',
  dependencies: [x11_dep, xcursor_dep],
)

executable(
  'wildcat-randr-resize',
  'xorg/randr_resize.c',
  dependencies: [x11_dep, xrandr_dep],
)

qt6_widgets_dep = dependency(
  'qt6',
  modules: ['Core', 'Gui', 'Widgets'],
  required: false,
)

if qt6_widgets_dep.found()
  executable(
    'wildcat-qt6-workload',
    'workloads/qt6/main.cpp',
    dependencies: qt6_widgets_dep,
  )
  executable(
    'wildcat-qt6-complex-workload',
    'workloads/qt6/complex.cpp',
    dependencies: qt6_widgets_dep,
  )
endif

python3 = import('python').find_installation()
test(
  'wildcat-xtrace-parser',
  python3,
  args: files('tools/test_xtrace_hist.py'),
)
test(
  'wildcat-perf-report-parser',
  python3,
  args: files('tools/test_perf_report.py'),
)

fs = import('fs')
canonical_uapi = join_paths(
  meson.project_source_root(),
  '..',
  'drm-wildcat',
  'wildcat_drm.h',
)
if fs.exists(canonical_uapi)
  test(
    'wildcat-uapi-sync',
    python3,
    args: [
      files('tools/test_uapi_sync.py'),
      join_paths(
        meson.project_source_root(),
        'include',
        'wildcat',
        'wildcat_drm.h',
      ),
      canonical_uapi,
    ],
  )
else
  warning('canonical drm-wildcat UAPI unavailable; sync test not registered')
endif

executable(
  'wildcat-mem-bench',
  'bench/wildcat_mem_bench.c',
  include_directories: inc,
  dependencies: libdrm_dep,
  link_with: libwildcat,
)

executable(
  'wildcat-scanout-bench',
  'bench/wildcat_scanout_bench.c',
  include_directories: inc,
  dependencies: libdrm_dep,
  link_with: libwildcat,
)

executable(
  'wildcat-pixman-bench',
  'bench/wildcat_pixman_bench.c',
  dependencies: pixman_dep,
)

executable(
  'wildcat-bar-bench',
  'bench/wildcat_bar_bench.c',
)

executable(
  'wildcat-prime-test',
  'blade/wildcat_prime_test.c',
  include_directories: inc,
  dependencies: libdrm_dep,
  link_with: libwildcat,
)
