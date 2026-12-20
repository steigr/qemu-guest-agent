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

The workflow's `package` job runs on qga-guests-mac (label `aix`, the repository variable
`AIX_RUNNER`), a host runner on a Mac with an `aix73` beside it. A guest to try things on is
dompteur's own `aix73`, installed from AIX's DVD on a Mac (`dompteur run --release aix73 --install
--aix-dvd DVD1.iso --aix-accept-licenses --network user --k8s-identity=false ...`, with the patched
QEMU of virtualization/aix and `-L` for SLOF), about 25 minutes to install and 2 more to the agent.
`dompteur exec` and `dompteur cp` then reach it through its agent (`DOMPTEUR_EXEC_ADDR`). It has
headers and make but no compiler: gcc13, gcc13-cpp, libgcc13, libstdcplusplus13, gmp, mpfr, libmpc,
zlib and libzstd from the AIX Toolbox (`rpm -ivh --nodeps`, `/opt/freeware/bin/gcc-13`; link
`libgcc_s.a` into `/opt/freeware/lib` and `lib64`, which the libgcc package's scripts would have
done with a sed it lacks), and `bos.adt.insttools` from the DVD's `installp/ppc/bos.adt.other` for
mkinstallp. Installing the fileset takes `/dev/vty1` from the agent that answers there: a call
dompteur had in flight then waits out its timeout (some three minutes) before the next one goes
through.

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
- **AIX's headers define names the macOS code used for its own**: `STREAM_MAX` (`<sys/limits.h>`)
  and `NS_PER_SEC` (`<sys/time.h>`); JFS2 is `MNT_J2`, `FSCNTL_*` are in `<j2/j2_cntl.h>`, `SBITS` in
  `<sys/proc.h>`. AIX's `grep` has no `\|` (use `egrep`), and ksh88 wants `${1:?"..."}` quoted.
- **AIX's `struct tm` has no `tm_zone` or `tm_gmtoff`**, `st_mode` carries flags of AIX's own above
  the type bits (the stat applet masks them), and there is no `stat(1)`, `TIOCSCTTY` or `/dev/ptmx`
  (`/dev/ptc` and `ptsname()` instead).
- **The device addresses are fixed.** AIX knows a device by its address on the virtual bus: a guest
  started with its terminals or disks elsewhere asks for its console again, or loses its network.

## What has run

On AIX 7.3 TL4 in dompteur's `aix73`: the build, `make test`, a real freeze of `/home`, the fileset
made, installed, removed and installed again, and dompteur's exec, sessions, cp and shutdown against
it (`README.md`'s "What has run" has the detail), and 0.2.0's build, self-test and package by the
workflow's package job. Not run: a freeze of `/` and the password and time commands. Say so rather
than implying otherwise.
