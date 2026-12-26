# Excon progress

The full C17 application (`excon`), terminfo package (`excon-terminfo`),
diagnostic tool (`excon-probe`), benchmark harness (`excon-bench`),
manual pages, sample configuration, opt-in `tty2` login hooks, troubleshooting
guide and offline Mageia 10 RPM specification are implemented and verified
without deploying to host or laptop hardware. See the
[qualification report](release-report.md) for the complete T1–T8 matrix.

## M0 — Baseline

The reported Codex CLI 0.180.0 session used `TERM=linux`. The workstation's
Linux terminfo entry advertises eight colours and lacks shifted horizontal
arrow entries. The Kitty entry advertises 256 colours and both shifted arrows.

| Action | Linux console | Excon behaviour |
|---|---|---|
| Shift+PgUp | No scrollback | Reads primary history locally |
| Shift+Left / Right | Cannot answer | Delivered directly (`CSI 1;2D` / `CSI 1;2C`) |
| Alt+arrows | Changes console | Delivered directly (`CSI 1;3A` / `CSI 1;3B`) |

Physical Spiffle baseline measurements and side-by-side Kitty comparison remain
for on-device hardware qualification.

## M1 — Terminal protocol and engine

Use private static `libvterm` 0.3.3 with two reviewable patches in
[`subprojects/packagefiles/`](../subprojects/packagefiles/):

- `libvterm-hooks.patch` — adds `pre_csi`, `before_scroll` and `reset` hooks
  keeping a single parser.
- `libvterm-bounds.patch` — bounds CSI parameters, OSC numbers and combining
  sequences; fixes last-column combining marks; guards UTF-8 decoding against
  buffer overflow and `> U+10FFFF` codepoints; ignores negative/zero-width
  control codepoints (fixing a libFuzzer crash where UTF-8 C1 `U+0080`
  produced negative cursor column `-1` and aborted `resize_buffer`); fixes
  `resize_buffer` cursor clamping on wrapped rows and prevents split wide cells
  on narrowing.

Completed M1 protocol and input features:

- Full Kitty keyboard protocol (flags 1, 2, 4, 8; query, push, set modes 1–3,
  pop, per-screen 16-deep stacks, reset), including lock modifiers
  (`MC_CAPS_LOCK`, `MC_NUM_LOCK`), modified `Return`/`Tab`/`BackSpace` repeat
  and release reporting, keypad keys (`KP_0`–`KP_9`, `KP_Enter`, `KP_Left`–`KP_Begin`),
  `F13`–`F35`, `Begin`, `Print`, `Pause`, `Menu`, `AltGr`, PC-101 base layout
  keys for non-US layouts (`no`, etc.), and legacy `Ctrl+^`/`Ctrl+_`/`Ctrl+/`
  chords.
- 32-slot stable input device tracking in `src/input/panel_keys.c` (no
  swap-compaction pointer invalidation), locale-aware compose table loading
  with `C.UTF-8` fallback, and optional XKB layout variants.

## M2 — Display ownership (DRM and EFI text fallback)

Both display paths are verified in disposable Mageia 10 QEMU VMs:

- **DRM/KMS backend** (`src/display/kms.c`, `src/render/font.c`): double-buffered
  XRGB8888 dumb buffers, Fontconfig `FC_CHARSET`-aware font fallback (up to 24
  faces), combining-mark bearing handling, damaged-cell redraw, redundant
  page-flip suppression, runtime font zoom (`Ctrl+=`/`Ctrl++`/`Ctrl+-`/`Ctrl+0`),
  multi-GPU single-active-output selection.
- **EFI text fallback backend** (`src/display/text.c`, `src/render/console.c`):
  automatic fallback when 0 enabled connected DRM outputs exist (`backend=auto`
  or `backend=text`). Uses the authenticated VT in `KD_TEXT` while logind holds
  `K_OFF`, delivering full XKB input, Kitty keyboard protocol and sanitized
  diffing VT output without root, `/dev/fb0` or global keymap changes.

VM results: M2 DRM and M2 EFI passed 1,000-cycle earlier soak and 10-cycle
regression runs with keyboard routing, `Escape`, `SIGTERM`, `SIGKILL`, timeout,
keyboard loss/re-add, DRM topology change and inactive-VT termination.

## M3 & M4 — Interactive shell, history, viewport and loopback SSH

- Single `epoll` + `signalfd` event loop (`src/main.c`) with PTY job control
  (`src/pty/pty.c`), `PR_SET_PDEATHSIG=SIGHUP`, `PR_SET_DUMPABLE=0`,
  `close_range(3, UINT_MAX, 0)`, clean `EIO`/`EPIPE` handling and explicit
  stalled-transfer cancellation.
- Compact styled history ring (`src/history/history.c`, `src/term/view.c`)
  bounded to 10,000 rows or 16 MiB (1.39 MiB for 10,000 styled UTF-8 rows),
  anchored viewport with eviction notice, incremental UTF-8 search across soft
  wraps, keyboard and mouse selection, bracketed-paste safety, multiline paste
  confirmation, and clipboard zeroing on exit.
