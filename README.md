# excon

**An unprivileged, security-hardened C17 full-screen terminal emulator for bare Linux virtual consoles — no X11, no Wayland, no desktop environment.**

Named in the tradition of `fbcon`, `kmscon`, and `jail` — a console that has done its time and now runs strictly unprivileged under `NoNewPrivs` and zero Linux capabilities.

[Architecture](docs/architecture.md) ·
[Configuration](docs/excon.5) ·
[Troubleshooting & Rollback](docs/troubleshooting.md) ·
[RPM Packaging](packaging/README.md) ·
[Qualification Report](docs/release-report.md)

---

## What `excon` is (and isn't)

`excon` is **not** PID 1 and **not** an `agetty`/`login` replacement. It runs strictly as your ordinary unprivileged user *after* login on a local Linux VT (`tty1`–`tty12`), replacing the Linux kernel's built-in 1990s VT renderer and keyboard layer (`TERM=linux`) with a modern terminal emulator (`TERM=excon`):

```text
Linux kernel (DRM/KMS + evdev)
  └─ systemd (PID 1) + systemd-logind (VT ownership & revocable device handoff)
       └─ agetty + login (standard login prompt & PAM authentication)
            └─ your login shell (bash / zsh / psh)
                 └─ excon  <-- unprivileged full-screen VT terminal
                      └─ child shell -> vim, less, ssh, TUI apps
```

Because `agetty` and `login` stay untouched and `excon` never runs as root, a bad font, configuration typo, or GPU driver quirk can never lock you out of your system.

## Features

- **DRM/KMS + automatic EFI text fallback:**
  - Double-buffered XRGB8888 DRM/KMS scanout with cached-RAM row-band blitting (**zero uncached PCIe VRAM reads**), row-level damage tracking, optional high-refresh-rate mode selection (`refresh=max`), and flash-free runtime font zoom (`Ctrl+=` / `Ctrl+-` / `Ctrl+0`).
  - Automatic fallback to a sanitized 16-colour EFI-compatible text VT backend (`backend=text`) when no enabled DRM output exists (e.g. `nokmsboot`), keeping full XKB input, Kitty keyboard protocol, and local scrollback.
- **Modern typography & classic bitmap fonts:**
  - Scalable TrueType/OpenType fonts via Fontconfig + FreeType, **HarfBuzz OpenType ligature shaping** (`calt`, `liga`, `clig`) with ligature-safe incremental redraws, automatic Bold/Italic/BoldItalic face loading, and `FC_CHARSET`-aware Unicode fallback.
  - Native **PSF1/PSF2 Linux console bitmap font** support (`.psf`, `.psfu`, `.psf.gz`, `.psfu.gz`, such as `sun12x22`) with integer 1×–3× scaling, synthetic bold/italic, and automatic FreeType fallback for glyphs absent from the bitmap table.
- **Modern keyboard & terminal protocols:**
  - Full **Kitty keyboard protocol** (flags `1`, `2`, `4`, `8`, per-screen stacks, lock-key resilience, non-US PC-101 base layout keys).
  - `Shift+Left`/`Shift+Right`, `Alt+Arrows`, and `Shift+Enter` delivered directly to applications instead of being swallowed by the kernel console.
  - Synchronized updates (mode `2026`), bracketed paste (mode `2004`), SGR mouse reporting (`1000`/`1006`), focus events (`1004`), and read-only OSC 10/11 palette queries.
  - Seamless held-modifier VT switching (`Ctrl+Alt+F1..F12` without releasing `Ctrl+Alt` between switches) via live `EVIOCGKEY` probing with zero stuck-modifier risk.
- **Multi-tab sessions in a single master `excon`:**
  - Open up to 16 tabs inside your existing login session (`Ctrl+Shift+T`) with working-directory inheritance, shared session-local clipboard, sanitized OSC 0/2 tab titles, background activity indicators, and an auto-hiding top tab bar (both DRM and EFI text backends).
  - Single master `excon` retains unified VT ownership, idle timer, screensaver, and password lock across all tabs while spawning additional tab shells via the pre-`NO_NEW_PRIVS` frozen-shell helper so `sudo`/`su` keep working.
- **Bounded scrollback & safe clipboard:**
  - Compact styled primary scrollback ring capped at `10,000` rows or `16 MiB` (`~0.68 MiB` for 10,000 styled UTF-8 rows), incremental UTF-8 search (`/`), keyboard and mouse selection, multiline paste confirmation, Trojan Source/bidi/control-byte stripping, and session-local clipboard scrubbed on exit.
