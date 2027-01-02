%global vterm_version 0.3.3

Name:           excon
Version:        1.3.0
Release:        %mkrel 1
Summary:        Unprivileged full-screen Linux virtual terminal emulator
Group:          Terminals
License:        MIT
URL:            https://github.com/ZaguanLabs/excon
Source0:        %{name}-%{version}.tar.gz
Source1:        https://www.leonerd.org.uk/code/libvterm/libvterm-%{vterm_version}.tar.gz

BuildRequires:  gcc
BuildRequires:  meson >= 1.3.0
BuildRequires:  ninja
BuildRequires:  patch
BuildRequires:  ncurses
BuildRequires:  python3
BuildRequires:  pkgconfig(fontconfig)
BuildRequires:  pkgconfig(freetype2)
BuildRequires:  pkgconfig(harfbuzz)
BuildRequires:  pkgconfig(libcap)
BuildRequires:  pkgconfig(libdrm) >= 2.4.110
BuildRequires:  pkgconfig(libinput)
BuildRequires:  pkgconfig(libseat)
BuildRequires:  pkgconfig(libsystemd)
BuildRequires:  pkgconfig(libudev)
BuildRequires:  pkgconfig(libutf8proc)
BuildRequires:  pkgconfig(ncursesw)
BuildRequires:  pkgconfig(xkbcommon) >= 1.0
BuildRequires:  pkgconfig(zlib)
BuildRequires:  x11-data-xkbdata

Requires:       %{name}-terminfo >= %{version}
Requires:       x11-data-xkbdata

%description
Excon is an unprivileged C17 full-screen terminal emulator for local Linux
virtual terminals without X11 or Wayland. It supports DRM/KMS software
rendering with scalable fonts, automatic EFI text-VT fallback, Kitty keyboard
protocol negotiation, bounded searchable scrollback, local selection/clipboard,
and logind-mediated VT switching without changing default login services.

%package terminfo
Summary:        Terminfo description for the Excon Linux console
Group:          Terminals
BuildArch:      noarch

%description terminfo
Compiled terminfo entry and source description for Excon. Install this
lightweight package on remote SSH hosts so applications recognize
TERM=excon without pulling in local display or input dependencies.

%prep
%autosetup -n %{name}-%{version}
mkdir -p subprojects/packagecache
cp -p %{SOURCE1} subprojects/packagecache/libvterm-%{vterm_version}.tar.gz

%build
export CFLAGS="%{optflags} -Oz -flto=auto -fno-asynchronous-unwind-tables -fno-unwind-tables"
export LDFLAGS="%{build_ldflags} -flto=auto"
%meson -Ddisplay=enabled -Dfuzz=false -Ddebug=true -Doptimization=s
%meson_build

%check
%meson_test

%install
%meson_install

%files
%license LICENSE packaging/libvterm-LICENSE
%doc README.md docs/troubleshooting.md
%{_bindir}/excon
%{_bindir}/excon-probe
%{_mandir}/man1/excon.1*
%{_mandir}/man1/excon-probe.1*
%{_mandir}/man5/excon.5*
%{_datadir}/excon/excon.conf.example
%{_datadir}/excon/tty2-login-hook.sh
%{_datadir}/excon/tty2-login-hook.zsh

%files terminfo
%dir %{_datadir}/excon
%{_datadir}/excon/excon.ti
%{_datadir}/terminfo/e/excon

%changelog
* Sat Jan 02 2027 Excon Builders <builder@localhost> 1.3.0-1
- Add multi-tab sessions (up to 16 tabs) inside a single master excon process sharing one VT, DRM/EFI display, global idle timer, screensaver, and password lock
- Spawn additional tab shells via the pre-PR_SET_NO_NEW_PRIVS frozen helper (excon-helper) over SCM_RIGHTS so sudo/su/PAM work in every tab while excon stays locked down
- Add tab shortcuts (Ctrl+Shift+T new tab inheriting active cwd, Ctrl+Shift+Left/Right prev/next tab, Ctrl+Shift+1..9 direct jump, Ctrl+Shift+W close with confirmation) and top tab-bar mouse click/wheel support
- Add auto-hiding top tab bar (tab_bar=auto|always|never) for both DRM and EFI text backends with sanitized OSC 0/2 tab titles, background activity markers, and shared session-local clipboard
- Add --fallback for --run <command> to exec directly over SSH, inside Kitty, or nested sessions with no extra wrapper process, and tighten tty2 login hooks for SSH_CLIENT and Kitty

* Fri Jan 01 2027 Excon Builders <builder@localhost> 1.2.0-1
- Add screensaver_lock_delay config option (0/off or 1s..24h) for an interruptible grace period between idle screensaver launch and engaging password lock
- Escalate seamlessly from unlocked grace screensaver into locked mode without exposing the underlying terminal or flashing a blank frame
- Keep manual lock_key invocation locking immediately regardless of screensaver_lock_delay and report lock grace delay in excon --check

