"""Verify excon CLI guards, config validation, and opt-in tty2 login hooks."""

import os
from pathlib import Path
import pty
import shutil
import stat
import subprocess
import sys
import tempfile


def run_cli(binary, args, env=None, stdin=subprocess.DEVNULL, cwd=None):
    base = dict(os.environ, XDG_SESSION_ID="fake", XDG_SEAT="seat0",
                XDG_SESSION_TYPE="tty", LIBSEAT_BACKEND="seatd")
    if env:
        base.update(env)
    return subprocess.run([binary, *args], env=base, stdin=stdin, cwd=cwd,
                          capture_output=True, timeout=5, text=True)


def test_excon_cli(binary, terminfo_dir):
    r = run_cli(binary, ["--version"])
    if r.returncode != 0 or not r.stdout.startswith("Excon "):
        raise RuntimeError(r)

    r = run_cli(binary, ["--help"])
    if r.returncode != 0 or "Usage: excon" not in r.stdout:
        raise RuntimeError(r)

    r = run_cli(binary, ["--unknown-flag"])
    if r.returncode != 2 or "Usage: excon" not in r.stdout:
        raise RuntimeError(r)

    r = run_cli(binary, ["--run"])
    if r.returncode != 2 or "Usage: excon" not in r.stdout:
        raise RuntimeError(r)

    r = run_cli(binary, ["--run", ""])
    if r.returncode != 2 or "Usage: excon" not in r.stdout:
        raise RuntimeError(r)

    r = run_cli(binary, ["--fallback"])
    if r.returncode != 2 or "Usage: excon" not in r.stdout:
        raise RuntimeError(r)

    with tempfile.TemporaryDirectory(prefix="mc-cli-") as tmp:
        xdg = Path(tmp) / "xdg"
        (xdg / "excon").mkdir(parents=True)

        # Valid --check --defaults over non-VT refuses cleanly and reports diagnostics.
        r = run_cli(binary, ["--check", "--defaults"],
                    env={"TERMINFO": terminfo_dir, "XDG_CONFIG_HOME": str(xdg)})
        if r.returncode != 1 or "Terminfo OK" not in r.stdout or "Active local VT no" not in r.stdout:
            raise RuntimeError(r)

        # Invalid configuration is rejected before seat checks.
        (xdg / "excon/config").write_text("bogus_key=1\n")
        r = run_cli(binary, ["--check"],
                    env={"TERMINFO": terminfo_dir, "XDG_CONFIG_HOME": str(xdg)})
        if r.returncode != 1 or "Invalid configuration on line 1" not in r.stderr:
            raise RuntimeError(r)

        # Valid configuration file is parsed and reported.
        (xdg / "excon/config").write_text(
            "# comment\nbackend=text\nlayout=no\nvariant=nodeadkeys\nfont_size=16\n"
        )
        r = run_cli(binary, ["--check"],
                    env={"TERMINFO": terminfo_dir, "XDG_CONFIG_HOME": str(xdg)})
        if r.returncode != 1 or "Config file OK" not in r.stdout or "Layout no/nodeadkeys OK" not in r.stdout:
            raise RuntimeError(r)

        # Synthetic PTY and nested EXCON=1 are refused.
        master, slave = pty.openpty()
        try:
            r = run_cli(binary, ["--check", "--defaults"],
                        env={"TERMINFO": terminfo_dir, "EXCON": "1"}, stdin=slave)
            if r.returncode != 1 or "foreground VT login required" not in r.stderr:
                raise RuntimeError(r)
        finally:
            os.close(slave)
            os.close(master)

        # --run resolves explicit paths, $PATH commands, and passes trailing args verbatim.
        r = run_cli(binary, ["--check", "--defaults", "--run", "/bin/true"],
                    env={"TERMINFO": terminfo_dir, "XDG_CONFIG_HOME": str(xdg)})
        if r.returncode != 1 or "Command OK (/bin/true)" not in r.stdout:
            raise RuntimeError(r)

        r = run_cli(binary, ["--check", "--defaults", "--run", "sh", "--unknown-flag", "--help"],
                    env={"TERMINFO": terminfo_dir, "XDG_CONFIG_HOME": str(xdg)})
        if r.returncode != 1 or "Command OK (/" not in r.stdout or "Usage: excon" in r.stdout:
            raise RuntimeError(r)

        r = run_cli(binary, ["--check", "--defaults", "--run", "/nonexistent-excon-cmd"],
                    env={"TERMINFO": terminfo_dir, "XDG_CONFIG_HOME": str(xdg)})
        if r.returncode != 1 or "Command unavailable" not in r.stdout:
            raise RuntimeError(r)

        r = run_cli(binary, ["--check", "--defaults", "--run", "/tmp"],
                    env={"TERMINFO": terminfo_dir, "XDG_CONFIG_HOME": str(xdg)})
        if r.returncode != 1 or "Command unavailable" not in r.stdout:
            raise RuntimeError(r)

        # Relative paths resolve cleanly, while empty/relative PATH segments are ignored.
        tool = Path(tmp) / "excon-test-tool"
        make_exec(tool, "exit 0")
        r = run_cli(binary, ["--check", "--defaults", "--run", "./excon-test-tool"],
                    env={"TERMINFO": terminfo_dir, "XDG_CONFIG_HOME": str(xdg)}, cwd=tmp)
        if r.returncode != 1 or f"Command OK ({tool.resolve()})" not in r.stdout:
            raise RuntimeError(r)

        r = run_cli(binary, ["--check", "--defaults", "--run", "excon-test-tool"],
                    env={"TERMINFO": terminfo_dir, "XDG_CONFIG_HOME": str(xdg),
                         "PATH": ".:/usr/bin:/bin:"}, cwd=tmp)
        if r.returncode != 1 or "Command unavailable" not in r.stdout:
            raise RuntimeError(r)

        r = run_cli(binary, ["--check", "--defaults", "--run", "excon-test-tool"],
                    env={"TERMINFO": terminfo_dir, "XDG_CONFIG_HOME": str(xdg),
                         "PATH": f"{tmp}:/usr/bin:/bin"}, cwd=tmp)
        if r.returncode != 1 or f"Command OK ({tool})" not in r.stdout:
            raise RuntimeError(r)

        # Screensaver command and timeout validation in --check.
        (xdg / "excon/config").write_text(
            f"backend=text\nscreensaver={tool} --palette prism\nscreensaver_timeout=5m\n"
        )
        r = run_cli(binary, ["--check"],
                    env={"TERMINFO": terminfo_dir, "XDG_CONFIG_HOME": str(xdg)})
        if r.returncode != 1 or f"Screensaver OK ({tool}, 300s)" not in r.stdout:
            raise RuntimeError(r)

        (xdg / "excon/config").write_text(
            "backend=text\nscreensaver=/nonexistent-excon-saver\nscreensaver_timeout=30s\n"
        )
        r = run_cli(binary, ["--check"],
                    env={"TERMINFO": terminfo_dir, "XDG_CONFIG_HOME": str(xdg)})
        if r.returncode != 1 or "Screensaver unavailable" not in r.stdout:
            raise RuntimeError(r)

        (xdg / "excon/config").write_text("backend=text\nscreensaver_timeout=30s\n")
        r = run_cli(binary, ["--check"],
                    env={"TERMINFO": terminfo_dir, "XDG_CONFIG_HOME": str(xdg)})
        if r.returncode != 1 or "screensaver_timeout requires screensaver" not in r.stderr:
            raise RuntimeError(r)

        (xdg / "excon/config").write_text(
            f"backend=text\nscreensaver={tool}\nlock_key=Super-l\nscreensaver_lock=false\n"
        )
        r = run_cli(binary, ["--check"],
                    env={"TERMINFO": terminfo_dir, "XDG_CONFIG_HOME": str(xdg)})
        if r.returncode != 1 or f"Lock OK ({tool}, key=super+l, idle=unlock)" not in r.stdout:
            raise RuntimeError(r)

        (xdg / "excon/config").write_text(
            f"backend=text\nscreensaver={tool}\nscreensaver_timeout=5m\nscreensaver_lock_delay=30s\n"
        )
        r = run_cli(binary, ["--check"],
                    env={"TERMINFO": terminfo_dir, "XDG_CONFIG_HOME": str(xdg)})
        if r.returncode != 1 or f"Lock OK ({tool}, key=ctrl+alt+l, idle=lock+30s)" not in r.stdout:
            raise RuntimeError(r)

        (xdg / "excon/config").write_text("backend=text\nlock_key=ctrl+shift+c\n")
        r = run_cli(binary, ["--check"],
                    env={"TERMINFO": terminfo_dir, "XDG_CONFIG_HOME": str(xdg)})
        if r.returncode != 1 or "lock_key conflicts with copy_key" not in r.stderr:
            raise RuntimeError(r)

        # Tab bar config reporting in --check and disabled tabs in --run mode.
        (xdg / "excon/config").write_text("backend=text\ntab_bar=always\n")
        r = run_cli(binary, ["--check"],
                    env={"TERMINFO": terminfo_dir, "XDG_CONFIG_HOME": str(xdg)})
        if r.returncode != 1 or "Tabs OK (max=16, bar=always)" not in r.stdout:
            raise RuntimeError(r)

        (xdg / "excon/config").write_text("backend=text\ntab_bar=never\n")
        r = run_cli(binary, ["--check"],
                    env={"TERMINFO": terminfo_dir, "XDG_CONFIG_HOME": str(xdg)})
        if r.returncode != 1 or "Tabs OK (max=16, bar=never)" not in r.stdout:
            raise RuntimeError(r)

        (xdg / "excon/config").write_text("backend=text\ntab_bar=invalid\n")
        r = run_cli(binary, ["--check"],
                    env={"TERMINFO": terminfo_dir, "XDG_CONFIG_HOME": str(xdg)})
        if r.returncode != 1 or "Invalid configuration on line 2" not in r.stderr:
            raise RuntimeError(r)

        r = run_cli(binary, ["--check", "--defaults", "--run", "/bin/true"],
                    env={"TERMINFO": terminfo_dir, "XDG_CONFIG_HOME": str(xdg)})
        if r.returncode != 1 or "Tabs OK" in r.stdout:
            raise RuntimeError(r)

        # --fallback --run execs directly over SSH/Kitty/non-VT with no extra excon process.
        r = run_cli(binary, ["--check", "--defaults", "--fallback", "--run", "/bin/true"],
                    env={"TERMINFO": terminfo_dir, "XDG_CONFIG_HOME": str(xdg),
                         "TERM": "xterm-kitty", "SSH_CONNECTION": "1 2 3 4"})
        if r.returncode != 0 or "Passthrough yes (direct exec)" not in r.stdout:
            raise RuntimeError(r)

        r = run_cli(binary, ["--fallback", "--run", "sh", "-c",
                             'printf "%s:%s:%s" "$TERM" "$1" "$2"; exit 37',
                             "_", "--flag", "hello"],
                    env={"TERM": "xterm-kitty", "SSH_CONNECTION": "1 2 3 4"})
        if r.returncode != 37 or r.stdout != "xterm-kitty:--flag:hello":
            raise RuntimeError(r)

        r = run_cli(binary, ["--fallback", "--run", "/nonexistent-excon-cmd"],
                    env={"SSH_CLIENT": "1 2 3"})
        if r.returncode != 1 or "command lookup" not in r.stderr:
            raise RuntimeError(r)


