# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this directory.

The QEMU guest agent for AIX 7.3 on POWER (dompteur's `aix73`: `qemu-system-ppc64 -machine pseries`,
POWER9, AIX 7300-04-00), on the second virtual terminal, `/dev/vty1`. Ported from the macOS agent in
`../macos`, whose `core/` and portable commands are nearly unchanged; it replaces dompteur's Go agent
(`cmd/aix-guest-agent`, `internal/qga/agent` in virtualization/dompteur), which is the reference for
what AIX does. `README.md` covers status, commands, the 4 KB rule and what has run.

## Commands

On AIX (gcc and make from the AIX Toolbox, `/opt/freeware/bin` on `PATH`):

```sh
make && make test        # ./qemu-guest-agent, --self-test, tests/stdio.sh
make install             # /usr/sbin/qemu-guest-agent and the inittab entry qemuga
ksh ci/build-package.sh OUT && ksh ci/test-package.sh OUT/qemu_guest_agent-VERSION.bff
```

On any host, the portable part with ASan and UBSan (what the workflow's `host` job runs):

```bash
make -C aix/tests        # macOS's clang: add CFLAGS='... -Wno-deprecated-declarations' (sprintf)
```

There is no AIX runner. An AIX 7.3 to try things on: virtualization/aix's `aix73.qcow2` beside this
repository, booted with `-snapshot` so that the image is not changed, and with a second `spapr-vty`
for the agent (`reg=0x30001000`, as dompteur's `internal/machine/pseries.go`). AIX asks on every
terminal which is the console ("Type a N and press Enter"): answer N on the first. It has no
compiler until gcc is installed from the AIX Toolbox.

## Architecture

- `core/`: JSON, base64, the command table, and `qga_handle`, which turns a request line into a
  reply. `guest-request-part` is answered there: the parts are put together and the whole is handled
  as a line of its own.
- `commands/`: one file per family, each with a `qga_*_register()`. `system.c`, `hw.c`, `freeze.c`
  and `user.c` are where AIX lives (libperfstat, mntctl, fscntl, chpasswd); the rest is POSIX.
- `transport/serve.c`: the one loop: the port and the children of `guest-exec` (`qga_poller`) in one
  `select()`. No vsock and no log stream: AIX has the serial port only.
- `install.c`: `--install` / `--uninstall` (`mkitab -i rctcpip`, `chitab`, `rmitab`, `init q`).
  The installp fileset's configuration scripts call them, so both ways leave the same system.

## Non-obvious constraints

- **No line to the agent may be longer than 4 KB**, and the agent must not sit in `write` while
  input waits: AIX's console driver then spins in the kernel for ever and the port is dead until the
  guest restarts. The host sends long requests in parts; `serve.c` reads while it writes. Keep both
  when changing the loop.
- **The freeze must not write.** A write to a frozen JFS2 blocks, and a blocked agent cannot thaw: the
  log is paused (`qga_log_pause`), and commands that touch the disk carry `QGA_BLOCK_FROZEN`. The
  self-test freezes an empty list only, since a real freeze of `/` would hold its own output.
- **AIX's `struct tm` has no `tm_zone` or `tm_gmtoff`**, `st_mode` carries flags of AIX's own above
  the type bits (the stat applet masks them), and there is no `stat(1)`, `TIOCSCTTY` or `/dev/ptmx`
  (`/dev/ptc` and `ptsname()` instead).
- **The device addresses are fixed.** AIX knows a device by its address on the virtual bus: a guest
  started with its terminals or disks elsewhere asks for its console again, or loses its network.

## What has run

The host tests, on macOS (clang) and Debian (gcc). Nothing AIX-only has been compiled or run, and
no fileset has been made: say so rather than implying otherwise, and update `README.md`'s "What has
run" when that changes.
