# Excon 1.0.0-rc1 qualification report

**Date:** 2026-12-26  
**Target distribution:** Mageia 10 x86_64  
**Scope:** Full implementation verification without host or laptop deployment.

## Environment and versions

- **Kernel:** `6.18.60-desktop-1.mga10` (`x86_64`)
- **Compilers:** GCC `15.2.0` (`cc (Mageia 15.2.0-1.mga10)`) and Clang `20.1.8`
- **Build tools:** Meson `1.10.1`, Ninja `1.13.1`, `rpmbuild`, `rpmlint`
- **Core libraries:** `libvterm 0.3.3` (private static patched build),
  `xkbcommon 1.13.1`, `libutf8proc 2.11.2`, `ncursesw 6.5.20250802`,
  `fontconfig 2.17.1`, `freetype2 26.5.20`
- **Seat and display libraries:** `libseat 0.9.2`, `systemd 258`,
  `libudev 258`, `libdrm 2.4.134`, `libinput 1.30.3`, `libcap 2.78`
- **VM fixture:** QEMU `10.2.4` (KVM, bochs DRM `1280x800` and OVMF EFI
  `nokmsboot` `1280x800`, BusyBox `1.37.0`, OpenSSH loopback)

## Build and automated test matrix

| Suite | Result | Notes |
|---|---|---|
| GCC debug (`build`) | **18 / 18 PASS** | `-Wall -Wextra -Wpedantic -Wshadow -Wformat=2 -Wformat-security -Wstrict-prototypes -Werror` |
| GCC release (`build-release`) | **18 / 18 PASS** | `-O3`, PIE (`DYN`), Full RELRO (`BIND_NOW`), NX stack, CET (`IBT`/`SHSTK`), SSP-strong, stack-clash, `_FORTIFY_SOURCE=3` (incl. `libvterm`) |
| Clang ASan + UBSan (`build-sanitize`) | **18 / 18 PASS** | `UBSAN_OPTIONS=halt_on_error=1`, 0 leaks |
| Headless (`build-headless`, `-Ddisplay=disabled`) | **14 / 14 PASS** | Builds and tests cleanly without seat/DRM deps |
| Valgrind (`--leak-check=full`) | **12 / 12 PASS** | `protocol`, `history`, `security`, `view`, `pattern`, `kms`, `panel-slots`, `replay`, `config`, `input`, `terminfo`, `render` — 0 errors, 0 leaks |
| `fuzz-replay` (ASan + UBSan) | **100,000 runs PASS** | `max_len=4096`, 0 crashes |
| `fuzz-stream` (ASan + UBSan) | **100,000 runs PASS** | `max_len=4096`, 0 crashes |
| `fuzz-input` (ASan + UBSan) | **100,000 runs PASS** | `max_len=4096`, 1,540 edges, 0 crashes |
| Man page lint (`groff -man -Tutf8 -ww`) | **3 / 3 PASS** | `excon.1`, `excon.5`, `excon-probe.1` |
| Offline Mageia 10 RPM build + `rpmlint` | **PASS (0 errors)** | `excon` (96 KiB) + `excon-terminfo` noarch (8.4 KiB, zero runtime deps); `%meson_test` 18/18 PASS |

## Disposable QEMU VM matrix

| VM suite | Backend | Build | Result | Live metrics |
|---|---|---|---|---|
| M2 display recovery (5 cycles) | DRM (`1280x800`) | Release | **PASS** | 11 FDs, byte-identical scanout, `SIGKILL`/`SIGTERM`/hotplug/revocation restored |
| M2 display recovery (5 cycles) | OVMF EFI (`nokmsboot`) | Release | **PASS** | 10 FDs, colour bars verified, `SIGKILL`/`SIGTERM`/keyboard loss restored |
| M3 interactive shell + Codex probes + `SIGKILL` | DRM (`44x116`) | Release | **PASS** | `PRIV_CHECK ok` (`Uid: 1000`, `NoNewPrivs: 1`, zero caps); 13 FDs constant; `Private_Dirty=7.88 MiB`, `PSS=9.01 MiB`, `RSS=11.98 MiB`; 0 orphan shells |
| M3 interactive shell + loopback SSH + `SIGKILL` | OVMF EFI (`50x160`) | Release | **PASS** | `PRIV_CHECK ok` (`Uid: 1000`, `NoNewPrivs: 1`, zero caps); 12 FDs constant; `Private_Dirty=5.45 MiB`, `PSS=6.62 MiB`, `RSS=9.61 MiB`; history visible on `/dev/vcs1` |
| M3 interactive shell + Codex probes + `SIGKILL` | DRM (`44x116`) | ASan + UBSan | **PASS** | `PRIV_CHECK ok`; 13 FDs constant; 0 sanitizer reports |
| M3 interactive shell + loopback SSH + `SIGKILL` | OVMF EFI (`50x160`) | ASan + UBSan | **PASS** | `PRIV_CHECK ok`; 12 FDs constant; 0 sanitizer reports |

## Security hardening and audit summary

