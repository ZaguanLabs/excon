"""Verify opt-in and refusal on a synthetic PTY, even with misleading session variables."""

import os
import pty
import subprocess
import sys


def check(args, status, message, stdin=subprocess.DEVNULL):
    env = dict(os.environ, XDG_SESSION_ID="fake", XDG_SEAT="seat0",
               XDG_SESSION_TYPE="tty", LIBSEAT_BACKEND="seatd")
    result = subprocess.run([sys.argv[1], *args], env=env, stdin=stdin,
                            capture_output=True, timeout=3, text=True)
    if result.returncode != status or message not in result.stderr or result.stdout:
        raise RuntimeError(result)


for args in ([], ["--run", "0"], ["--run", "-1"], ["--run", "301"],
             ["--run", "10s"], ["--check", "2"], ["--other"]):
    check(args, 2, "Usage")
check(["--check"], 1, "foreground login")
master, slave = pty.openpty()
try:
    for args in (["--run"], ["--run", "1"], ["--run", "300"], ["--check"]):
        check(args, 1, "foreground login", slave)
finally:
    os.close(slave)
    os.close(master)
