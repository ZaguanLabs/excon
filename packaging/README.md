# Mageia 10 RPM packaging

[excon.spec](excon.spec) builds two binary RPMs offline using Mageia 10
hardened build macros (`%meson --wrap-mode=nodownload`, `%meson_build`,
`%meson_test`, `%meson_install`):

- **`excon`** (`x86_64`) — `/usr/bin/excon`, `/usr/bin/excon-probe`,
  manual pages (`excon(1)`, `excon(5)`, `excon-probe(1)`), sample
  configuration (`/usr/share/excon/excon.conf.example`), optional
  opt-in `tty2` login hooks (`tty2-login-hook.sh`, `tty2-login-hook.zsh`),
  troubleshooting guide and `libvterm-LICENSE`. Installs **no** systemd units
  or `/etc/profile.d` hooks so default login behaviour is unchanged.
- **`excon-terminfo`** (`noarch`) — `/usr/share/terminfo/e/excon` and
  `/usr/share/excon/excon.ti`. Has no runtime dependencies beyond
  `rpmlib`, so it can be installed alone on headless SSH workstations.

## Build requirements

On Mageia 10 x86_64: `gcc`, `meson >= 1.3.0`, `ninja`, `patch`, `ncurses`,
`python3`, `lib64ncursesw-devel`, `lib64xkbcommon-devel`, `x11-data-xkbdata`,
`lib64utf8proc-devel`, `lib64fontconfig-devel`, `lib64freetype2-devel`,
`lib64drm-devel`, `lib64seat-devel`, `systemd-devel`, `lib64udev-devel`,
`lib64input-devel` and `lib64cap-devel`. `lib64vterm-devel` is optional for
the standalone `stock-vterm-probe` comparison test.

The optional [VM test](../docs/display-test.md) also uses
`qemu-system-x86-core`, `qemu-common`, `seabios-bin`, `seavgabios-bin`,
`edk2-ovmf`, `busybox-static`, `cpio`, Python 3 and the running kernel's
modules. These test-only packages are not runtime dependencies.

## Building RPMs locally (offline, without installing)

```sh
rm -rf build-rpm && mkdir -p build-rpm/{BUILD,RPMS,SOURCES,SPECS,SRPMS}
tar --exclude='./build*' --exclude='./.bitlantern' \
    --exclude='./subprojects/libvterm-*' --exclude='./subprojects/packagecache' \
    --exclude='./subprojects/.wraplock' --exclude='__pycache__' \
    --transform 's,^\.,excon-1.0.1,' \
    -czf build-rpm/SOURCES/excon-1.0.1.tar.gz .
cp subprojects/packagecache/libvterm-0.3.3.tar.gz build-rpm/SOURCES/
cp packaging/excon.spec build-rpm/SPECS/
rpmbuild --define "_topdir $PWD/build-rpm" -ba build-rpm/SPECS/excon.spec
rpmlint build-rpm/SPECS/excon.spec build-rpm/RPMS/*/*.rpm build-rpm/SRPMS/*.rpm
```

## Private libvterm build

- Keep [libvterm.wrap](../subprojects/libvterm.wrap) (SHA-256 pinned),
  `libvterm-hooks.patch`, `libvterm-bounds.patch` and `libvterm-perf.patch`
  together. Retain the MIT
  [libvterm-LICENSE](libvterm-LICENSE) alongside distributed binaries.
- Keep the patched header and static archive private to `libexcon-core.a`.
  The hooks extend `VTermStateFallbacks`, so never combine the private header
  with the system `libvterm` library or install it under `/usr/include`.
- On upstream updates, refresh the tarball hash, drop upstreamed hunks, rebase
  remaining patches from a fresh source extraction (`patch --fuzz=0`), and
  rerun the full sanitizer, Valgrind, libFuzzer and VM suites.
