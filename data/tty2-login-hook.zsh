# Optional opt-in hook to launch Excon automatically after login on tty2.
# Source this file from ~/.zprofile or ~/.zshrc. Never install globally.
# Keep tty1 as an unmodified Linux text console for recovery.

[[ -o interactive ]] || return 0
(( EUID != 0 )) || return 0
[[ -z ${SSH_CONNECTION-} && -z ${SSH_TTY-} && -z ${SSH_CLIENT-} ]] || return 0
[[ ${TERM-} != *kitty* && -z ${KITTY_WINDOW_ID-} ]] || return 0
[[ -z ${EXCON-} && -z ${TMUX-} && -z ${STY-} ]] || return 0
[[ -z ${EXCON_AUTOSTARTED-} ]] || return 0
[[ $(tty 2>/dev/null) == /dev/tty2 ]] || return 0
(( $+commands[excon] )) || return 0

# Run once per login shell. On startup failure or normal exit, return to the
# original login shell with no restart loop.
typeset -g EXCON_AUTOSTARTED=1
excon || print -u2 -- "Excon did not start (exit $?); continuing in login shell."