- **Defense-in-depth security posture:**
  - Explicitly refuses PID 1, UID/GID 0, saved-set-UID 0, `AT_SECURE`, and unexpected capabilities; clears ambient capabilities and drops `CAP_WAKE_ALARM`.
  - Sets `PR_SET_DUMPABLE=0` at entry and `PR_SET_NO_NEW_PRIVS=1` in the parent parser/renderer immediately after spawning the child PTY (`close_range(3, UINT_MAX, 0)`, `PR_SET_PDEATHSIG=SIGHUP`).
  - Hardened private static `libvterm 0.3.3` with bounds/DoS patches ([libvterm-bounds.patch](subprojects/packagefiles/libvterm-bounds.patch)), PTY query-amplification backpressure, `K_UNICODE`-only VT check, `explicit_bzero()` scrubbing of terminal/history/PTY/KMS buffers, and PIE + Full RELRO + NX + Intel CET + SSP-strong + `_FORTIFY_SOURCE=3`.

## Quick start

### 1. Check diagnostics and launch on a local VT

Switch to a local virtual terminal (for example **Ctrl+Alt+F2**, keeping **tty1** or **tty6** as an untouched stock recovery console), log in as your normal unprivileged user, and run:

```sh
excon --check
excon
```

Or launch a single TUI application in `excon` on demand without replacing your console shell — `excon` opens a full-screen session for that command, propagates its exit code, and drops straight back to your stock Linux console when it exits:

```sh
excon --run codex -p zaguanai
excon --run vim README.md
```

Everything after `--run` is passed verbatim to the command (so flags like `-p` or `--help` go directly to the app). You can also combine flags before `--run`, e.g. `excon --check --run codex`, `excon --profile --run codex`, or `excon --fallback --run codex` (which `exec`s the command directly with no extra `excon` process when invoked over SSH, inside Kitty, or inside an existing `excon` session).

`excon --check` validates configuration, DRM vs. text backend detection, XKB layout (auto-detected from `/etc/vconsole.conf`), font loading, terminfo, login shell (or `--run` command), and active `seat0` VT ownership without claiming any devices.

> **NVIDIA note:** Intel and AMD KMS consoles work out of the box. On proprietary NVIDIA drivers (`nvidia-drm`), enable `nvidia-drm.modeset=1 nvidia-drm.fbdev=1` on the kernel command line to expose an active DRM framebuffer output (otherwise `excon` falls back automatically to the 16-colour `text` backend).

### 2. Optional configuration (`~/.config/excon/config`)

Copy [data/excon.conf.example](data/excon.conf.example) to `~/.config/excon/config`:

```ini
backend=auto
refresh=current          # or "max" for highest connector refresh rate (e.g. 165 Hz)
layout=us                # auto-detected from /etc/vconsole.conf if omitted
font=monospace           # Fontconfig family (e.g. Moon, JetBrains Mono) or console font (e.g. sun12x22)
font_size=18             # 8..48 (PSF bitmap fonts default to native 1x scale)
history_lines=10000
history_mib=16
repeat_delay_ms=400
repeat_hz=28
copy_key=c
paste_key=v
tab_bar=auto                             # auto (show on 2+ tabs), always, or never
screensaver=exconsaver --palette prism   # optional idle screensaver overlay command
screensaver_timeout=5m                   # off/0, or 5s..24h (e.g. 45s, 5m, 1m30s)
screensaver_lock=true                    # lock on idle timeout (PAM unlock via exconsaver)
screensaver_lock_delay=30s               # grace period after launch before locking (0/off = immediate)
lock_key=ctrl+alt+l                      # global lock shortcut (e.g. ctrl+alt+l, super+l, off)
```

Use `excon --defaults` to bypass user configuration, or `excon --profile` to print launch-stage and average/max frame and page-flip timings to `stderr` on exit.

### 3. Remote SSH hosts (`TERM=excon`)

Install the dependency-free `excon-terminfo` package on remote SSH hosts, or compile it user-locally without root:

```sh
tic -x -o ~/.terminfo /usr/share/excon/excon.ti
infocmp excon
```

### 4. Optional auto-start on login

`excon` modifies no system login scripts or `getty@` units by default. To launch automatically on local unprivileged logins (while keeping a stock rescue VT), see the opt-in hooks in [data/tty2-login-hook.sh](data/tty2-login-hook.sh), [data/tty2-login-hook.zsh](data/tty2-login-hook.zsh), and [docs/troubleshooting.md](docs/troubleshooting.md).

## Keyboard & mouse shortcuts

| Shortcut | Action |
|---|---|
| `Ctrl+Alt+F1` .. `F12` | Switch virtual terminal via `libseat` / `systemd-logind` |
| `Shift+PgUp` / `Shift+PgDn` | Scroll primary history locally |
| `/` (in scrollback) | Incremental UTF-8 search (`Enter` jump, `Esc` cancel, `n`/`N` next/prev) |
| `Space` (in scrollback) | Start/cancel keyboard selection (extend with arrows / `PgUp` / `PgDn`) |
| Mouse drag / wheel | Select text (hold `Shift` to bypass app mouse mode) / scroll history |
| `Ctrl+Shift+C` / `Ctrl+Shift+V` | Copy to session-local clipboard / paste (multiline pastes ask confirmation) |
| `Ctrl+Shift+T` | Open a new tab in the current working directory (same login session, up to 16 tabs) |
| `Ctrl+Shift+Left` / `Ctrl+Shift+Right` | Switch to previous / next tab (wraps around) |
| `Ctrl+Shift+1` .. `Ctrl+Shift+9` | Jump directly to tab 1..9 |
| `Ctrl+Shift+W` | Close active tab (`Enter` confirms, `Esc` cancels; exiting the shell closes immediately) |
| Tab bar click / wheel | Click a tab to switch, click `+` to open a new tab, or scroll wheel on the tab bar |
| `Ctrl+=` / `Ctrl+-` / `Ctrl+0` | Zoom DRM font size up / down / reset |
| `Ctrl+Alt+L` *(configurable via `lock_key`)* | Lock screen immediately with password unlock (`exconsaver --lock`); blocks VT switching until unlocked |

