# Architecture and engineering decisions

## Session boundary

Start from an authenticated local text login. The launching shell waits
while Excon runs. The new interactive shell gets its own controlling
pseudo-terminal. The original login remains responsible for authentication
and session lifetime.

```text
Laptop on tty2                                  Workstation

keyboard -> libinput -> XKB ---+
                               v
                          key encoder
                               |
                               v
                              PTY <--> shell / ssh <--> sshd / PTY / Codex
                               ^
                               | data and replies
                               v
display <- DRM/KMS <- renderer <- terminal engine <--> history
```

Only the laptop owns the physical input and display. SSH carries the
terminal name and geometry in its [PTY request][ssh]. A server-side
program cannot recover a modifier that the laptop discarded.

Set `TERM=excon` and `COLORTERM=truecolor` in the child environment
once the corresponding tests pass. Ship a dedicated terminfo entry with
only verified capabilities. Include 256 colours, RGB support and the
actual cursor, key and screen sequences. Check each declared capability
against the engine. Avoid assuming that SSH forwards `COLORTERM`.
Distribute the same entry separately for remote hosts. Leave the parent
shell and system environment untouched.

## Proposed C modules

| Source area | Owns |
|---|---|
| `src/main.c`, `loop.c` | Lifecycle, file descriptors, timers and shutdown |
| `src/seat/` | libseat with logind, pause and resume, device access |
| `src/display/` | libdrm, connector, mode, scanout buffers and flips |
| `src/input/` | libinput, xkbcommon, compose, repeat and local shortcuts |
| `src/pty/` | Shell creation, job control, PTY I/O and child status |
| `src/term/` | Parser adapter, modes, grids, key encoding and replies |
| `src/history/` | Bounded rows, viewport, search and selection |
| `src/render/` | Fontconfig, FreeType, glyph cache and damaged cells |
| `src/config/` | Validated defaults, overrides and diagnostics |

Use C17 throughout the runtime. Keep the terminal, history and key encoder
independent of DRM, the clock and real devices. Test them with byte arrays,
synthetic events and a memory framebuffer.

### Event loop and PTY

- Use one `epoll` loop with nonblocking descriptors. Dispatch seat events
  first, then input, PTY traffic and presentation. Limit bytes and elapsed
  time per dispatch. Revisit ready sources fairly, including during floods.
- Use `signalfd` for lifecycle signals and one-shot deadlines for repeat,
  frame submission and timeouts. Sleep when idle. No permanent frame timer.
- Open a [UNIX 98 PTY][pty]. Create a new session and controlling slave,
  attach standard streams, reset child signals and close unrelated FDs.
  Run the user's interactive shell without sourcing login hooks again.
- Set the initial geometry before exec. Use [TIOCSWINSZ][size] after a
  grid change. Test foreground process groups, Ctrl+C, Ctrl+Z and `fg`.
- Serialize keyboard input, replies and paste on one bounded write queue.
  Handle short writes, EINTR, EAGAIN, hangup and child exit separately.
  Apply backpressure before saturation. Keep seat events responsive and
  cancel a stalled transfer explicitly instead of dropping half a sequence.

### Terminal engine decision

Start M1 with [libvterm][vterm] behind a narrow adapter. The engine consumes
output, owns both screens and exposes cell damage, scroll operations,
mode changes and ordered replies. The adapter exposes no engine types to
the renderer. Avoid a second escape parser scanning the same byte stream.

An in-memory C probe on the Mageia workstation found the following with
libvterm 0.3.3. It used the screen API, an output callback and the
unrecognised CSI fallback. `CSI` below means ESC followed by `[`.

| Input to the installed library | Observation |
|---|---|
| Shift+Left, Alt+Up via keyboard API | Emitted `CSI 1;2D`, `CSI 1;3A` |
| `CSI ?u` and `CSI >7u` | Reached the fallback |
| `CSI =8;2u`, `CSI <u` and `CSI <1u` | Did not reach the fallback |
| `CSI ?2026h` followed by `CSI ?2026$p` | Replied `CSI ?2026;0$y` |

Reproduce the observations as tests. Check effects on cursor state and
callbacks. Prefer a supported hook that can handle an entire parsed
control before default processing. If necessary, evaluate a small,
reviewable upstream patch with regression tests. If the patch cannot be
maintained, evaluate another C engine against the same tests before M3.
Do not silently remove keyboard negotiation from the release.

### Input and terminal behaviour

1. Translate physical events through [xkbcommon][xkb]. Start with the
   configured system layout and allow a user override. Distinguish AltGr,
   Alt, Shift, compose, key repeat and release across multiple keyboards.
2. Reserve Ctrl+Alt+F1 through F12 for local VT requests. Consume both
   edges of a local shortcut. Preserve plain Alt+arrows and Shift+arrows
   for applications. Avoid hard-coded mappings to individual Codex actions.
3. Use conventional VT keys until the application negotiates the
   [Kitty keyboard protocol][keys]. Implement query, set, push, pop,
   per-screen flag stacks and reset. Cover flags 1, 2, 4 and 8, including
   combinations, and report only supported flags. Cap each stack at 16.
   Drop the oldest entry on overflow and reset on an empty pop.
