# Excon troubleshooting, opt-in and rollback

Keep **tty1** as an unmodified stock Linux recovery console at all times.

## Non-destructive diagnostics

Run `excon --check` from a local VT (or over SSH to check config, layout,
fonts and terminfo without claiming a VT):

```sh
excon --check
excon --check --defaults
```

It reports:
- `Config` — defaults vs user file validation
- `Backend` — `drm` (when one active connected DRM output exists) or `text`
  (EFI/text console fallback)
- `Layout` — resolved XKB layout/variant
- `Font` — Fontconfig + FreeType scalable font status
- `Terminfo` — presence of the `excon` terminfo entry
- `Shell` — user login shell executability
- `Active local VT` — unprivileged foreground `seat0` tty login status

Run `excon-probe` locally or over SSH to compare the active `$TERM`,
`linux` and `xterm-kitty` terminfo capabilities without reading keystrokes.

## Installing terminfo on a remote SSH host

Remote hosts only need the `excon` terminal description. Choose one of:

1. **System package (Mageia 10):** install `excon-terminfo` on the SSH host.
2. **User-local install (any POSIX/Linux host, no root required):** copy
   `/usr/share/excon/excon.ti` (or `data/excon.ti`) to the remote
   host and compile it into `~/.terminfo`:

   ```sh
   tic -x -o ~/.terminfo excon.ti
   infocmp excon
   ```

### Recovering if a remote SSH shell cannot initialize `TERM=excon`

If you connect to a host that lacks the `excon` terminfo entry and the
remote shell or TUI behaves poorly:

1. Disconnect the SSH session (`~.` after Enter if needed), or press
   **Ctrl+Alt+F1** to switch to the stock Linux console on **tty1**.
2. Reconnect with an explicit fallback terminal type until you install the
   entry:

   ```sh
   TERM=xterm-256color ssh user@host
   ```
3. Install `excon-terminfo` or run `tic -x -o ~/.terminfo excon.ti` on
   the remote host, verify `infocmp excon` succeeds, then reconnect
   normally from Excon on **tty2**.

## Optional automatic start on tty2

The default RPM installation modifies no login scripts, boot targets or getty
units. To opt in on **tty2** only:

- **Bash** (`~/.bash_profile`):

  ```sh
  [ -r /usr/share/excon/tty2-login-hook.sh ] && . /usr/share/excon/tty2-login-hook.sh
  ```

- **Zsh** (`~/.zprofile`):

  ```zsh
  [[ -r /usr/share/excon/tty2-login-hook.zsh ]] && source /usr/share/excon/tty2-login-hook.zsh
  ```

The hook checks that the shell is interactive, unprivileged, not over SSH
(`SSH_CONNECTION`/`SSH_TTY`/`SSH_CLIENT`), not inside Kitty
(`TERM=*kitty*`/`KITTY_WINDOW_ID`), not already inside Excon/tmux/screen, on
exact `/dev/tty2`, and that `excon` exists in `PATH`. If startup fails or the
binary is removed, it falls back once to your normal login shell without
looping.

## Rollback procedure

1. Switch to **tty1** (**Ctrl+Alt+F1**) and log in on the stock console.
2. Remove the opt-in line from `~/.bash_profile` or `~/.zprofile`.
3. Switch to **tty2**, exit Excon (`exit` or `Ctrl+D`), and log out.
4. Uninstall the packages with URPM if desired:

   ```sh
   sudo urpme excon excon-terminfo
   ```
5. Log in again on **tty2** and verify plain text login, shell, SSH and stock
   VT shortcuts work normally.

## Recovering from a wedged display or process

Never type blind commands into a blank screen. Switch to **tty1**
(**Ctrl+Alt+F1**) or log in over SSH from another machine:

```sh
ps -u "$USER" -o pid,tty,args | grep excon
kill -TERM <PID>
```

If the process does not exit, send `kill -KILL <PID>`. Closing the process's
descriptors and D-Bus connection causes `systemd-logind` to restore `KD_TEXT`,
the kernel default keyboard mode and `VT_AUTO`, and `PR_SET_PDEATHSIG` sends
`SIGHUP` to the child shell.

## Known limitations

- Single active connected DRM output only (multi-head / cloned outputs are
  refused on DRM; use `backend=text` or disconnect extra monitors).
- EFI-only text boots (`nokmsboot`, no enabled DRM output) automatically use
  the 16-colour VT text backend (`backend=text`), where runtime font zoom and
  24-bit colour are unavailable, while full XKB input, Kitty keyboard protocol
  and local scrollback remain active.
- Remote clipboard (OSC 52), inline images (Sixel / Kitty graphics), and
  splits are intentionally out of scope.
