project('manzolo-cooling', 'c',
  version: '0.1.0',
  license: 'MIT',
  meson_version: '>= 0.56',
  default_options: [
    'c_std=gnu11',
    'warning_level=2',
    'buildtype=release',
  ],
)

glib = dependency('glib-2.0', version: '>= 2.68')
libm = meson.get_compiler('c').find_library('m', required: false)

add_project_arguments(
  '-DAPP_VERSION="@0@"'.format(meson.project_version()),
  '-Wno-unused-parameter',
  '-Wno-missing-field-initializers',
  language: 'c',
)

# The regulator without its main(): what the tests link, with no display
# and no hardware.
core = static_library('cooling-core',
  'src/config.c',
  'src/engine.c',
  'src/inventory.c',
  dependencies: [glib, libm],
  include_directories: include_directories('src'),
)
core_dep = declare_dependency(
  link_with: core,
  include_directories: include_directories('src'),
  dependencies: [glib, libm],
)

executable('manzolo-coolingd', 'src/coolingd.c',
  dependencies: core_dep,
  install: true,
  install_dir: get_option('sbindir'),
)

configure_file(
  input: 'data/manzolo-cooling.service.in',
  output: 'manzolo-cooling.service',
  configuration: {'SBINDIR': get_option('prefix') / get_option('sbindir')},
  install: true,
  install_dir: get_option('prefix') / 'lib' / 'systemd' / 'system',
)

foreach name : ['inventory', 'config', 'engine']
  test(name,
    executable('test-' + name, 'tests' / 'test-' + name + '.c',
      dependencies: core_dep,
    ),
  )
endforeach
