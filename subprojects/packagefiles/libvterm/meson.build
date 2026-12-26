project('libvterm', 'c', version: '0.3.3',
        default_options: ['c_std=c99', 'warning_level=0', 'werror=false'])
cc = meson.get_compiler('c')
is_release = get_option('optimization') not in ['0', 'plain'] and get_option('b_sanitize') == 'none'
lib_args = cc.get_supported_arguments('-fstack-protector-strong', '-fstack-clash-protection',
                                      '-fcf-protection=full', '-fno-delete-null-pointer-checks',
                                      '-ffunction-sections', '-fdata-sections', '-fno-plt',
                                      '-fvisibility=hidden', '-fmerge-all-constants') + [
                                      '-DVTERM_NO_SELECTION', '-DVTERM_NO_REFLOW',
                                      '-DVTERM_NO_SB_POPLINE', '-DVTERM_NO_SB_BUFFER',
                                      '-DVTERM_NO_DAMAGE_SCROLL']
if is_release
  opt_small = cc.has_argument('-Oz') ? ['-Oz'] : cc.get_supported_arguments('-Os')
  lib_args += ['-U_FORTIFY_SOURCE', '-D_FORTIFY_SOURCE=3'] + opt_small
  if not get_option('debug')
    lib_args += cc.get_supported_arguments('-fno-asynchronous-unwind-tables', '-fno-unwind-tables',
                                           '-fno-ident', '-flto=auto')
  endif
endif
inc = include_directories('include')
lib = static_library('vterm-private',
    'src/encoding.c', 'src/keyboard.c', 'src/mouse.c', 'src/parser.c',
    'src/pen.c', 'src/screen.c', 'src/state.c', 'src/unicode.c', 'src/vterm.c',
    c_args: lib_args, include_directories: inc)
vterm_dep = declare_dependency(link_with: lib, include_directories: inc)
