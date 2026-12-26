"""Build a diskless Mageia x86-64 test guest from a small file allowlist."""

import lzma
from pathlib import Path
import re
import shutil
import subprocess as sp


def build(work, client, busybox, cycles, efi=False, interactive=False, ssh=False):
    root = work / "root"
    root.mkdir()

    def dest(name):
        p = root / str(name).lstrip("/")
        p.parent.mkdir(parents=True, exist_ok=True)
        return p

    def write(name, text):
        dest(name).write_text(text + "\n")

    def copy(source, name=None):
        name = name or str(source)
        if name.startswith(("/lib", "/bin/", "/sbin/")):
            name = "/usr" + name
        shutil.copy(source, dest(name))

    def elf(source, name=None):
        copy(source, name)
        deps = sp.check_output(["ldd", source], text=True)
        if "not found" in deps:
            raise RuntimeError(deps)
        for lib in re.findall(r"(/[^ ]+) \(0x", deps):
            if not dest(lib).exists():
                copy(lib)

    for name in "etc proc sys dev run tmp var/log var/lib var/tmp home/guest".split():
        dest(name).mkdir()
    for name in ("lib", "lib64", "bin", "sbin"):
        dest("usr/" + name).mkdir()
        dest(name).symlink_to("usr/" + name)
    dest("var/run").symlink_to("../run")

    copy(busybox, "/bin/busybox")
    for cmd in sp.check_output([busybox, "--list"], text=True).split():
        if cmd not in {"udevadm", "dbus-daemon", "excon-display", "bash", "vim", "less"}:
            dest("usr/bin/" + cmd).symlink_to("busybox")
    for cmd in ("systemd", "systemd-executor", "systemd-logind", "systemd-udevd",
                "systemd-user-runtime-dir"):
        elf("/usr/lib/systemd/" + cmd)
    for cmd in ("udevadm", "dbus-daemon"):
        elf("/usr/bin/" + cmd)
    for pam in ("pam_permit", "pam_systemd"):
        elf(f"/usr/lib64/security/{pam}.so")
    if interactive:
        elf(client, "/bin/excon")
        for binary in ("bash", "less", "vim", "infocmp"):
            elf("/usr/bin/" + binary)
        here = Path(__file__).parent
        sp.run(["cc", "-Wall", "-Wextra", "-Werror", str(here / "reader.c"),
                "-o", str(work / "reader")], check=True)
        elf(work / "reader", "/bin/reader")
        copy(here / "profile", "/home/guest/.bashrc")
        shutil.copytree("/usr/share/X11/xkb", dest("usr/share/X11/xkb"))
        for name in ("locale.alias", "compose.dir", "en_US.UTF-8/Compose"):
            copy("/usr/share/X11/locale/" + name)
        copy("/usr/share/fonts/gnu-free/FreeMono.ttf")
        write("etc/fonts/fonts.conf", """<fontconfig>
<dir>/usr/share/fonts</dir>
<cachedir>/tmp/fonts</cachedir>
</fontconfig>""")
        sp.run(["tic", "-x", "-o", str(dest("usr/share/terminfo")),
                str(here.parents[1] / "data/excon.ti")], check=True)
    else:
        elf(client, "/bin/excon-display")
    elf("/usr/lib/polkit-1/polkitd")
    for rule in ("60-input-id", "71-seat"):
        copy(f"/usr/lib/udev/rules.d/{rule}.rules")
    for p in Path("/usr/share/libinput").glob("*.quirks"):
        copy(p)
    copy("/usr/share/dbus-1/system.conf")
    for name in ("login1", "systemd1", "PolicyKit1"):
        copy(f"/usr/share/dbus-1/system.d/org.freedesktop.{name}.conf")
    copy("/usr/share/polkit-1/actions/org.freedesktop.login1.policy")
    for name in ("usr/share/polkit-1/rules.d", "etc/polkit-1/rules.d"):
        dest(name).mkdir()

    write("etc/os-release", "NAME=Excon-VM\nID=vm")
    write("etc/passwd", """root:x:0:0:root:/root:/bin/sh
polkitd:x:82:82:polkit:/:/bin/false
messagebus:x:81:81:bus:/:/bin/false
guest:x:1000:1000:guest:/home/guest:/bin/sh
nobody:x:65534:65534:nobody:/:/bin/false""")
    if interactive:
        accounts = dest("etc/passwd")
        accounts.write_text(accounts.read_text().replace("/home/guest:/bin/sh",
                                                          "/home/guest:/bin/bash"))
    write("etc/group", """root:x:0:
polkitd:x:82:
messagebus:x:81:
guest:x:1000:
tty:x:5:
video:x:39:
input:x:101:
nobody:x:65534:""")
    if ssh:
        for path in ("/usr/bin/ssh", "/usr/bin/ssh-keygen", "/usr/sbin/sshd",
                     "/usr/libexec/openssh/sshd-session", "/usr/libexec/openssh/sshd-auth"):
            elf(path)
        for directory in ("usr/share/empty.sshd", "var/empty", "var/empty/sshd"):
            dest(directory).mkdir(exist_ok=True)
        for name, line in [("passwd", "sshd:x:83:83:sshd:/:/bin/false"), ("group", "sshd:x:83:")]:
            with dest("etc/" + name).open("a") as db:
                db.write(line + "\n")
        write("etc/ssh/sshd_config", """ListenAddress 127.0.0.1
HostKey /run/host
AuthorizedKeysFile /run/guest.pub
PermitRootLogin no
AllowUsers guest
PasswordAuthentication no
KbdInteractiveAuthentication no
UsePAM no
DisableForwarding yes
PermitTTY yes
ForceCommand /bin/reader
""")
        copy(Path(__file__).with_name("loopback.sh"), "/loopback.sh")
    write("etc/nsswitch.conf", "passwd: files\ngroup: files\nshadow: files")
    write("etc/pam.d/excon", """account required pam_permit.so
session required pam_systemd.so class=user-light type=tty""")
    write("etc/systemd/logind.conf", "[Login]\nNAutoVTs=0\nReserveVT=0")

    def unit(name, body):
        write("usr/lib/systemd/system/" + name,
              f"[Unit]\nDescription={name}\nDefaultDependencies=no\n" + body)

    unit("dbus.socket", "[Socket]\nListenStream=/run/dbus/system_bus_socket")
    unit("dbus.service", """Requires=dbus.socket
After=dbus.socket
[Service]
ExecStart=/bin/dbus-daemon --nopidfile --nofork --address=systemd: --system""")
    for kind, listen in (("control", "ListenSequentialPacket=/run/udev/control"),
                         ("kernel", "ListenNetlink=kobject-uevent 1")):
        unit(f"systemd-udevd-{kind}.socket", f"""[Socket]
Service=systemd-udevd.service
PassCredentials=yes
{listen}""")
    sockets = "systemd-udevd-control.socket systemd-udevd-kernel.socket"
    unit("systemd-udevd.service", f"""Requires={sockets}
After={sockets}
[Service]
Type=notify
FileDescriptorStoreMax=16
ExecStart=/usr/lib/systemd/systemd-udevd""")
    unit("coldplug.service", """Requires=systemd-udevd.service dbus.service
After=systemd-udevd.service dbus.service
[Service]
Type=oneshot
ExecStart=/bin/udevadm trigger --action=add --subsystem-match=graphics --subsystem-match=drm --subsystem-match=input --settle
RemainAfterExit=yes""")
    unit("systemd-logind.service", """Requires=coldplug.service
After=coldplug.service
[Service]
Type=dbus
BusName=org.freedesktop.login1
FileDescriptorStoreMax=768
ExecStart=/usr/lib/systemd/systemd-logind""")
    unit("user-runtime-dir@.service", """[Service]
Type=oneshot
RemainAfterExit=yes
ExecStart=/usr/lib/systemd/systemd-user-runtime-dir start %i""")
    unit("polkit.service", """Requires=systemd-logind.service
After=systemd-logind.service
[Service]
Type=dbus
BusName=org.freedesktop.PolicyKit1
User=polkitd
ExecStart=/usr/lib/polkit-1/polkitd""")
    unit("getty@.service", """Requires=polkit.service
After=polkit.service
[Service]
User=guest
PAMName=excon
TTYPath=/dev/tty%i
StandardInput=tty
StandardOutput=tty
StandardError=tty
ExecStart=/bin/sh /login.sh %i""")
    unit("test.service", f"""Wants=getty@1.service getty@2.service
After=getty@1.service getty@2.service
[Service]
StandardInput=null
StandardOutput=tty
StandardError=tty
TTYPath=/dev/ttyS0
ExecStart=/bin/sh /controller.sh {cycles}""")
    for script in ("controller.sh", "login.sh"):
        source = "interactive-" + script if interactive else script
        copy(Path(__file__).with_name(source), "/" + script)
    init = """#!/bin/sh
set -e
mount -t proc proc /proc
mount -t sysfs sys /sys
mount -t devtmpfs dev /dev
mount -t tmpfs -o mode=0755 tmpfs /run
mkdir /run/dbus /run/result
chmod 0755 /
chmod 1777 /tmp
chown guest:guest /run/result /home/guest
"""
    for module in ["atkbd", "evdev"] + ([] if efi else ["bochs"]):
        deps = sp.check_output(["modprobe", "--show-depends", module], text=True)
        for line in deps.splitlines():
            if not line.startswith("insmod "):
                raise RuntimeError(line)
            src = Path(line.split()[1])
            if not src.name.endswith(".ko.xz"):
                raise RuntimeError(f"Expected a compressed Mageia module at {src}")
            if not dest(src.stem).exists():
                dest(src.stem).write_bytes(lzma.decompress(src.read_bytes()))
                init += "insmod /" + src.stem + "\n"
    write("init", init + "exec /usr/lib/systemd/systemd")
    dest("init").chmod(0o755)
    names = b"".join(str(p.relative_to(root)).encode() + b"\0" for p in root.rglob("*"))
    with (work / "initrd").open("wb") as stream:
        sp.run(["cpio", "--null", "-o", "-H", "newc", "--owner=0:0", "--quiet"],
               cwd=root, input=names, stdout=stream, check=True)