def make_exec(path, body):
    path.write_text("#!/bin/sh\n" + body + "\n")
    path.chmod(path.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


def test_hook(shell_cmd, hook_path):
    with tempfile.TemporaryDirectory(prefix="mc-hook-") as tmp:
        bin_dir = Path(tmp) / "bin"
        bin_dir.mkdir()
        log = Path(tmp) / "calls"

        def run_case(tty_out, mc_exit, extra_env, interactive=True, have_mc=True, source_twice=False):
            if log.exists():
                log.unlink()
            make_exec(bin_dir / "tty", f"printf '%s\\n' '{tty_out}'")
            mc_bin = bin_dir / "excon"
            if have_mc:
                make_exec(mc_bin, f"echo called >> '{log}'\nexit {mc_exit}")
            elif mc_bin.exists():
                mc_bin.unlink()
            env = {
                "PATH": f"{bin_dir}:/usr/bin:/bin",
                "HOME": tmp,
            }
            env.update(extra_env)
            script = f". '{hook_path}'"
            if source_twice:
                script += f"; . '{hook_path}'"
            script += "; echo FALLBACK_OK"
            flags = ["-i", "-c"] if interactive else ["-c"]
            res = subprocess.run([shell_cmd, *flags, script], env=env,
                                 capture_output=True, timeout=5, text=True)
            calls = len(log.read_text().splitlines()) if log.exists() else 0
            return res, calls

        # 1. Exact tty2 interactive local login runs excon once.
        res, calls = run_case("/dev/tty2", 0, {})
        if res.returncode != 0 or calls != 1 or "FALLBACK_OK" not in res.stdout:
            raise RuntimeError((shell_cmd, "tty2 ok", res, calls))

        # 2. Startup failure falls back to original shell with no restart loop.
        res, calls = run_case("/dev/tty2", 1, {}, source_twice=True)
        if res.returncode != 0 or calls != 1 or "FALLBACK_OK" not in res.stdout:
            raise RuntimeError((shell_cmd, "tty2 fallback", res, calls))

        # 3. tty1 (rescue console) must NEVER invoke excon.
        res, calls = run_case("/dev/tty1", 0, {})
        if res.returncode != 0 or calls != 0:
            raise RuntimeError((shell_cmd, "tty1 skip", res, calls))

        # 4. SSH, Kitty, nested EXCON, TMUX, non-interactive, and missing binary skip cleanly.
        for label, kwargs in [
            ("ssh", {"extra_env": {"SSH_TTY": "/dev/pts/0"}}),
            ("ssh_conn", {"extra_env": {"SSH_CONNECTION": "1 2 3 4"}}),
            ("ssh_client", {"extra_env": {"SSH_CLIENT": "1 2 3"}}),
            ("kitty_term", {"extra_env": {"TERM": "xterm-kitty"}}),
            ("kitty_win", {"extra_env": {"KITTY_WINDOW_ID": "1"}}),
            ("nested", {"extra_env": {"EXCON": "1"}}),
            ("tmux", {"extra_env": {"TMUX": "/tmp/tmux,1,0"}}),
            ("non_interactive", {"extra_env": {}, "interactive": False}),
            ("missing_bin", {"extra_env": {}, "have_mc": False}),
        ]:
            res, calls = run_case("/dev/tty2", 0, **kwargs)
            if res.returncode != 0 or calls != 0 or "FALLBACK_OK" not in res.stdout:
                raise RuntimeError((shell_cmd, label, res, calls))


def main():
    binary = str(Path(sys.argv[1]).resolve())
    terminfo_dir = sys.argv[2]
    data_dir = Path(sys.argv[3])
    test_excon_cli(binary, terminfo_dir)
    test_hook("bash", data_dir / "tty2-login-hook.sh")
    zsh = shutil.which("zsh")
    if zsh:
        test_hook(zsh, data_dir / "tty2-login-hook.zsh")


if __name__ == "__main__":
    main()
