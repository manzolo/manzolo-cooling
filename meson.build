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
libdl = meson.get_compiler('c').find_library('dl', required: false)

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
  'src/nvidia.c',
  dependencies: [glib, libm, libdl],
  include_directories: include_directories('src'),
)
core_dep = declare_dependency(
  link_with: core,
  include_directories: include_directories('src'),
  dependencies: [glib, libm, libdl],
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

# A library that answers as the one of the NVIDIA driver does, with what a
# file says: the module is tested on machines that have no such card.
fake_nvml = shared_module('fake-nvml', 'tests/fake-nvml.c', name_prefix: '')

foreach name : ['inventory', 'config', 'engine', 'nvidia']
  test(name,
    executable('test-' + name, 'tests' / 'test-' + name + '.c',
      dependencies: core_dep,
    ),
    env: ['FAKE_NVML=' + fake_nvml.full_path()],
    depends: fake_nvml,
  )
endforeach
