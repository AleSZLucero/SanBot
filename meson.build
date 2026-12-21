core_sources = files(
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