4. Reply in stream order to keyboard queries, device attributes, cursor
   position, supported mode queries and default colour probes. Keep the
   [Codex startup sequence][probe] and [keyboard modes][modes] as fixtures.
   Never echo untrusted query payloads as input.
5. Support normal and alternate buffers, scrolling regions, 16/256/RGB
   colour, bracketed paste, focus events and SGR mouse reporting. For
   synchronized updates (mode 2026), defer presentation only. Force a
   refresh within 150 ms if the application never ends the update.

### History, search and clipboard

- Capture primary rows displaced past the top, including scroll regions
  starting at row zero above a fixed prompt. Exclude in-place updates,
  internal panes and alternate-screen redraws. Handle explicit history
  clearing and terminal reset. Check what the engine exposes for soft wraps.
- Limit the ring to 10,000 rows or 16 MiB including metadata, whichever
  comes first. Encode text and style runs compactly. The probed 40-byte
  cell would cost about 49 MiB for 10,000 full 128-column rows alone.
- Anchor by row ID while output continues. Indicate new lines, clamp to
  the oldest surviving row on eviction and mark the loss visibly. Search
  literal UTF-8 across soft wraps in bounded slices. In history mode use
  arrows, Home, End, `/`, `n`, `N` and Esc locally. Never send search text.
- Shift+PgUp and Shift+PgDn browse primary history. Route the wheel to
  history unless the application requested mouse reporting. Preserve
  alternate-screen application navigation. A terminal cannot reconstruct
  text that a full-screen application never scrolled.
- In history mode use Space to anchor a selection, arrows to extend and
  Ctrl+Shift+C to copy. Also allow drag selection. Ctrl+Shift+V pastes from
  the session-local clipboard. Strip unsafe control bytes, cap copies and
  confirm multiline paste. Honour bracketed paste only when enabled.
  Clear the clipboard on exit.

### Display and seat lifecycle

Use [logind session access][logind] through libseat. Refuse remote,
non-foreground, privileged or inactive launches before taking devices.
Use the active panel and mode first. Check [DRM dumb buffer support][drm],
format, dimensions, stride and mapped length before drawing. Use two
CPU-rendered XRGB8888 buffers and a bounded glyph cache. Track stale
regions per buffer. Repaint fully after reacquisition or lost damage.

| State | Required action |
|---|---|
| Starting | Validate config and seat, save TTY state, acquire in stages |
| Active | Accept local input, update PTY and present damaged regions |
| Pausing | Stop input and flips, cancel repeats, release devices, acknowledge |
| Inactive | Service PTY and lifecycle only, discard stale input |
| Resuming | Reopen devices, rebuild XKB state, check mode, resize, redraw |
| Stopping | Close PTY, reap child, release resources, restore text mode |

Route VT requests through libseat. A request can fail. Change state on
the actual seat event. During acquisition establish one owner for kernel
keyboard and graphics mode changes. Suppress duplicate input on the
underlying VT. Do not race logind with a second VT-switch controller.

Unwind acquired resources in reverse order on every error. A killed
process cannot run cleanup. M2 must demonstrate recovery through session
and kernel cleanup, or add a minimal unprivileged supervisor that owns
restoration and never parses PTY data. If neither works, block release.

The [M2 display client](display-test.md) exercises this lifecycle without
a PTY. It polls a fixed set of five descriptors. The planned epoll loop,
rendering cache and PTY queues belong to the interactive implementation.

### Configuration and safety

Use built-in defaults with optional per-user settings for layout, font,
history limits and shortcuts. Provide a small, documented schema, reject
unknown keys and unsafe sizes before taking the seat, and support a
defaults-only launch. Keep the rescue chord available. Store settings in
`$XDG_CONFIG_HOME/excon/` with the usual `~/.config` fallback.

- Validate dimensions and checked arithmetic before allocation. Assign
  one owner and cleanup path to every buffer, mapping and descriptor.
- Bound parser strings, parameter counts, pending output, selection,
  caches and screen dimensions. Ignore unsupported strings through their
  terminator. Fail safely on allocation failure, even in dependencies.
- No setuid, ambient capabilities, permanent input group, device permission
  changes, listening sockets, output recording or raw key logging.
- Ignore OSC 52 reads and writes, file transfers, images and remote
  control. Never run commands, open links or access files on PTY request.
  Keep terminal contents out of logs, diagnostics and automatic core dumps.

[ssh]: https://www.rfc-editor.org/rfc/rfc4254.html#section-6.2
[pty]: https://man7.org/linux/man-pages/man7/pty.7.html
[size]: https://www.man7.org/linux/man-pages/man2/TIOCSWINSZ.2const.html
[vterm]: https://www.leonerd.org.uk/code/libvterm/
[xkb]: https://xkbcommon.org/doc/current/
[keys]: https://sw.kovidgoyal.net/kitty/keyboard-protocol/
[probe]: https://github.com/openai/codex/blob/rust-v0.180.0/codex-rs/tui/src/terminal_capabilities/terminal_probe.rs
[modes]: https://github.com/openai/codex/blob/rust-v0.180.0/codex-rs/tui/src/terminal_capabilities/keyboard_modes.rs
[logind]: https://www.freedesktop.org/software/systemd/man/latest/org.freedesktop.login1.html
[drm]: https://www.kernel.org/doc/html/latest/gpu/drm-uapi.html
