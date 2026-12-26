# Version 1.0 acceptance tests

These are proposed release requirements. [Headless tests](progress.md)
cover parts of T1, T2, T4 and T6. The [display fixture](display-test.md)
covers the VM portion of T5. Full release qualification remains open.
Run T1, local T2 and memory renderer cases of T4 in continuous integration.
Run seat and packaging tests in a disposable Mageia VM before real hardware.
Repeat the end-to-end tests on the target laptop. Keep a working stock VT
and a separate recovery login available during failure tests.

Record the commit, package versions, kernel, driver, hardware, panel mode,
locale, keyboard layout, terminal dimensions, font and test result. Use
synthetic content only. Save counts, timings and expected differences.
Never collect real prompts, passwords or keystrokes as fixtures.

## T1 — Read a long answer

1. In a 128 × 48 primary grid, print 500 numbered lines with markers on
   lines 10, 250 and 490. Repeat with a fixed six-row prompt at the bottom
   and a scrolling region above it. Repeat with soft wraps and wide text.
2. Press Shift+PgUp repeatedly. Find each marker with `/`, navigate between
   matches and copy a selection spanning a wrap. Confirm the PTY receives
   no navigation or search bytes. The fixed prompt never enters history.
3. Keep line 250 in view while 100 more lines arrive. The same text stays
   anchored and the new-output indicator advances. Shift+PgDn or End
   returns to live output. The draft and cursor are unchanged.
4. Exceed each history limit independently. Check the first retained row,
   visible eviction notice and invalidated selection. Resize twice. No
   duplicated lines, split wide cells, stale pointers or unbounded growth.
5. Enter and leave an alternate screen. Its redraws never appear in primary
   history. Clear history explicitly and confirm search finds no old text.

## T2 — Prove what reaches the application

Feed synthetic events into a raw PTY reader. Compare the exact bytes with
the [keyboard specification][keys]. Here `CSI` is the two bytes `1b 5b`.
Use no lock modifiers for these examples.

| Stimulus | Expected result |
|---|---|
| Plain Left, normal cursor mode | `CSI D` |
| Shift+Left / Right in legacy mode | `CSI 1;2D` / `CSI 1;2C` |
| Alt+Up / Down in legacy mode | `CSI 1;3A` / `CSI 1;3B` |
| `CSI ?u` then `CSI c` after reset | `CSI ?0u` before device attributes |
| `CSI >1u` then Shift+Enter | `CSI 13;2u` |
| Push 7, add 8, remove 8, pop, query after each | Flags 7, 15, 7, 1 |
| Pop once more, then query | Flags 0 |
| Ctrl+Alt+F1 | Local seat request, no F1 sequence on the PTY |

Test nested main and alternate screens, reset, stack limits, repeat,
release, rapid chords, held modifiers across a VT switch and a second
keyboard. Test the US and Norwegian layouts including AltGr, dead keys
and æøå. Repeat the byte tests through SSH. Compare the ordered round trip
with Kitty and document any intentional differences.

## T3 — Answer a Codex question over SSH

Use the same account, test data, geometry and default keymap in Kitty
and Excon. Start with Codex CLI 0.180.0, the reported version, then
repeat with the supported release at shipping time. Use a test thread
with two pending questions, one multiple-choice and one free-text.

1. From tty2, SSH to the workstation. Confirm `infocmp "$TERM"` succeeds
   there and identifies `excon`. Use no tmux, key remaps or forwarded
   desktop environment variables. Record the negotiated screen mode.
2. Run `codex`. Leave a draft. Open a pending question with Shift+Left,
   move back with Shift+Right and verify the draft. Repeat with Alt+Up
   and Alt+Down. The laptop must stay on tty2 throughout.
3. Choose an option with plain arrows and Enter. Answer the other question
   with text. Verify one answer per submission and no stray escape text.
   Shift+Enter inserts a newline in a draft. Enter submits once.
4. Read the beginning of a long response. On the primary screen test
   Shift+PgUp and local search. In a full-screen view test Ctrl+T, PgUp,
   search and `q`. Repeat with `codex --no-alt-screen` and require that
   Shift+PgUp reaches the first marker directly.
5. Compare colour swatches, panel borders, emphasis, cursor placement,
   wrapping and paste with Kitty. Record application-specific differences.
   Recheck after resume, resize, SSH disconnect and reconnect. Verify the
   shell has no stuck modifiers or leaked terminal modes.

Use the [question actions][actions] and [keymap][keymap] as the baseline.
A visible shortcut hint alone does not count as a successful answer.

## T4 — Render and edit correctly

- Check ASCII, box drawing, combining accents, double-width characters,
  Norwegian text, missing glyphs, malformed UTF-8 and font fallback.
  Verify widths, copied text, cursor position, erase and wrap at both edges.
- Exercise 16, 256 and 24-bit colours, bold, italic, underline, reverse,
  focus, alternate buffers, mouse reporting and a missing end-of-update.
  Compare damaged frames with complete redraws using the same fixed font.
