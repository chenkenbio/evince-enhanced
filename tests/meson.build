test_env = environment()
test_env.set('EV_BACKENDS_DIR', join_paths(meson.project_build_root(), 'backend'))

test_cargs = [
  '-DEVINCE_COMPILATION',
]

local_uri_test = executable(
  'test-local-uri',
  'test-local-uri.c',
  include_directories: top_inc,
  dependencies: libevdocument_dep,
  c_args: test_cargs,
)
test(
  'local-uri-policy',
  local_uri_test,
)

if enable_viewer
  closed_tabs_test = executable(
    'test-closed-tabs',
    ['test-closed-tabs.c', '../shell/ev-closed-tabs.c'],
    include_directories: include_directories('../shell'),
    dependencies: glib_dep,
  )
  test(
    'closed-tab-stack',
    closed_tabs_test,
  )
endif

if enable_pdf
  pdf_annotations_test = executable(
    'test-pdf-annotations',
    'test-pdf-annotations.c',
    include_directories: top_inc,
    dependencies: [libevdocument_dep, cairo_pdf_dep],
    c_args: test_cargs,
  )
  test(
    'pdf-annotation-persistence',
    pdf_annotations_test,
    env: test_env,
  )

  if enable_viewer
    history_test = executable(
      'test-history',
      ['test-history.c', '../shell/ev-history.c'],
      include_directories: [top_inc, include_directories('../shell')],
      dependencies: [libevview_dep, cairo_pdf_dep],
      c_args: test_cargs,
    )
    test(
      'link-history',
      history_test,
      env: test_env,
    )

    view_history_test = executable(
      'test-view-history',
      'test-view-history.c',
      include_directories: top_inc,
      dependencies: [libevview_dep, cairo_pdf_dep, m_dep],
      c_args: test_cargs,
    )
    test(
      'view-link-history',
      view_history_test,
      env: test_env,
    )

    view_annotations_test = executable(
      'test-view-annotations',
      'test-view-annotations.c',
      include_directories: top_inc,
      dependencies: [libevview_dep, cairo_pdf_dep],
      c_args: test_cargs,
    )
    test(
      'view-selected-text-annotations',
      view_annotations_test,
      env: test_env,
    )
  endif
endif