- Interactive VM suites (`tests/vm/run.py`) passed on DRM and OVMF EFI +
  loopback OpenSSH under both GCC release and Clang ASan+UBSan builds:
  `excon --check`, `infocmp excon`, full Codex 0.180.0 startup probes,
  inline 500-row fixed-prompt scrollback + search, `Shift+Left/Right`,
  `Alt+Up/Down`, `CSI >7u` + `Shift+Enter` press/release + `Enter`, altscreen +
  sync update, VT switching with constant FD count, `less`, `vim`, job control
  (`Ctrl+Z`, `fg`, `Ctrl+C`), clean exit, and `SIGKILL` recovery with zero
  orphan shells.

## M5 — Packaging, security, benchmarks and tests

- **18 automated unit/integration tests** passing under GCC debug, GCC release,
  Clang ASan+UBSan, and 14/14 under `-Ddisplay=disabled` headless builds,
  including exploit-regression tests for `libvterm` parser bounds, query
  amplification headroom, Trojan Source / `S8C1T` paste safety, config file
  ownership/permissions, and live VM `/proc/<pid>/status` privilege verification.
- **Binary and runtime hardening**: PIE (`b_pie=true`), Full RELRO (`-z,relro` +
  `-z,now`), NX stack (`-z,noexecstack`), Intel CET (`-fcf-protection=full`),
  `-fstack-protector-strong`, `-fstack-clash-protection`, `_FORTIFY_SOURCE=3`
  (applied to both `excon` and private `libvterm`), `PR_SET_DUMPABLE=0`,
  `PR_SET_NO_NEW_PRIVS=1` in the parent after shell spawn, PID 1 / root /
  saved-UID / `AT_SECURE` / ambient-capability refusal, `K_UNICODE`-only VT
  check, and `explicit_bzero()` scrubbing of terminal, history, PTY, and DRM
  buffers.
- **Valgrind**: 0 errors, 0 leaks across all 12 unit tests (`protocol`,
  `history`, `security`, `view`, `pattern`, `kms`, `panel-slots`, `replay`,
  `config`, `input`, `terminfo`, `render`).
- **libFuzzer (ASan+UBSan)**: 100,000 runs each (`max_len=4096`) on
  `fuzz-replay`, `fuzz-stream` and `fuzz-input` (300,000 total runs, 0
  crashes/leaks/UB).
- **T7 benchmark (`build-release/excon-bench`)**: idle keys p95 = 0.63 µs
  (< 2,000 µs), loaded keys p99 = 1.23 µs (< 16,000 µs) at 11.7 MiB/s stream,
  1080p full render = 2.65 ms / incremental = 0.20 ms, empty private memory =
  9.14 MiB (<= 20 MiB), 10,000-row history = 1.39 MiB (<= 16 MiB).
- **Mageia 10 RPMs** (`packaging/excon.spec`): built offline with hardened
  distribution flags (`--wrap-mode=nodownload`), producing `excon` (96 KiB)
  and dependency-free `excon-terminfo` noarch (8.4 KiB), 0 `rpmlint`
  errors, zero changes to default boot target or getty units.

## Repeat the checks

```sh
# GCC debug & release
meson setup build --wrap-mode=nodownload
meson compile -C build && meson test -C build --print-errorlogs

meson setup build-release --buildtype=release --wrap-mode=nodownload
meson compile -C build-release && meson test -C build-release --print-errorlogs
./build-release/excon-bench

# Clang ASan + UBSan
CC=clang meson setup build-sanitize -Db_sanitize=address,undefined -Db_lundef=false --wrap-mode=nodownload
meson compile -C build-sanitize
UBSAN_OPTIONS=halt_on_error=1 meson test -C build-sanitize --print-errorlogs

# Clang libFuzzer (replay, stream, combined input/render)
CC=clang meson setup build-fuzz -Dfuzz=true -Db_sanitize=address,undefined -Db_lundef=false --wrap-mode=nodownload
meson compile -C build-fuzz
ASAN_OPTIONS=quarantine_size_mb=16 UBSAN_OPTIONS=halt_on_error=1 \
  ./build-fuzz/tests/fuzz-replay -seed=29011 -runs=100000 -max_len=128
ASAN_OPTIONS=quarantine_size_mb=16 UBSAN_OPTIONS=halt_on_error=1 \
  ./build-fuzz/tests/fuzz-stream -seed=2027 -runs=100000 -max_len=256
ASAN_OPTIONS=quarantine_size_mb=16 UBSAN_OPTIONS=halt_on_error=1 \
  ./build-fuzz/tests/fuzz-input -seed=31337 -runs=100000 -max_len=256
```

## Remaining hardware-only gates (not deployed)

- Physical Spiffle laptop VT recovery, 100 VT switches, 20 suspend/resume
  cycles (including lid close) and USB keyboard hotplug while holding modifiers.
- Physical side-by-side Codex CLI 0.180.0 comparison against Kitty over SSH.
- 24-hour CI fuzz soak per target and 30-day continuous laptop soak.
