# M2 display and recovery test

`excon-display` is a short, foreground C17 program for a spare Linux
virtual terminal (VT). It draws a fixed calibration pattern, accepts Escape
and Ctrl+Alt+F1 through F12, then returns to the login shell. It runs no
shell of its own. It cannot change how the current SSH client displays Codex.

**Status** — Verified on virtual hardware for both DRM (`--run`) and OVMF EFI
text (`--text`) paths, including 1,000 VT round trips and interactive
`excon` shell/SSH VM suites. Physical Spiffle hardware trials remain ahead
(do not deploy without a working stock tty1 recovery login).

## Spiffle

The read-only hardware check on 2026-12-26 found Mageia 10 running the
same kernel as the VM, booted with `nokmsboot` and runlevel 3. The text
console uses EFI VGA at 1024 × 768 with 32 bits per pixel and a stride
of 4096 bytes. NVIDIA exposes one DRM card. The eDP panel reports
`connected` and `disabled`. All external outputs are disabled too.
Linux reports [connector enablement][enabled] separately from physical
connection.

To support EFI-only text boots without root, `/dev/fb0` access or global keymap
changes, Excon now implements an automatic text VT backend (`src/display/text.c`,
`src/render/console.c`). When `backend=auto` finds zero enabled connected DRM
outputs, `excon` switches the authenticated VT display mode back to
`KD_TEXT` while `systemd-logind` retains `K_OFF` keyboard suppression, reads
physical keyboards via `libinput` + XKB, renders sanitized 16-colour diffing
frames to the VT, and restores clean text mode on exit or `SIGKILL`. Both
`excon-display --text` (1,000 VT round trips) and `excon` (interactive
shell, loopback SSH, Codex probes, scrollback, `less`, `vim`, job control,
`SIGKILL` recovery) passed inside an OVMF EFI + `nokmsboot` QEMU guest.

Physical testing on Spiffle (VT switching, suspend/resume, Codex over SSH)
remains required before opting in to automatic start on tty2.

[enabled]: https://github.com/torvalds/linux/blob/v6.18/drivers/gpu/drm/drm_sysfs.c
[devices]: https://github.com/systemd/systemd/blob/v258/src/login/logind-session-device.c

## Build and test from SSH

From the repository root, with the [display dependencies](../packaging/README.md)
present, run

```sh
meson setup build -Ddisplay=enabled
meson compile -C build
meson test -C build --print-errorlogs
./build/excon-display --check
```

For an existing build use `meson configure build -Ddisplay=enabled`.
The last command checks the launching session only. It should refuse SSH,
a PTY, a background process, root and an inactive VT. It takes no devices.
A pass leaves DRM compatibility and keyboard availability untested.

The automated tests use memory, temporary files, mock DRM calls and an
isolated PTY. The KMS test injects failures at device capability checks,
output discovery, allocation, mapping, framebuffer registration, modeset,
flip submission, event processing and restoration. It checks release order
and verifies that revocation prevents further DRM calls.

## Repeat the VM test

The optional [VM runner](../tests/vm/run.py) targets Mageia 10 x86-64.
It needs Python 3, KVM access, a readable running kernel in `/boot`,
matching xz-compressed atkbd, evdev and bochs modules, cpio, static
BusyBox, QEMU for x86-64, SeaBIOS and VGA BIOS. It uses the host's
systemd, PAM, D-Bus, polkit and libinput binaries and distribution rules.
See [build notes](../packaging/README.md) for package names.

```sh
python3 tests/vm/run.py
python3 tests/vm/run.py --client build-release/excon-display --cycles 1000
```

The first command runs five round trips. The second requires a release
build. The runner also accepts `--qemu`, `--busybox` and `--vgabios` paths
for extracted packages. Run as an ordinary user with trusted local binaries.
Only the Python entry point runs on the host. The scripts in `tests/vm/`
belong inside the guest.

The runner builds a temporary initramfs from an allowlist and boots QEMU
with no disk, network or host display. Its two test logins use synthetic
accounts. A separate guest service observes scanout, switches VTs and
injects faults. Only the guest uses automatic login and root test controls.
The tested program runs as UID 1000. Closing the VM discards the fixture.

### Results on 2026-12-26

Tested with the Mageia 10 kernel `6.18.60-desktop-1.mga10`, systemd 258.7,
libseat 0.9.2, libinput 1.30.3, libdrm 2.4.134 and QEMU 10.2.4 using
KVM, VGA, bochs DRM and a PS/2 keyboard. The panel was 1280 × 800.

