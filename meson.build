project('excon', 'c', version: '1.0.1', meson_version: '>=1.3.0',
        default_options: ['c_std=c17', 'warning_level=3', 'werror=true', 'b_pie=true'])

cc = meson.get_compiler('c')
hardening_args = cc.get_supported_arguments('-Wshadow', '-Wformat=2', '-Wformat-security',
                                            '-Wstrict-prototypes', '-fstack-protector-strong',
                                            '-fstack-clash-protection', '-fcf-protection=full',
                                            '-fno-delete-null-pointer-checks')
is_release = get_option('optimization') not in ['0', 'plain'] and get_option('b_sanitize') == 'none'
is_stripped_release = is_release and not get_option('debug') and not get_option('fuzz')

if is_release
  hardening_args += ['-U_FORTIFY_SOURCE', '-D_FORTIFY_SOURCE=3']
endif

size_args = cc.get_supported_arguments('-ffunction-sections', '-fdata-sections', '-fno-plt',
                                       '-fvisibility=hidden', '-fmerge-all-constants')
link_opt_args = cc.get_supported_link_arguments('-Wl,-z,relro', '-Wl,-z,now', '-Wl,-z,noexecstack',
                                                '-Wl,-z,pack-relative-relocs',
                                                '-Wl,--gc-sections', '-Wl,--as-needed')
if is_release
  opt_small = cc.has_argument('-Oz') ? ['-Oz'] : cc.get_supported_arguments('-Os')
  size_args += opt_small
endif
if is_stripped_release
  size_args += cc.get_supported_arguments('-fno-asynchronous-unwind-tables', '-fno-unwind-tables',
                                          '-fno-ident', '-flto=auto')
  link_opt_args += cc.get_supported_link_arguments('-flto=auto', '-Wl,--strip-all')
endif

add_project_arguments('-D_POSIX_C_SOURCE=200809L', '-D_DEFAULT_SOURCE',
                      '-DMC_VERSION="' + meson.project_version() + '"',
                      hardening_args, size_args, language: 'c')
add_project_link_arguments(link_opt_args, language: 'c')

if get_option('fuzz')
  assert(cc.get_id() == 'clang', 'Use CC=clang for -Dfuzz=true')
  add_project_arguments('-fsanitize=fuzzer-no-link', language: 'c')
  add_project_link_arguments('-fsanitize=fuzzer-no-link', language: 'c')
endif

# The comparison probe must never resolve to the private patched engine.
stock = dependency('vterm', version: '>=0.3.3', required: false, allow_fallback: false)
if stock.found()
  probe = executable('stock-vterm-probe', 'tests/stock-vterm-probe.c', dependencies: stock)
  test('stock vterm controls', probe)
endif

vterm = subproject('libvterm').get_variable('vterm_dep')
xkb = dependency('xkbcommon', version: '>=1.0')
ncurses = dependency('ncursesw')
executable('excon-probe', 'tools/probe.c', dependencies: ncurses, install: true)

inc = include_directories('src')
utf8 = dependency('libutf8proc')
core_lib = static_library('excon-core',
    'src/term/terminal.c', 'src/term/view.c', 'src/term/keyboard.c', 'src/history/history.c',
    'src/input/keyboard.c', include_directories: inc, dependencies: [vterm, xkb])
core = declare_dependency(link_with: core_lib, include_directories: inc, dependencies: xkb)
executable('excon-demo', 'tools/demo.c', dependencies: core)
pattern = static_library('pattern', 'src/display/pattern.c', include_directories: inc)
display = get_option('display')
drm = dependency('libdrm', version: '>=2.4.110', required: display)
seat_deps = [drm]
have_display = drm.found()
foreach lib : ['libseat', 'libsystemd', 'libudev', 'libinput', 'libcap']
  dep = dependency(lib, required: display)
  seat_deps += dep
  have_display = have_display and dep.found()
endforeach
pty_deps = cc.has_function('forkpty', prefix: '#include <pty.h>') ? [] : [cc.find_library('util')]
pty = static_library('mc-pty', 'src/pty/pty.c', include_directories: inc, dependencies: pty_deps)
config_lib = static_library('mc-config', 'src/config/config.c', 'src/config/terminfo.c',
    include_directories: inc, dependencies: ncurses)
config_dep = declare_dependency(link_with: config_lib, include_directories: inc,
                                dependencies: ncurses)
fontdeps = [dependency('fontconfig'), dependency('freetype2'), dependency('harfbuzz'), utf8,
            dependency('zlib')]
renderer = static_library('mc-render', 'src/render/font.c', 'src/render/console.c',
    include_directories: inc, dependencies: fontdeps)
bench = executable('excon-bench', 'tools/bench.c',
    include_directories: inc, dependencies: [core, fontdeps], link_with: [renderer, pattern])

subdir('data')
install_man('docs/excon.1', 'docs/excon.5', 'docs/excon-probe.1')

if have_display
  excon = executable('excon', 'src/main.c', 'src/input/devices.c',
      'src/display/kms.c', 'src/display/text.c', 'src/seat/session.c', 'src/input/panel_keys.c',
      include_directories: inc,
      dependencies: [seat_deps, core, config_dep, fontdeps, pty_deps],
      link_with: [renderer, pattern, pty], c_args: ['-D_FILE_OFFSET_BITS=64'], install: true)
  display_client = executable('excon-display', 'tools/display.c', 'src/display/kms.c',
      'src/display/text.c', 'src/seat/session.c', 'src/input/panel_keys.c',
      include_directories: inc, link_with: pattern, dependencies: seat_deps,
      c_args: ['-D_FILE_OFFSET_BITS=64'])
endif
subdir('tests')
