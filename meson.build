project('sanbot', 'cpp',
  version: '0.9.0',
  license: 'GPL-2.0-or-later',
  default_options: [
    'cpp_std=c++20',
    'warning_level=3',
    'werror=true',
    'cpp_eh=none',
    'cpp_rtti=false',
    'buildtype=debugoptimized',
  ]
)

cpp = meson.get_compiler('cpp')

extra_flags = [
  '-Wshadow',
  '-Wnon-virtual-dtor',
  '-Wold-style-cast',
  '-Wcast-align',
  '-Wunused',
  '-Woverloaded-virtual',
  '-Wpedantic',
  '-Wconversion',
  '-Wsign-conversion',
  '-Wnull-dereference',
  '-Wdouble-promotion',
  '-Wformat=2',
]

add_project_arguments(cpp.get_supported_arguments(extra_flags), language: 'cpp')
add_project_arguments('-DSANBOT_VERSION="' + meson.project_version() + '"', language: 'cpp')

sqlite3_dep = dependency('sqlite3', required: true)
inc_dirs = include_directories('src')

core_sources = files(
  'src/core/logger.cpp',
  'src/core/process.cpp',
  'src/core/config.cpp',
  'src/core/db.cpp',
  'src/core/pipeline.cpp',
  'src/ingest/mail_parser.cpp',
  'src/ingest/mirror.cpp',
  'src/runner/diff_router.cpp',
  'src/runner/git_workspace.cpp',
  'src/runner/builder.cpp',
  'src/runner/test_runner.cpp',
  'src/runner/sanitizer.cpp',
  'src/runner/report_formatter.cpp',
  'src/runner/executor.cpp',
  'src/export/web_exporter.cpp',
  'src/export/git_publisher.cpp',
)

executable('sanbot',
  ['src/main.cpp'] + core_sources,
  include_directories: inc_dirs,
  dependencies: [sqlite3_dep],
  install: true
)

unit_tests_exe = executable('sanbot_tests',
  ['tests/unit_tests.cpp'] + core_sources,
  include_directories: inc_dirs,
  dependencies: [sqlite3_dep],
  install: false
)

test('unit-tests', unit_tests_exe)

if get_option('enable_fuzzers')
  if cpp.get_id() != 'clang'
    error('enable_fuzzers requires Clang (CXX=clang++)')
  endif

  fuzz_flags = ['-fsanitize=fuzzer,address,undefined', '-fno-omit-frame-pointer']
  executable('sanbot_fuzz',
    ['tests/fuzz_parsers.cpp'] + core_sources,
    include_directories: inc_dirs,
    dependencies: [sqlite3_dep],
    cpp_args: fuzz_flags,
    link_args: fuzz_flags,
    install: false
  )
endif
