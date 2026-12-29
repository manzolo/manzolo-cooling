project('manzolo-cooling', 'c',
  version: '0.5.5',
  license: 'MIT',
  meson_version: '>= 0.56',
  default_options: [
    'c_std=gnu11',
    'warning_level=2',
    'buildtype=release',
  ],
)

app_id = 'it.manzolo.Cooling'

glib = dependency('glib-2.0', version: '>= 2.68')
gtk = dependency('gtk+-3.0', version: '>= 3.22')
gio = dependency('gio-unix-2.0', version: '>= 2.68')
libm = meson.get_compiler('c').find_library('m', required: false)
libdl = meson.get_compiler('c').find_library('dl', required: false)

add_project_arguments(
  '-DAPP_ID="@0@"'.format(app_id),
  '-DAPP_VERSION="@0@"'.format(meson.project_version()),
  '-DSBINDIR="@0@"'.format(get_option('prefix') / get_option('sbindir')),
  '-Wno-unused-parameter',
  '-Wno-missing-field-initializers',
  language: 'c',
)

# The regulator without its main(): what the tests link, with no display
# and no hardware.
core = static_library('cooling-core',
  'src/config.c',
  'src/control.c',
  'src/engine.c',
  'src/inventory.c',
  'src/lights.c',
  'src/nvidia.c',
  'src/setup.c',
  dependencies: [glib, libm, libdl],
  include_directories: include_directories('src'),
)
core_dep = declare_dependency(
  link_with: core,
  include_directories: include_directories('src'),
  dependencies: [glib, libm, libdl],
)

daemon_exe = executable('manzolo-coolingd', 'src/coolingd.c',
  dependencies: [core_dep, gio],
  install: true,
  install_dir: get_option('sbindir'),
)

# The panel: the languages besides English as tables of the program itself.
python = import('python').find_installation()
translations = custom_target('translations',
  input: ['po/it.po'],
  output: 'translations.c',
  command: [python, files('po/po.py'), 'c', '@OUTPUT@', '@INPUT@'],
  depend_files: files('po/po.py'),
)
panel = static_library('cooling-panel',
  translations,
  'src/client.c',
  'src/i18n.c',
  'src/panel.c',
  dependencies: [gtk, gio, libm, core_dep],
  include_directories: include_directories('src'),
)
panel_dep = declare_dependency(
  link_with: panel,
  include_directories: include_directories('src'),
  dependencies: [gtk, gio, libm, core_dep],
)
panel_exe = executable('manzolo-cooling', 'src/main.c',
  dependencies: panel_dep,
  install: true,
)
install_data('data' / app_id + '.desktop',
  install_dir: get_option('datadir') / 'applications',
)
install_data('data' / app_id + '.svg',
  install_dir: get_option('datadir') / 'icons' / 'hicolor' / 'scalable' / 'apps',
)

configure_file(
  input: 'data/manzolo-cooling.service.in',
  output: 'manzolo-cooling.service',
  configuration: {'SBINDIR': get_option('prefix') / get_option('sbindir')},
  install: true,
  install_dir: get_option('prefix') / 'lib' / 'systemd' / 'system',
)

# So that pkexec asks for the password with words of ours, when the panel
# turns the regulator on or off or loads a module.
configure_file(
  input: 'data' / app_id + '.policy.in',
  output: app_id + '.policy',
  configuration: {'SBINDIR': get_option('prefix') / get_option('sbindir')},
  install: true,
  install_dir: get_option('datadir') / 'polkit-1' / 'actions',
)

# A library that answers as the one of the NVIDIA driver does, with what a
# file says: the module is tested on machines that have no such card.
fake_nvml = shared_module('fake-nvml', 'tests/fake-nvml.c', name_prefix: '')

foreach name : ['inventory', 'config', 'engine', 'nvidia', 'control', 'ahead', 'setup', 'lights']
  test(name,
    executable('test-' + name, 'tests' / 'test-' + name + '.c',
      dependencies: core_dep,
    ),
    env: ['FAKE_NVML=' + fake_nvml.full_path()],
    depends: fake_nvml,
  )
endforeach

# The real regulator with no configuration file: it must not start.
test('noconfig',
  executable('test-noconfig', 'tests/test-noconfig.c', dependencies: glib),
  env: ['DAEMON=' + daemon_exe.full_path()],
  depends: daemon_exe,
)

test('translations', python,
  args: [files('po/po.py'), 'check', meson.current_source_dir()],
)

# The real window on a display that nobody sees, with the real regulator on
# a machine made of files: see tests/gui-snapshot.sh.
gui_snapshot = executable('gui-snapshot', 'tests' / 'gui-snapshot.c',
  dependencies: panel_dep,
  build_by_default: false,
)
test('gui', find_program('tests' / 'gui-snapshot.sh'),
  args: [meson.current_build_dir() / 'snapshots'],
  env: ['GUI_SNAPSHOT_BUILD=' + meson.current_build_dir()],
  depends: [gui_snapshot, daemon_exe],
  timeout: 120,
  is_parallel: false,
  suite: 'window',
)
