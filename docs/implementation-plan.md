# Excon implementation plan

**Status** — All software milestones (M0–M5) are implemented and verified in
headless, sanitizer, Valgrind, libFuzzer, offline Mageia 10 RPM and disposable
QEMU VM (DRM and OVMF EFI + loopback SSH) suites. See the
[qualification report](release-report.md) and [progress](progress.md) for
measured results. Physical hardware qualification on Spiffle (native laptop VT
trials, suspend/resume cycles, physical Kitty vs Codex 0.180.0 comparison,
24-hour fuzz soak and the 30-day endurance soak) remains before shipping 1.0.
Excon is a working name. This plan supersedes the initial exploration
in `console-notes.md` for implementation decisions.

## End result

Ship a native Mageia 10 x86_64 RPM for a full-screen terminal written in
C17. One unprivileged process renders one shell on one local virtual
terminal (VT), starting with tty2. It drives the laptop display and keyboard
directly without X11, Wayland, a window manager or a desktop environment.

The laptop runs Excon. The workstation runs ordinary SSH and Codex.
The workstation only needs the matching terminal description. No background
network service or remote rendering agent is required.

Keep Mageia's normal `agetty`, login and PAM path. The default installation
changes no login behaviour. Users can run `excon` after login or opt in
to automatic start after login on tty2. Preserve tty1 for recovery.
Replacing the login prompt itself is a separate decision after 1.0.

## Release goals

| ID | User outcome | Proof |
|---|---|---|
| G1 | Read, search and copy older output while new output arrives | T1 |
| G2 | Answer Codex questions over SSH using the original keys | T2, T3 |
| G3 | Read colour, UTF-8 and wide text and paste multiline input | T3, T4 |
| G4 | Switch VTs, suspend, reconnect devices and recover from failure | T5 |
| G5 | Protect local files and clipboard from remote terminal commands | T6 |
| G6 | Leave the console idle on battery and type under heavy output | T7 |
| G7 | Install, try, enable and remove it without losing a login | T8 |

The [acceptance tests](acceptance.md) define the limits of each claim.
Kitty is the reference for supported behaviour. Compare the same Codex
build, settings, font size, window dimensions and SSH destination.
When goals compete, preserve login recovery and data safety first, then
input and output correctness, then resource use. Defer optional features.

## Non-goals for 1.0

- Kernel patches, boot graphics, serial lines, a new SSH server, a login
  manager, a lock screen or replacement authentication code.
- A privileged terminal parser, a system-wide input daemon or automatic
  takeover of every VT. No service that survives logout.
- Session persistence after a crash. A lost session is possible. A machine
  that needs a reboot to regain its console fails the release tests.
- Tabs, splits, remote desktop, inline images, GPU acceleration, simultaneous
  displays, ligatures or complete compatibility with every Kitty extension.
- Reconstructing an application's private transcript from screen repaints,
  changing Codex settings or sending synthetic Codex commands.
- A universal hardware claim. Publish tested devices, drivers, resolutions
  and known limitations with each release.

## Work in order

Each milestone produces a testable result. Keep the tests when moving on.
M1 and M2 settle the two largest risks before the first interactive shell.

### M0 — Establish the baseline

- Create the Meson and Ninja build, a headless C test target and separate
  sanitizer builds. Start with `src/`, `tests/` and `packaging/`.
- Record laptop hardware, panel mode, keyboard layout, local terminal type,
  remote terminfo, kernel, driver, SSH and Codex versions. Check that the
  stock rescue login works. The SSH workstation cannot supply laptop data.
- Compare the Linux console and Kitty using the same synthetic text, key
  sequences and test questions. Include KMSCON and bcon where available.
  Keep only synthetic fixtures and measurements.

**Exit** — Reproduce the two reported failures and record the working
reference behaviour. A clean checkout builds and runs tests without a seat.

### M1 — Prove the terminal protocol in memory

- Evaluate the system libvterm with the [adapter experiment][adapter].
  Send the Codex startup queries, nested mode changes, keystrokes, partial
  reads, resizes and scroll regions through a headless test harness.
- Exercise the same streams in one write and split at every byte boundary.
  Compare replies, cells, wrap metadata and history. Start fuzzing here.
- Select the C engine and document its version, licence, patch burden,
  failure behaviour and update strategy. Block integration if controls are
  dropped, interpreted twice or answered out of order.

**Exit** — The local T2 cases pass without a GPU, using a mock seat.
A fixed prompt stays below scrolling output and the displaced rows can
be recovered in order.

### M2 — Prove safe display ownership

- Build a minimal seat and display client in a VM, then on a spare laptop
  VT. Draw a test pattern. No shell or untrusted output yet.
- Treat Spiffle's existing text boot as a required configuration. Detect
  display support before taking session control. Prototype a path for the
  EFI-backed console in a disposable guest. Demonstrate ordinary-user
  access, keyboard recovery, VT isolation and crash cleanup before trying
  it on the laptop. Preserve the boot entry and stock login services.
- Test pause, resume, device loss, failure halfway through acquisition,
  normal exit and forced process death. Verify a second login beforehand.
- Document which state logind restores. If a failure strands the VT,
  implement and test the recovery path before adding a shell.

**Exit** — Pass the display and recovery cases of T5. From a normal login,
the user can start and stop the test pattern on Spiffle without
administrative access. A refusal is a safety check only.

### M3 — Deliver the first usable local shell

- Connect the seat, renderer, terminal engine and pseudo-terminal (PTY).
  Add job control, resizing, font fallback and keyboard layouts.
- Implement bounded history, search, keyboard selection, local copy and
  paste. Add the mouse wheel and drag selection. Preserve the viewport
  when the shell prints more lines.
- Ship a development terminfo entry. Exercise a shell, `less` and Vim.
  Add a memory and latency report to each reference run.

**Exit** — T1 and T4 pass locally. Closing the child shell restores the
launching shell with echo, cursor and job control intact.

### M4 — Prove the laptop-to-workstation workflow

- Install the tested terminfo entry on the SSH endpoint. Run T2 through
  T4 on the physical laptop with no multiplexer and stock Codex keybindings.
- Exercise the normal Codex screen choice and explicit inline mode. Check
  colours, line wrapping, keyboard modes and history independently.
- Repeat after a VT switch and a suspend cycle. Confirm ordinary shell
  input still works after exiting Codex and disconnecting SSH.

**Exit** — Both user-reported problems have a passing end-to-end test.
This is the first candidate for voluntary daily use on tty2.

### M5 — Package, harden and qualify

- Ship `excon` and a separate `excon-terminfo` package. Include a
  manual, sample configuration, troubleshooting guide, optional tty2
  login hook and a rollback procedure. Provide `excon --check` for
  non-destructive checks of the session, fonts, config and terminfo.
- Complete the fault tests, resource measurements, clean-install and
  upgrade tests. Run the endurance test on the packaged release candidate.
- Publish a release report with hardware, versions, pass/fail results and
  outstanding limitations. Repeat affected tests after every fix.

**Exit** — All eight tests pass on the declared hardware and the release
report satisfies the [release criteria][release].

## Delivery estimate

For one experienced full-time C developer, budget 3–6 weeks for M0–M2,
6–12 more for M3–M4 and at least 8 more for M5 including the soak. These
are planning ranges. Re-estimate after M1 and M2 using the actual engine
work and hardware results. A new parser or extra driver backend needs a
separate estimate and scope review.

[adapter]: architecture.md#terminal-engine-decision
[release]: acceptance.md#release-decision
