#!/usr/bin/env python3
"""Boot two disposable Mageia logins, validate scanout and exercise VT recovery."""

import argparse
from collections import deque
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess as sp
import tempfile
import time

from image import build


def command(stream, name, **args):
    stream.write(json.dumps({"execute": name, "arguments": args}).encode() + b"\n")
    while True:
        reply = json.loads(stream.readline())
        if "error" in reply:
            raise RuntimeError(reply["error"])
        if "return" in reply:
            return


def keys(stream, *names):
    command(stream, "send-key", keys=[{"type": "qcode", "data": k} for k in names],
            **{"hold-time": 60})
    time.sleep(0.15)


def screenshot(work, stream, pattern, efi=False):
    command(stream, "screendump", filename="frame.ppm")
    with (work / "frame.ppm").open("rb") as ppm:
        if ppm.readline().strip() != b"P6":
            raise ValueError("Expected binary PPM")
        width, height = map(int, ppm.readline().split())
        if ppm.readline().strip() != b"255":
            raise ValueError("Expected 8-bit channels")
        data = ppm.read()
    if len(data) != width * height * 3:
        raise ValueError("Incomplete screenshot")
    if pattern:
        def rgb(x, y):
            i = (int(y * height) * width + int(x * width)) * 3
            return data[i:i+3].hex()
        if efi:
            if len({rgb(0.5, y / 10) for y in range(1,10)}) < 5:
                raise ValueError("Missing EFI colour bars")
            return data[width*height//2:]
        if rgb(0.5, 0.91) != "00e4a4" or rgb(0.67, 0.2) != "ff0000":
            raise ValueError("Second scanout buffer missing")
        print(f"Verified {width}x{height} test pattern", flush=True)
    else:
        # The stock screen has visible monochrome text above black space.
        if not any(data[:width*height]) or any(data[2*width*height:]):
            raise ValueError("Expected visible text on the stock VT")
    return data


def exercise(work, vm, cycles, efi):
    history = deque(maxlen=25)
    passed = False
    with socket.socket(socket.AF_UNIX) as sock:
        sock.settimeout(4)
        for raw in vm.stdout:
            line = raw.decode(errors="replace").strip()
            history.append(ascii(line))
            if "M2 " not in line or "TPM2 " in line:
                continue
            marker = line[line.index("M2 "):]
            print(marker, flush=True)
            if marker == "M2 KEYS":
                sock.connect(str(work / "qmp"))
                f = sock.makefile("rwb", buffering=0)
                f.readline()
                command(f, "qmp_capabilities")
                first = screenshot(work, f, True, efi)
                keys(f, "ctrl", "alt", "f2")
                time.sleep(0.2)
                screenshot(work, f, False)
                for key in ("o", "k", "ret"):
                    keys(f, key)
                keys(f, "alt", "f1")
            elif marker == "M2 ESCAPE":
                if screenshot(work, f, True, efi) != first:
                    raise ValueError("Resume changed the pattern")
                keys(f, "esc")
            elif marker == "M2 KILLED":
                if not efi:
                    screenshot(work, f, False)
                for key in ("o", "k", "ret"):
                    keys(f, key)
                f.close()
            elif marker.startswith(f"M2 PASS {cycles} round trips,"):
                passed = True
    if vm.wait() or not passed:
        raise RuntimeError("VM test failed\n" + "\n".join(history))


def interactive(work, vm):
    history = deque(maxlen=30)
    passed = False
    with socket.socket(socket.AF_UNIX) as sock:
        sock.settimeout(4)
        for raw in vm.stdout:
            line = raw.decode(errors="replace").strip()
            history.append(ascii(line))
            if "M3 " not in line:
                continue
            step = line.split("M3 ", 1)[1]
            print("M3 " + step, flush=True)
            if step.startswith("START "):
                sock.connect(str(work / "qmp"))
                f = sock.makefile("rwb", buffering=0)
                f.readline()
                command(f, "qmp_capabilities")
                keys(f, "p")
                keys(f, "ret")
            elif step == "NAV":
                keys(f, "shift", "pgup")
                keys(f, "slash")
                for k in "marker010":
                    keys(f, k)
                keys(f, "ret")
                time.sleep(0.35)
                keys(f, "esc")
                for modifier, arrow in [("shift", "left"), ("shift", "right"),
                                        ("alt", "up"), ("alt", "down")]:
                    keys(f, modifier, arrow)
            elif step == "ENTER":
                keys(f, "shift", "ret")
                keys(f, "ret")
            elif step == "VT":
                keys(f, "ctrl", "alt", "f2")
                time.sleep(0.25)
                for k in ("o", "k", "ret"):
                    keys(f, k)
                keys(f, "alt", "f1")
            elif step == "LESS":
                keys(f, "l")
                keys(f, "ret")
                time.sleep(0.25)
                keys(f, "q")
            elif step == "VIM":
                keys(f, "v")
                keys(f, "ret")
                time.sleep(0.4)
                keys(f, "esc")
                keys(f, "shift", "z")
                keys(f, "shift", "z")
            elif step == "JOB":
                keys(f, "j")
                keys(f, "ret")
                keys(f, "ctrl", "z")
                keys(f, "f")
                keys(f, "g")
                keys(f, "ret")
                keys(f, "ctrl", "c")
            elif step == "TAB_PREP":
                keys(f, "a")
                keys(f, "ret")
            elif step == "TAB_OPEN":
                keys(f, "ctrl", "shift", "t")
            elif step == "TAB_RUN":
                keys(f, "b")
                keys(f, "ret")
            elif step == "TAB_SWITCH":
                keys(f, "ctrl", "shift", "left")
                keys(f, "c")
                keys(f, "ret")
            elif step == "TAB_CLOSE":
                keys(f, "ctrl", "shift", "right")
                keys(f, "ctrl", "d")
            elif step == "EXIT":
                keys(f, "ctrl", "d")
                f.close()
            elif step == "PASS":
                passed = True
    if vm.wait() or not passed:
        raise RuntimeError("Interactive VM test failed\n" + "\n".join(history))


def main():
    os.umask(0o022)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--client", type=Path, default=None)
    parser.add_argument("--ssh", action="store_true", help="loopback SSH fixture in guest")
    parser.add_argument("--interactive", action="store_true")
    parser.add_argument("--efi", action="store_true")
    parser.add_argument("--cycles", type=int, default=5)
    parser.add_argument("--qemu", default=shutil.which("qemu-system-x86_64"))
    parser.add_argument("--busybox", default=shutil.which("busybox.static"))
    parser.add_argument("--vgabios", type=Path,
                        default=Path("/usr/share/seavgabios/vgabios-stdvga.bin"))
    args = parser.parse_args()
    if args.ssh:
        args.interactive = True
    if not args.client:
        args.client = Path("build/excon" if args.interactive else "build/excon-display")
    if os.geteuid() == 0 or not 1 <= args.cycles <= 1000:
        parser.error("Use a normal login and 1 to 1000 cycles")
    if not args.qemu or not args.busybox:
        parser.error("Need qemu-system-x86_64 and busybox.static")
    with tempfile.TemporaryDirectory(prefix="excon-") as name:
        work = Path(name)
        build(work, args.client.resolve(), args.busybox, args.cycles, args.efi, args.interactive, args.ssh)
        for src in (Path("/usr/share/seabios/bios-256k.bin"),
                    Path("/usr/share/qemu/linuxboot_dma.bin"), args.vgabios):
            (work / src.name).symlink_to(src.resolve(strict=True))
        kernel = "/boot/vmlinuz-" + os.uname().release
        append = ("console=tty0 console=ttyS0,115200 panic=1 systemd.unit=test.service "
                  "systemd.log_target=console systemd.default_timeout_start_sec=5s "
                  "systemd.log_color=no excon_test loglevel=4 audit=0")
        cmd = ["timeout", "330", str(Path(args.qemu).resolve()), "-L", str(work),
               "-accel", "kvm", "-smp", "2", "-m", "512", "-nodefaults",
               "-no-user-config", "-no-reboot", "-nic", "none", "-display", "none",
               "-device", "VGA", "-serial", "stdio", "-qmp", "unix:qmp,server=on,wait=off",
               "-kernel", kernel, "-initrd", "initrd", "-append", append]
        if args.efi:
            cmd[-1] += " nokmsboot"
            cmd.extend(["-bios", "/usr/share/edk2/ovmf/OVMF.stateless.fd"])
        with sp.Popen(cmd, cwd=work, stdin=sp.DEVNULL, stdout=sp.PIPE, stderr=sp.STDOUT) as vm:
            try:
                if args.interactive:
                    interactive(work, vm)
                else:
                    exercise(work, vm, args.cycles, args.efi)
            finally:
                if vm.poll() is None:
                    vm.terminate()


if __name__ == "__main__":
    main()