* Fri Jan 01 2027 Excon Builders <builder@localhost> 1.1.0-1
- Add configurable global lock shortcut (lock_key, default ctrl+alt+l) and idle lock toggle (screensaver_lock, default true)
- Block Ctrl+Alt+F1..F12 VT switching while locked and route keyboard/pointer input exclusively to the lock overlay
- Add pre-PR_SET_NO_NEW_PRIVS frozen saver-launcher helper so PAM/unix_chkpwd works cleanly while Excon's parser/renderer stays locked down
- Fail closed across locker crashes/signals, USB input hotplug, and seat pause/suspend-resume

* Fri Jan 01 2027 Excon Builders <builder@localhost> 1.0.4-1
- Major DRM rendering, VT parsing, and PTY event-loop CPU optimizations:
  - Direct register-to-VRAM y-outer streamer (paint_half_runs_to_fb) for blank, upper-half (U+2580), and full-block (U+2588) rows with branch-free SIMD vector stores
  - Pixel-exact solid Unicode Block Elements (U+2580..U+2590, U+2594..U+259F), direct-mapped 512-entry non-ASCII glyph cache, and smart GSUB/complex-script dirty-span expansion
  - Compile mc_pixels row renderer, VRAM blitter, load_row_live, and libvterm hot paths (vterm_input_write with CSI_ARGS fast loop, on_text, on_csi, decode_utf8, vterm_state_setpen, lookup_colour, setpenattr, putglyph, putascii) under -O3 with zero -Oz rep movsb/movsl leaks
  - Raise PTY read buffers to 4 KiB (N_TTY_BUF_SIZE), throttle per-read clock_gettime checks, and dispatch libseat only when BUS is ready or pending

* Wed Dec 30 2026 Excon Builders <builder@localhost> 1.0.3-1
- Fix libvterm split-chunk UTF-8 corruption after ASCII runs (spurious U+FFFD and relative cursor drift in TUI apps like btop), flush truncated UTF-8 across G0/G2 charset switches, and clear UTF-8 decoder state on hard reset (RIS)
- Rename ssvr references to exconsaver and document Moon and exconsaver companion extensions

* Sun Dec 27 2026 Excon Builders <builder@localhost> 1.0.2-1
- Pipeline startup: probe DRM mode and exact geometry first, spawn child PTY early in parallel with buffer and input setup, and coalesce initial output into Frame #1 with zero blank-screen flash
- Allocate DRM backbuffer after Frame #1 and paint existing terminal content first on VT-switch resume
- Add validated per-user font resolution and compiled XKB keymap caches, lazy Fontconfig fallback sorting, single-pass FcFontList style discovery, and lazy XKB compose loading
- Filter udev input enumeration by keyboard/mouse/touchpad properties and validate compiled terminfo headers directly without linking libtinfo into excon
- Add launch-stage timing breakdown to --profile and unit tests for caches, split KMS allocation, and direct terminfo lookup

* Sun Dec 27 2026 Excon Builders <builder@localhost> 1.0.1-1
- Add optional idle screensaver overlay mode (screensaver and screensaver_timeout config keys)
- Run screensaver in an isolated overlay terminal and absorb wake input cleanly without leaking keys
- Validate configured screensaver command and duration in excon --check and add config/input/CLI tests

* Sat Dec 26 2026 Excon Builders <builder@localhost> 1.0.0-0.rc1.6
- 2x+ speed, memory, and binary-size optimizations across libvterm, history, input, and renderer
- Add subprojects/packagefiles/libvterm-perf.patch (batch ASCII, row-pointer scroll, lazy altscreen)
- Release Fontconfig cache after startup extraction and switch history ring to mmap/mremap with RLE styles

* Sat Dec 26 2026 Excon Builders <builder@localhost> 1.0.0-0.rc1.5
- Add --run <command> [args...] mode to launch a single command directly in Excon
- Propagate child exit status in --run mode and validate target command in --check

* Sat Dec 26 2026 Excon Builders <builder@localhost> 1.0.0-0.rc1.4
- Add HarfBuzz OpenType ligature shaping (calt/liga/clig) with ligature-safe incremental blits
- Load matching Bold/Italic/BoldItalic faces automatically via Fontconfig when available

* Sat Dec 26 2026 Excon Builders <builder@localhost> 1.0.0-0.rc1.3
- Sync physically held modifiers and lock LEDs via EVIOCGKEY/EVIOCGLED on VT acquire
- Add row-level libvterm damage tracking, aligned full-pitch VRAM blits, and flash-free font zoom
- Add refresh=current|max config option and --profile timing diagnostics

* Sat Dec 26 2026 Excon Builders <builder@localhost> 1.0.0-0.rc1.2
- Eliminate DRM dumb-buffer VRAM read stalls via cached-RAM row-band rendering
- Remove artificial 12 ms DRM frame throttle and expand glyph cache to 4096
- Add PSF1/PSF2 (.psf/.psfu/.psfu.gz) console bitmap font support with FreeType fallback

* Sat Dec 26 2026 Excon Builders <builder@localhost> 1.0.0-0.rc1.1
- Initial Mageia 10 release candidate packaging for excon and excon-terminfo