- Test keyboard and mouse selection, wheel scrolling and cancelled paste.
  A confirmed multiline paste arrives as one bracketed paste when enabled.
  Embedded control bytes cannot terminate the bracket early.
- Change font size while running a local shell, Vim, `less` and an SSH
  shell. Verify `stty size`, redraw, job control and restoration on exit.

## T5 — Survive device changes and faults

- In a VM, run 1,000 VT round trips under output load. On the laptop run
  100 round trips and 20 suspend/resume cycles, including lid close.
  Ensure the inactive session receives no physical input and issues no
  display updates. Require a correct first frame and working keys on return.
- Disconnect and reconnect a USB keyboard while holding a modifier. Exercise
  panel loss, a denied seat, missing fonts, invalid settings, a failed mode
  change and simulated device revocation. Test cold start and active use.
- Inject failure after each acquisition step. Terminate the process normally,
  then force-kill it in the test environment. Check the stock VT, keyboard,
  text mode, echo, child reaping, descriptor counts and ability to relaunch.
  A crash may lose the shell. No recovery may require a reboot or blind
  commands typed into a blank display.

## T6 — Bound untrusted data

- Build with GCC and Clang warnings enabled. Run AddressSanitizer and
  UndefinedBehaviorSanitizer on the engine, adapter and history tests.
  Test allocation failures and malformed or fragmented control sequences.
- Fuzz parsing, resizing, scrollback and input state transitions in CI.
  Require a 24-hour sanitizer run per target before release. Keep a small
  regression fixture for each failure. Block on crashes, leaks, hangs,
  out-of-bounds access or undefined behaviour.
- Use a canary clipboard and synthetic paths. Verify remote output cannot
  extract or replace the clipboard, read a file, run a command, change the
  local VT or start a network connection. Inspect logs and inherited FDs.
  Confirm that a subsequent login cannot retrieve the previous history.

## T7 — Meet the resource budget

Measure these proposed targets with a release build, a
1920 × 1080 reference mode, one shell, a static cursor and the same font.
Record results at the laptop's native resolution as well. If the panel
lacks that mode, use a second reference device for the fixed-size run.

| Metric | Proposed threshold and method |
|---|---|
| Idle CPU | Under 0.1% of one core over 10 quiet minutes |
| Idle rendering | Zero frame submissions after the last damage |
| Warm startup | p95 under 100 ms from exec to first frame over 30 runs |
| Key processing | p95 under 2 ms from input dispatch to PTY write |
| Loaded input | p99 under 16 ms during sustained scrolling output |
| Empty history | At most 20 MiB private memory excluding scanout |
| History | At most 16 MiB including the index, and at most 10,000 rows |

Measure 10,000 synthetic key events at idle and under a 10 MiB/s PTY
stream. Measure time to visible local echo separately. Exclude SSH and
model latency from the input budget. Record output throughput and dropped
or duplicated input. A fast run with lost input fails.

Report private memory from `/proc/PID/smaps`, total PSS and RSS, mapped
display bytes from actual buffer sizes, and peak usage with full history.
Count all Excon processes. Exclude the shell and applications. Avoid
subtracting unaccounted GPU memory twice. Compare idle power with the
stock console at fixed brightness and power policy over three matched runs.

## T8 — Install, opt in and roll back

1. Install the signed RPM with URPM on a clean Mageia 10 VM. Confirm the
   default boot target and getty units are unchanged. Test a manual launch
   with no config, the diagnostics command and a normal return to the shell.
2. Install only `excon-terminfo` on a test SSH host. Also test a user
   install from the shipped source with `tic -x -o ~/.terminfo excon.ti`.
   On a host lacking the entry, confirm `infocmp excon` fails. Install
   the entry and require a successful check and T3 rerun. Document how to
   reconnect from tty1 if the remote shell cannot initialise correctly.
3. Opt in on tty2 only. The login hook must require an interactive local
   login on that exact VT, skip nested shells and SSH, check the binary
   exists and fall back to the original shell on startup failure. Test
   upgrade, logout, reboot and a missing executable. No restart loops.
4. From tty1, remove the tty2 login hook. Close the tty2 session before
   uninstalling. Log in again on tty2. Confirm plain text login, shell,
   SSH and all original VT shortcuts work.

## Release decision

Run the packaged candidate for 30 continuous days on the reference laptop.
Mix long idle periods, output floods, searches, SSH sessions, VT switches
and sleep cycles. Sample settled memory and descriptor counts daily after
the same warm-up workload. Require stable counts and no sustained growth.

Ship only with passing T1–T8 evidence, no unresolved safety or recovery
failures, no unexplained crashes and a tested rollback. Restart the soak
after a crash or a change to the runtime under test. Document every
unsupported GPU and configuration encountered. Changes to numeric targets
need measured justification and an explicit revision to this plan.

[keys]: https://sw.kovidgoyal.net/kitty/keyboard-protocol/
[actions]: https://github.com/openai/codex/blob/rust-v0.180.0/codex-rs/tui/src/keymap_setup/actions.rs
[keymap]: https://github.com/openai/codex/blob/rust-v0.180.0/codex-rs/tui/src/keymap.rs
