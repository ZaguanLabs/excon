tic = find_program('tic')
terminfo_dir = meson.current_build_dir() / 'terminfo'
terminfo_compiled = custom_target('excon-terminfo',
    input: 'excon.ti',
    output: 'excon',
    command: ['sh', '-c', '"$1" -x -o "$2" "$3" && cp "$2/e/excon" "$4"',
              '--', tic, terminfo_dir, '@INPUT@', '@OUTPUT@'],
    build_by_default: true,
    install: true,
    install_dir: get_option('datadir') / 'terminfo' / 'e')

install_data('excon.ti', 'excon.conf.example',
             'tty2-login-hook.sh', 'tty2-login-hook.zsh',
             install_dir: get_option('datadir') / 'excon')
