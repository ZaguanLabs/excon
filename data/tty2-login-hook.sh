# Optional opt-in hook to launch Excon automatically after login on tty2.
# Source this file from ~/.bash_profile or ~/.profile. Never install globally.
# Keep tty1 as an unmodified Linux text console for recovery.

case $- in
    *i*) ;;
    *) return 0 ;;
esac

# Require an unprivileged, non-SSH, non-Kitty, non-nested login on exact virtual terminal tty2.
[ "$(id -u)" -ne 0 ] || return 0
[ -z "${SSH_CONNECTION:-}" ] && [ -z "${SSH_TTY:-}" ] && [ -z "${SSH_CLIENT:-}" ] || return 0
case "${TERM:-}" in
    *kitty*) return 0 ;;
esac
[ -z "${KITTY_WINDOW_ID:-}" ] || return 0
[ -z "${EXCON:-}" ] && [ -z "${TMUX:-}" ] && [ -z "${STY:-}" ] || return 0
[ -z "${EXCON_AUTOSTARTED:-}" ] || return 0
[ "$(tty 2>/dev/null)" = "/dev/tty2" ] || return 0
command -v excon >/dev/null 2>&1 || return 0

# Run once per login shell. If startup fails or the child exits, fall back
# directly to the original login shell with no restart loop.
EXCON_AUTOSTARTED=1
excon || printf 'Excon did not start (exit %d); continuing in login shell.\n' "$?" >&2