| Check | Observation |
|---|---|
| First scanout and return | The second buffer was visible. Both captured frames matched byte for byte. |
| Keyboard route | Ctrl+Alt+F2 reached tty2. Typed text arrived there. Alt+F1 returned to the test. |
| Escape, timeout, TERM | Text scanout, echo and the foreground VT checks returned. |
| Forced kill | The stock screen became visible, accepted typed input and allowed relaunch. |
| TERM on inactive VT | tty2 kept text scanout. tty1 passed its checks after switching back. |
| DRM change notification | A synthetic udev change ended the test and restored text. |
| Loss of only keyboard | Unloading atkbd ended the test. Startup without a keyboard failed cleanly. Reload allowed a fresh launch. |
| 1,000 round trips | 1,001 completed flips including startup. The active client held 11 FDs after each return. No card or input FD remained at the inactive checks. |

The loop writes continuously to the second text VT. It samples DRM state
and descriptors on each round trip. The pixel comparison and keyboard
injection run in the separate key-driven case. This is a display test.
PTY output load, USB hardware, real panel loss, lid close, driver hangs,
sleep and power use still need testing.

## Try a spare laptop VT

1. Confirm a working stock login on tty1 and a second way to reach the
   **laptop** if its panel stays blank. Check that you can switch between
   tty1 and tty2 before starting. Do not use the only recovery console.
2. Log in normally on tty2 at the laptop keyboard. Disconnect external
   monitors for this first trial. Run the following in the project directory.

   ```sh
   ./build/excon-display --check
   ./build/excon-display --run
   ```

3. Look for an unbroken white border, eight colour bars, a grey ramp and
   fine checkerboards. A green centre strip at the bottom confirms that
   the second buffer reached the display. A persistent orange strip
   indicates a missing flip. Escape should restore the prompt. The default
   test ends after 15 seconds. The deadline also runs while switched away.
4. For a switch test, use `./build/excon-display --run 60`. Press
   Ctrl+Alt+F1, verify typing on tty1 and use the stock console shortcut
   to return to tty2. Check the pattern, press Escape, then check typing,
   echo and another `--check`. The duration accepts 1 through 300 seconds.
5. If the panel stays blank, use the separate login to the laptop.
   Identify the exact test PID and VT with `ps -u "$USER" -o pid,tty,args`.
   Send `kill -TERM PID` to that test process. If it is stuck, the VM also
   exercised `kill -KILL PID`. Never type recovery commands into a blank
   screen. Stop hardware trials if the stock VT fails to recover.

Record the GPU, driver, keyboard, mode, switch counts and any recovery
failures. The full [T5 gate](acceptance.md#t5--survive-device-changes-and-faults)
includes 100 hardware round trips and 20 suspend/resume cycles.

## Who owns restoration

- The client checks its controlling terminal, process group, UID, active
  logind session, seat and kernel VT state. It drops the ordinary
  [pam_systemd wake-alarm capability][pam] and refuses other capabilities.
  It accepts only the kernel's default keyboard mode.
- The [libseat logind backend][seat] requests session control. On the
  tested [systemd version][session], logind owns keyboard suppression,
  graphics mode and VT switch signalling. The client never installs a
  second VT controller or changes termios. A denied switch ends the test.
- The client accepts one primary DRM card and one active connected output.
  It keeps the mode, creates two XRGB8888 dumb buffers and requests one
  page flip. Each mapping is capped at 128 MiB. The event loop sleeps
  between input, device, signal and display events. A pending flip has a
  two-second deadline. The run deadline cannot interrupt a stuck kernel
  or synchronous D-Bus call.
- On pause the client closes devices and drops mappings before acknowledging
  the seat. It issues no modesets on the inactive VT. On return it enumerates
  devices again, creates fresh keyboard state and redraws both buffers.
- On an active exit the client attempts to restore the saved CRTC and
  framebuffer, releases its resources and closes the seat. After a kill
  there is no client cleanup. The kernel closes process descriptors and
  logind releases session control when the bus peer disappears. The tested
  [VT restore routine][restore] sets text mode, the kernel default keyboard
  mode and automatic VT switching. It can also reset VT device permissions
  and ownership. It does not preserve arbitrary custom keyboard modes or
  promise to restore an exact previous framebuffer after a crash.

This test leaves login services unchanged. Interactive shell integration
remains gated on physical recovery and the outstanding terminal tests.

[pam]: https://www.freedesktop.org/software/systemd/man/latest/pam_systemd.html
[seat]: https://github.com/kennylevinsen/seatd/blob/0.9.2/libseat/backend/logind.c
[session]: https://github.com/systemd/systemd/blob/v258/src/login/logind-session.c
[restore]: https://github.com/systemd/systemd/blob/v258/src/basic/terminal-util.c
