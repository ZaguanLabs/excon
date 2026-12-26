project('libvterm', 'c', version: '0.3.3',
        default_options: ['c_std=c99', 'warning_level=0', 'werror=false'])
cc = meson.get_compiler('c')
lib_args = cc.get_supported_arguments('-fstack-protector-strong', '-fstack-clash-protection',
                                      '-fcf-protection=full', '-fno-delete-null-pointer-checks')
if get_option('optimization') not in ['0', 'plain'] and get_option('b_sanitize') == 'none'
  lib_args += ['-U_FORTIFY_SOURCE', '-D_FORTIFY_SOURCE=3']
endif
inc = include_directories('include')
lib = static_library('vterm-private',
    'src/encoding.c', 'src/keyboard.c', 'src/mouse.c', 'src/parser.c',
    'src/pen.c', 'src/screen.c', 'src/state.c', 'src/unicode.c', 'src/vterm.c',
    c_args: lib_args, include_directories: inc)
vterm_dep = declare_dependency(link_with: lib, include_directories: inc)
