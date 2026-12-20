# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

The QEMU guest agent for HP-UX 11i v3 (B.11.31) on PA-RISC, as dompteur runs it (`hpux1131`, an emulated A400), on the Diva card's second serial port, `/dev/tty0p1`. Ported from the IRIX agent in `../irix`, whose `core/` is nearly unchanged, with the sessions (`guest-exec-read/-input/-resize/-signal`) and `guest-network-get-listeners` of the macOS agent in `../macos`. `README.md` covers status, behaviour, the channel and packaging.

## Commands

This builds only inside HP-UX: there is no cross compiler, and `commands/` uses HP-UX-only interfaces. The compiler is gcc 4.2.3 in `/usr/local` (the HP-UX Porting and Archive Centre's depot, and its four run-time depots: `README.md` lists them with their checksums). Inside the guest, from a copy of `hpux/`:

```sh
make             # /var/tmp/qemu-guest-agent.obj/qemu-guest-agent
make test        # --self-test (189 checks), then tests/stdio.sh
make install     # the binary, /sbin/init.d script, rc links, rc.config.d file
make depot       # ci/build-package.sh: the SD-UX depot; ci/test-package.sh installs and checks it
```

Five `request ... failed` lines in `--self-test` are expected: they are negative tests.

HP-UX has no share, so the source goes in through ssh. HP-UX's `tar` reads neither pax headers nor macOS's AppleDouble files, so from a Mac:

```bash
COPYFILE_DISABLE=1 tar -cf - --format ustar hpux | ssh -p 2222 root@127.0.0.1 'mkdir -p /var/tmp/src && cd /var/tmp/src && tar xf -'
```

The guest that has been used is virtualization/hpux's VM (`../../hpux`: `./run`, ssh on 127.0.0.1:2222 with `vm/ssh/id_rsa`, which needs `-o PubkeyAcceptedAlgorithms=+ssh-rsa -o HostKeyAlgorithms=+ssh-rsa`), booted from a throwaway qcow2 overlay over `vm/hpux.qcow2` and with a second `-serial` for the agent: `-chardev socket,id=agent,path=agent.sock,server=on,wait=off -serial chardev:agent` after the console's `-serial`. That second `-serial` is `/dev/tty0p1` in the guest. A host then talks to `agent.sock`. Do not write to `vm/hpux.qcow2` itself: it is the user's installed system.

End to end, the agent was driven by a copy of dompteur's own client (`internal/qga` of virtualization/dompteur, copied into a scratch module with its import path changed): ping, exec, file writes and reads of up to 200 KB, terminal and pipe sessions, signals.

## Architecture

- `core/`: JSON, base64, the command table, and `qga_handle`, which turns a request line into a reply. Portable. `dispatch.c` also answers `guest-request-part`, putting a long request back together and handling it as one line, and checks each part's `crc32` (README's "Part checksums"). `tests/agent/test_hpux.c`, at the top of the repository, is its host test: `make -C tests hpux`, on any host.
- `commands/`: one file per command family, each with a `qga_*_register()`. `system.c`, `hw.c`, `freeze.c`, `user.c` and `netstat.c` are where HP-UX lives; `exec.c` is the macOS agent's with HP-UX's terminals; the others are plain POSIX.
- `transport/serve.c`: the one loop. It frames requests by line and `0xFF`, and `select()`s on the port and on the children of `guest-exec` (`qga_poller`), so requests never wait on a child's pipes.
- `transport/tty.c`: opens the port raw at 115200 with `VMIN` 1.
- `install.c`: `--daemon`, `--install`, and the rc script and rc.config.d file as strings, which `ci/build-package.sh` also packages (`--print-rc-script`, `--print-rc-config`).

A command runs to completion inside the loop, so one that blocks stops the agent answering. Anything slow has to go through a poller, as `guest-exec` does. `guest-network-get-listeners` runs netstat inside the loop; keep that in mind before adding more of the kind.

Differences from the blueprint that are on purpose: serial only (no vsock, no TCP: the user's decision for HP-UX), no log stream by default (dompteur wires one port), and an SD-UX depot.

## Non-obvious constraints

- **HP-UX loses serial input it has not read in time**, below any process: real-time priority for the agent changed nothing. QEMU's UART loses nothing and ignores RTS. In lines of 512 bytes nothing was lost; dompteur's parts of 2048 raw bytes (lines of about 2.8 KB) lose about 1 KiB now and then (2 of 100), and a 200 KB file write, about 100 parts, then nearly always fails with `invalid base64 in 'data'`. With the host's part size at 512 (`partSize`, `maxPartLine` in dompteur's `internal/qga/parts.go`) far fewer failed (200 KB writes: 7 of 9 passed), but not none: the host also has to send a refused part again. This is dompteur's to change; the agent cannot. What the agent can do, it does since 0.2.0: a part's `crc32` catches a loss that leaves valid base64, which bad-base64 refusals never could. Keep a refused part from changing what the agent has of the request: dompteur sends just that part again.
- **The port is at 300 baud after every last close**, which makes QEMU's receive FIFO timeout 133 ms. The agent keeps it open and sets 115200. `stty ... < /dev/tty0p1` from a shell is undone when the shell closes it.
- **Do not use `/dev/ptmx`.** On this system any ioctl on a slave the agent opened from it (`tcgetattr`, even `I_FIND`) waited for ever, with and without `ptem`/`ldterm` pushed, while the BSD pairs (`/dev/ptym/ptyXY`, `/dev/pty/ttyXY`) work at once. sshd's own ptys are `/dev/pts/N` and work; why ours did not is not known.
- **A fresh pty is raw, with intr DEL, erase `#` and kill `@`.** `exec.c`'s `sane_terminal` sets what a login terminal has; without it a session has no echo and ^C does nothing.
- **gcc 4.2 and HP-UX's headers:** `net/if.h` pulls in `machine/sys/getppdp.h`, whose `extern union mpinfou spu_info[]` gcc rejects; `system.c` defines a dummy `union mpinfou` for gcc only. `-D_FILE_OFFSET_BITS=64` makes `open` a macro (`__open64`), so no struct member may be called `open`.
- **HP-UX's tools are old.** `grep` has no `-A`/`-B` (no context), `/usr/bin/sh` is a POSIX shell, `gunzip` is `/usr/contrib/bin/gunzip`, and `pkill -f PATTERN` over ssh kills the ssh shell itself when its command line contains PATTERN.
- **Freeze is a sync.** VxFS freezes only with OnlineJFS; the agent refuses writing commands until thaw instead. A new command that writes needs `QGA_BLOCK_FROZEN`.
- **The A400 does not power off.** `guest-shutdown` ends at `OK to turn off power` on the console, and the host ends QEMU.

## What has run

On virtualization/hpux's VM only (HP-UX B.11.31, September 2010 Base OE, A400 with 4 vCPUs and 2 GiB, QEMU 11.1.3 with that repository's patches), built with gcc 4.2.3: the self-test, the stdio test, the depot's build, install, verify, remove and reinstall, the agent started by its rc script and at boot, and dompteur's client over `/dev/tty0p1`. 0.2.0 (part checksums) was built, self-tested (189 checks), packaged, installed and published by the CI workflow on the `hpux` runner (2026-12-20), and `tests/agent/test_hpux.c` runs it on a host; no client has yet sent checked parts over the real `/dev/tty0p1`. Never run: HP C, dompteur's `hpux1131` itself (dompteur was not run here; its client was), `dompteur exec -i`/`-t` through dompteur, and a freeze of anything but a sync. Say so rather than implying otherwise.
