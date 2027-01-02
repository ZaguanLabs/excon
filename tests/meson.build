foreach name : ['protocol', 'history', 'security']
  program = executable(name, name + '.c', dependencies: core)
  test(name, program)
endforeach
input = executable('input', 'input.c', dependencies: [core, cc.find_library('util')])
test('XKB and raw PTY', input)

replay = executable('replay', 'replay.c', dependencies: core)
test('fragmented replay', replay)
if get_option('fuzz')
  executable('fuzz-replay', 'replay.c', dependencies: core,
             c_args: ['-DMC_LIBFUZZER'], link_args: ['-fsanitize=fuzzer'])
  executable('fuzz-stream', 'fuzz-stream.c', dependencies: core,
             link_args: ['-fsanitize=fuzzer'])
  executable('fuzz-input', 'fuzz-input.c',
             dependencies: [core, fontdeps], link_with: [renderer, pattern],
             link_args: ['-fsanitize=fuzzer'])
endif

surface_test = executable('pattern', 'pattern.c', include_directories: inc, link_with: pattern)
test('bounded XRGB8888 pattern', surface_test)
if drm.found()
  kms_test = executable('kms', 'kms.c', '../src/display/kms.c', include_directories: inc,
      link_with: pattern, dependencies: drm.partial_dependency(compile_args: true, includes: true),
      c_args: ['-D_FILE_OFFSET_BITS=64'])
  test('KMS failure and revocation', kms_test)
endif
if have_display
  panel_deps = []
  foreach lib : ['libseat', 'libudev', 'libinput']
    panel_deps += dependency(lib).partial_dependency(compile_args: true, includes: true)
  endforeach
  panel_test = executable('panel-slots', 'panel-slots.c', '../src/input/panel_keys.c',
      include_directories: inc, dependencies: panel_deps)
  test('input device slot stability', panel_test)
  test('display opt-in and PTY refusal', find_program('python3'),
       args: [files('display-cli.py'), display_client])
  test('excon CLI and tty2 hooks', find_program('python3'),
       args: [files('cli.py'), excon, terminfo_dir, meson.project_source_root() / 'data'],
       depends: [terminfo_compiled])
endif

test('viewport, selection and paste', executable('view', 'view.c', dependencies: core))
test('tabs, shared clipboard, OSC titles and helper', executable('tabs', 'tabs.c',
     dependencies: [core, fontdeps, cc.find_library('util')], link_with: [renderer, pattern]))
test('console and damaged pixels', executable('render', 'render.c',
     dependencies: [core, fontdeps], link_with: [renderer, pattern]))

test('allocation unwinding', executable('allocation', 'allocation.c',
     dependencies: core, link_args: ['-Wl,--wrap=calloc']))
test('bounded config', executable('config', 'config.c', dependencies: config_dep))
test('shell PTY and job control', executable('pty-child', 'pty.c', include_directories: inc,
     dependencies: cc.find_library('util'), link_with: pty))

ti_test = executable('terminfo', 'terminfo.c', dependencies: [core, ncurses])
test('terminfo capability contract', ti_test,
     env: ['TERMINFO=' + terminfo_dir], depends: [terminfo_compiled])
test('resource and latency check', bench, args: ['--check'])