## Companion extensions

`excon` stays intentionally focused on being a minimal, hardened terminal emulator. Two companion ZaguanLabs projects extend the console experience naturally:

- **[Moon](https://github.com/ZaguanLabs/moon-ttf)** — a monospace TrueType font family (Regular, Bold, Italic, and Bold Italic) well suited to `excon`'s DRM/FreeType/HarfBuzz renderer. Set `font=Moon` in `~/.config/excon/config`.
- **[exconsaver](https://github.com/ZaguanLabs/exconsaver)** — a companion terminal screensaver that runs inside `excon`'s isolated idle overlay without disturbing your underlying session or leaking waking keypresses. Set `screensaver=exconsaver --palette prism` and `screensaver_timeout=5m` in `~/.config/excon/config`.

## Building from source

### Dependencies

- **Build tools:** Meson `>= 1.3.0`, Ninja, C17 compiler (GCC or Clang), `pkg-config`, `patch`, `tic` (`ncurses`)
- **Core libraries:** `ncursesw`, `xkbcommon >= 1.0`, `x11-data-xkbdata`, `libutf8proc`, `fontconfig`, `freetype2`, `harfbuzz`, `zlib`
- **Local VT / DRM display libraries** (optional for `-Ddisplay=disabled` headless builds): `libdrm >= 2.4.110`, `libseat`, `libsystemd`, `libudev`, `libinput`, `libcap`

Meson builds a private static [libvterm 0.3.3](https://www.leonerd.org.uk/code/libvterm/) (SHA-256 pinned in [subprojects/libvterm.wrap](subprojects/libvterm.wrap)) with three local patches in [subprojects/packagefiles/](subprojects/packagefiles/).

### Build & test

```sh
# Release build
meson setup build-release --buildtype=release
meson compile -C build-release
meson test -C build-release --print-errorlogs

# Headless build (no seat/DRM libraries required)
meson setup build-headless -Ddisplay=disabled
meson compile -C build-headless
meson test -C build-headless --print-errorlogs

# Clang ASan + UBSan build
CC=clang meson setup build-sanitize -Db_sanitize=address,undefined -Db_lundef=false
meson compile -C build-sanitize
UBSAN_OPTIONS=halt_on_error=1 meson test -C build-sanitize --print-errorlogs

# Benchmark (1080p render, key latency, and memory)
./build-release/excon-bench
```

Built binaries:
- `excon` — full-screen VT terminal emulator
- `excon-probe` — non-destructive terminfo capability comparison (`$TERM`, `linux`, `xterm-kitty`)
- `excon-bench` — latency, rendering, and `/proc/self/smaps_rollup` memory benchmark
- `excon-demo` — headless scrollback & Kitty keyboard demo
- `excon-display` — standalone DRM/EFI display ownership & VT recovery test client

### Optional disposable QEMU VM integration tests

```sh
python3 tests/vm/run.py --client build-release/excon-display
python3 tests/vm/run.py --client build-release/excon-display --efi
python3 tests/vm/run.py --client build-release/excon --interactive
python3 tests/vm/run.py --client build-release/excon --efi --ssh
```

## Packaging for distributions

See [packaging/excon.spec](packaging/excon.spec) and [packaging/README.md](packaging/README.md) for the Mageia 10 RPM build. Recommended distro layout:

- Split `excon` and dependency-free `excon-terminfo` (`noarch`) so servers and minimal images can ship `/usr/share/terminfo/e/excon` alone.
- Keep `agetty` / `getty@.service` unchanged and opt users in via login-shell profile hooks with at least one untouched stock rescue VT.

## Documentation

- [Architecture](docs/architecture.md)
- [Implementation plan](docs/implementation-plan.md)
- [Acceptance tests (T1–T8)](docs/acceptance.md)
- [Qualification report](docs/release-report.md)
- [Troubleshooting, opt-in and rollback](docs/troubleshooting.md)
- [Display & VM testing guide](docs/display-test.md)
- Man pages: [excon(1)](docs/excon.1), [excon(5)](docs/excon.5), [excon-probe(1)](docs/excon-probe.1)

## License

MIT — see [LICENSE](LICENSE). The private patched `libvterm` subproject is also MIT-licensed ([packaging/libvterm-LICENSE](packaging/libvterm-LICENSE)).
