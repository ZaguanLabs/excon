#!/usr/bin/zsh -f
# User-local Mageia x86-64 bundle. Resolve the real launcher behind ~/.local/bin.
emulate -L zsh
readonly bundle=${0:A:h}
if (( EUID == 0 || UID != EUID )); then
    print -u2 -r -- 'Use a normal login without sudo.'
    exit 1
fi

# Avoid asking logind to switch keyboard and graphics modes on an EFI-only VT.
# The C client still checks the actual session, card and CRTC after this preflight.
if [[ $1 == --check || $1 == --run ]]; then
    integer enabled=0
    for connector in /sys/class/drm/card<->-*(N-/); do
        [[ -r $connector/enabled && -r $connector/status ]] || continue
        [[ $(<$connector/enabled) == enabled && $(<$connector/status) == connected ]] &&
            (( ++enabled ))
    done
    if (( enabled != 1 )); then
        print -u2 -r -- "Excon needs one active DRM output. Found $enabled. No VT taken."
        exit 1
    fi
fi
exec /usr/lib64/ld-linux-x86-64.so.2 --library-path "$bundle" "$bundle/excon-display" "$@"
