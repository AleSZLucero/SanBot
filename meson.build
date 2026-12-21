project('sanbot', 'cpp',
  version: '0.1.0',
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

sqlite3_dep = dependency('sqlite3', required: true)
inc_dirs = include_directories('src')

sources = files(
  'src/main.cpp',
  'src/core/logger.cpp',
  'src/core/process.cpp',
  'src/core/config.cpp',
  'src/core/db.cpp',
  'src/ingest/mail_parser.cpp',
  'src/ingest/mirror.cpp',
  'src/runner/diff_router.cpp',
  'src/runner/sanitizer.cpp',
  'src/runner/executor.cpp',
  'src/export/web_exporter.cpp',
)

executable('sanbot',
  sources,
  include_directories: inc_dirs,
  dependencies: [sqlite3_dep],
  install: true
)