- **Privilege model:** `excon` explicitly refuses PID 1 (`getpid() <= 1`),
  root or mismatched real/effective/saved UID/GID, `AT_SECURE`, and any
  ambient/effective/permitted/inheritable capabilities (dropping only
  `CAP_WAKE_ALARM`). It sets `PR_SET_DUMPABLE=0` at entry and locks down the
  parent parser/renderer with `PR_SET_NO_NEW_PRIVS=1` immediately after
  spawning the unprivileged child shell (`close_range(3, UINT_MAX, 0)`,
  `PR_SET_PDEATHSIG=SIGHUP`, `LIBSEAT_BACKEND` unset).
- **Private `libvterm-0.3.3` fixes (`subprojects/packagefiles/libvterm-bounds.patch`):**
  patched remote infinite-loop DoS in `CSI b` (`REP`), OOB reads/writes in
  `pen.c` SGR 38/48/colon handling and `vterm_state_getpen`, `DECSC`+resize+`DECRC`
  OOB cursor write, `DECSTBM`/`DECSLRM`+resize and `DECDWL`+`ICH`/`DCH` negative
  `memmove`, `DECRQSS` signed-char left-shift UB, `S8C1T` UTF-8 bracketed-paste
  desync, `screen.c` `moverect`/`erase` bounds, and `vsnprintf` negative-return
  handling.
- **Host/parser hardening:** capped single PTY read slices (`1 KiB`) with
  `EPOLLIN` backpressure pause/resume (`MC_QUEUE/2`..`MC_QUEUE/4`) against
  `DECRQSS` query-amplification DoS; restricted text VT mode to `K_UNICODE`
  with `default_utf8=1`; copied `getpwuid()->pw_shell` out of glibc static
  storage; enforced owner-only non-world-writable regular config files (`<= 8 KiB`);
  stripped Trojan Source bidi/tag characters (`U+061C`, `U+200E..200F`,
  `U+2028..2029`, `U+FEFF`, `U+E0000..E007F`); scrubbed terminal/history/KMS
  buffers with `explicit_bzero()`; bounded FreeType bitmap bearings and
  guarded libinput pointer floats with `isfinite()`.

## T7 resource and latency measurements (`build-release/excon-bench`)

Measured on `1920x1080` (`174x51` grid, 18 px monospace, 10,000 synthetic XKB
key events, zero dropped or duplicated events):

| Metric | Budget | Measured | Status |
|---|---|---|---|
| Idle key processing (p95) | `< 2,000 µs` | **0.63 µs** (p99 `0.64 µs`) | **PASS** |
| Loaded key processing (p99, >= 10 MiB/s) | `< 16,000 µs` | **1.23 µs** at **11.7 MiB/s** | **PASS** |
| 1080p software render | — | **2.65 ms** full / **0.20 ms** incremental | Recorded |
| Idle rendering | 0 frames after last damage | **0** (`epoll_wait` sleeps with `timeout=-1`; unchanged frames skipped) | **PASS** |
| Empty history private memory (excl. scanout) | `<= 20 MiB` | **9.14 MiB** bench / **5.45–7.88 MiB** live VM | **PASS** |
| Full history ring (10,000 styled UTF-8 rows) | `<= 16 MiB` and `<= 10,000` rows | **1.39 MiB**, **10,000** rows (`18.50 MiB` total incl. `7.9 MiB` scanout) | **PASS** |

## Acceptance test status (T1–T8)

| ID | Automated / VM status | Remaining physical hardware / soak gate |
|---|---|---|
| **T1** | **PASS** (`history`, `view`, VM EFI/DRM) | None (repeat on target laptop) |
| **T2** | **PASS** (`protocol`, `input`, `terminfo`, VM SSH) | Physical Kitty byte-for-byte comparison |
| **T3** | **PASS (synthetic SSH VM)** (`reader.c` + loopback `sshd` + `infocmp`) | Real Codex CLI `0.180.0` + physical laptop over SSH |
| **T4** | **PASS** (`render`, `view`, `pty-child`, VM `less`/`vim`/job control) | Visual font-zoom inspection on physical panel |
| **T5** | **PASS (VM + mock KMS/slots)** (DRM + OVMF EFI, `SIGKILL`, hotplug, revocation) | 100 laptop VT round trips, 20 suspend/resume/lid-close cycles, physical USB keyboard hotplug |
| **T6** | **PASS** (`security`, `allocation`, `config`, ASan/UBSan, Valgrind, 300k fuzz runs) | 24-hour CI fuzz soak per target |
| **T7** | **PASS (synthetic + live VM smaps)** (`excon-bench` + VM `/proc/PID/smaps_rollup`) | 10-minute idle power & 30-run warm startup on physical hardware |
| **T8** | **PASS (offline RPM build + CLI/hook tests)** (`excon` + `excon-terminfo`, `rpmlint`, Bash & Zsh `tty2` hook suite) | Signed URPM install/upgrade/uninstall on clean target VM/laptop |

## Known limitations

- DRM backend requires a single active connected DRM output; multi-head and
  cloned outputs are refused on DRM (`backend=text` works regardless).
- EFI-only text boots (`nokmsboot`) automatically select the 16-colour text VT
  backend; runtime font zoom and 24-bit colour require an active DRM output.
- Remote clipboard (OSC 52), inline graphics (Sixel / Kitty graphics), tabs and
  split panes are explicitly out of scope for 1.0.
