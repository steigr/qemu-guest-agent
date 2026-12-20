# qemu-guest-agent for HP-UX

A native QEMU Guest Agent (QGA protocol) for HP-UX 11i v3 (B.11.31) on PA-RISC, as dompteur runs it
(`hpux1131`, an emulated A400). It speaks on the Diva card's second serial port, `/dev/tty0p1`. It
is a port of [the IRIX agent](../irix), whose `core/` it keeps, with the sessions and the table of
listening ports of [the Mac OS X agent](../macos). It is to replace dompteur's stopgap, the Perl
agent on TCP port 7700 (issue #12).

## Status

Runs on HP-UX 11i v3 (B.11.31, September 2010 Base OE) on an emulated A400 with 4 vCPUs, under
QEMU 11.1.3 with virtualization/hpux's patches: built with gcc 4.2.3, 177 self-test checks and the
stdio test pass, the depot installs, verifies, starts, removes and installs again, and the agent
comes up by itself at boot (2026-12-18). A copy of dompteur's own client (`internal/qga`) drove it
over `/dev/tty0p1`: ping, `guest-exec`, file writes and reads, a terminal session (its size, a
resize, typed input, ^C, the exit code), a pipe session with a signal, and `guest-shutdown`. Long
requests are the exception: see "The channel". It has not run under dompteur itself (`hpux1131`),
nor with HP C.

0.2.0 adds checksums to `guest-request-part` (see "Part checksums"). Its workflow built it in the
HP-UX guest on 2026-12-20 (run 75 of `hpux-qemu_guest_agent.yml`, on the `hpux` runner): the
self-test's 189 checks, the new cases among them, and the stdio test passed, and the depot was
installed and checked there and published. On a host, `tests/agent/test_hpux.c` (macOS and Ubuntu)
runs a 20 KB file write over a channel that loses bytes. Not yet run: a host sending checked parts
over `/dev/tty0p1` itself, so the checksums have caught no real loss yet.

Commands:

- protocol: `guest-ping`, `guest-sync`, `guest-sync-id`, `guest-sync-delimited`, `guest-info`,
  `guest-request-part`
- file: `guest-file-open/close/read/write/seek/flush`
- exec: `guest-exec`, `guest-exec-status`; sessions: `guest-exec` with `stream`, `stdin` or `tty`,
  then `guest-exec-read`, `guest-exec-input`, `guest-exec-resize`, `guest-exec-signal`
- system: `guest-get-host-name`/`-hostname`, `guest-get-time`, `guest-set-time`,
  `guest-get-timezone`, `guest-get-load`, `guest-get-osinfo`, `guest-get-vcpus`,
  `guest-get-fsinfo`, `guest-get-users`, `guest-network-get-interfaces`,
  `guest-network-get-listeners`, `guest-shutdown`
- hardware: `guest-get-memory-blocks`, `guest-get-memory-block-info` (nominal 128 MiB
  blocks, never offline-able), `guest-get-cpustats`, `guest-get-disks`, `guest-get-diskstats`
- freeze: `guest-fsfreeze-freeze`, `-freeze-list`, `-thaw`, `-status` (a sync: see below)
- ssh: `guest-ssh-get/add/remove-authorized-keys`
- user: `guest-set-user-password`

Not registered: `guest-suspend-*`, `guest-fstrim`, `guest-set-vcpus`, `guest-set-memory-blocks`.

### Behaviours worth knowing

- **Long requests come in parts** (`guest-request-part`, as the AIX agent takes them;
  `internal/qga/parts.go` in virtualization/dompteur). A host that sees the command in `guest-info`
  sends a long request as base64 pieces, each a line of its own and each answered; the reply to the
  last is the request's. dompteur sends HP-UX no line over 768 bytes, in pieces of 512, and each piece
  with its checksum ("Part checksums"). The pieces add up to 16 MiB at most.
- **The port loses what it is sent faster than HP-UX reads it.** See "The channel" below: this is
  HP-UX's, not the agent's, and parts make it rarer, not impossible.
- **Freeze is a sync.** VxFS freezes through an ioctl that needs OnlineJFS, which the Base OE does not
  have, and HFS does not freeze. So `guest-fsfreeze-freeze` runs `/etc/qemu/fsfreeze-hook freeze` if
  it is executable, syncs, counts the local read-write VxFS and HFS filesystems, and from then until
  `-thaw` refuses file, exec, set-time, ssh-key, password and shutdown commands and does not write
  its log. Nothing stops the guest's other processes from writing.
- **A command's end is always reported.** One whose exit status the kernel threw away is an error
  from `guest-exec-status` (or `guest-exec-read`), not running for ever. The agent puts `SIGCHLD`
  back at its default when it starts, and a command's signals at their defaults.
- **`guest-exec` with a missing binary:** the request succeeds and the child exits 127 with
  `exec PATH: reason` on stderr. `--strict-exec` gives upstream qemu-ga semantics (the request
  fails). Captured output is capped at 1 MiB per stream.
- **Sessions** (`dompteur exec -i` and `-t`): a session's output is held back, not cut off, when the
  host does not read it, and the command waits in `write(2)`. With `tty` it runs on a pseudo-terminal
  of its own (a BSD pair, `/dev/ptym/ptyXY` and `/dev/pty/ttyXY`: see `commands/exec.c` for why not
  `/dev/ptmx`), as the leader of a session with
  it for its controlling terminal. A session not read for 120 s is hung up, and killed 30 s later.
- **Built-in `/usr/bin/stat`:** HP-UX has none. When `guest-exec` is asked for it, the agent
  re-executes itself as `--applet stat`, which understands the BSD (`-f "%z %p %m"`) and GNU
  (`-c "%s %f %Y"`) spellings.
- **`guest-network-get-listeners`** reads `netstat -an -f inet` and `-f inet6`: HP-UX has no sysctl
  for the socket tables. It runs inside the serve loop, like every command, and holds requests up
  for as long as netstat takes.
- **MAC addresses** come from `lanscan`, once, and IPv6 addresses from `netstat -in -f inet6`.
- **`guest-set-user-password`** writes the hash into `/etc/shadow` if the user is there, otherwise
  `/etc/passwd`, through `/etc/ptmp`. `crypt()` is DES: only the first 8 characters count. A
  trusted system (`/tcb/files/auth`) is refused.
- **`guest-shutdown`** runs `shutdown -h -y 0` (`-r` for a reboot) from `/`. The A400 does not power
  off: the console says `OK to turn off power`, and the host ends the machine.
- **`guest-get-cpustats`** reports `type: linux`: HP-UX's user-process and kernel-process system
  time together as `system`, its wait as `iowait`, interrupt as `irq`.

## The channel

`/dev/tty0p1` is the second port of the A400's Diva card, a 16550 in QEMU. dompteur wires it to a
socket on the host; QEMU's own `-serial` options do the same. The agent opens it raw, 8N1,
`CLOCAL`, no flow control, at 115200 (HP-UX's highest for it), with `VMIN` 1, and waits for it in
`select()`.

- **HP-UX puts the port back at 300 baud on its last close**, and the speed matters although QEMU's
  UART does not send at it: the receive FIFO's timeout, after which the bytes short of its trigger
  level are handed to the guest, is four characters' time at that speed (133 ms at 300 baud).
- **HP-UX loses input it has not read in time.** QEMU's UART loses nothing (it takes from the socket
  only what its FIFO has room for) and does not look at RTS, so flow control from the guest would not
  help. Measured on virtualization/hpux's VM (4 vCPUs, an idle guest, a Perl reader in raw mode at
  115200 waiting in `read`, 2026-12-18):

  | Line | Arrived whole |
  |---|---|
  | 512 bytes | 100 of 100 |
  | 1024 bytes | 9 of 10 (one lost 4 bytes) |
  | 2812 bytes (a dompteur part) | 98 of 100 (two lost about 1 KiB) |
  | 4000 bytes | 9 of 10 |

  In the default canonical mode, before any of this, 907 bytes of a 4000-byte line arrived.
  Real-time priority for the agent (`rtprio 64`) changed nothing: the bytes are gone before any
  process could read them.

  Through the agent, with dompteur's client: with its parts of 2048 bytes, a 20 KB file write failed
  in 2 of 3 tries and a 200 KB one in 3 of 3 (`invalid base64 in 'data'`); with the client changed to
  parts of 512 bytes, 20 KB passed 9 of 9 and 200 KB 7 of 9, at about 15 KB/s each way. So
  **long requests need dompteur's side to change**: smaller parts, and a part sent again when it is
  refused. The agent keeps what it has of a request when one part is refused, as dompteur's Go agent
  does, so a host can send just that part again. A part that loses bytes is almost always refused, as
  bad JSON or bad base64; but a lost run of bytes can leave valid base64 behind, and up to 0.1.0 such
  a request arrived changed without an error (`tests/agent/test_hpux.c`: 16 characters lost from a
  part of a 20 KB file write, and the agent wrote 19991 bytes and said so). Since 0.2.0 each part
  carries its checksum: see "Part checksums". What the agent sends the host arrives whole: every file
  read back matched.
- **A host sends `0xFF` and a `guest-sync-delimited`**, and discards everything up to the reply's
  `0xFF`. After an open, input up to the first newline or `0xFF` is discarded: it may be a stale tail.
- Writes never block for long: what the host does not drain for 3 s is dropped.
- A serial port has no notion of a host being there, so nothing is ever "disconnected"; the port is
  reopened every 2 s only after a read error.

### Part checksums

Since 0.2.0 a part may carry `"crc32"`, the CRC-32 (IEEE 802.3: zlib's, Go's `crc32.ChecksumIEEE`)
of the bytes its `data` decodes to, as an integer from 0 to 4294967295:

```
{"execute":"guest-request-part","arguments":{"crc32":2019098313,"data":"Z3Vlc3Qtc3luYyIsImFyZ3VtZW50cyI6","first":false,"last":false}}
```

- **`guest-info` says the agent checks it**: its reply has `"request-part-checksums":["crc32"]`
  beside `version` and `supported_commands`. The agent ignores arguments it does not know, so 0.1.0
  takes a part with a `crc32` and checks nothing; a host sends one only to an agent that lists it.
- **A part that does not match is refused**, before anything of it is taken, with an error whose
  `desc` starts `part checksum`: `part checksum mismatch: 'data' has crc32 X, the part says Y`; `part
  checksum invalid: ...` for a `crc32` that is not such an integer; and `part checksum missing: ...`
  for a part without one when an earlier part of the same request had one, since a run of bytes lost
  from a part can take its checksum with it. A first part without one starts a request that is not
  checked.
- **What came before stays**, as for a part with bad base64: the host sends the refused part again
  (dompteur: `brokenOnTheWay` in `internal/qga/parts.go`). A refused last part is sent again from the
  request's start.
- The checksum makes a part's line up to 19 bytes longer: `"crc32":4294967295,`.

The checksum covers what a part carries, not whether a whole part was lost: a line lost entirely is
one the agent never answers, and the host's read of its reply times out.

## Build and test

Inside HP-UX, with gcc in `/usr/local`:

```sh
make             # /var/tmp/qemu-guest-agent.obj/qemu-guest-agent
make test        # the self-test and the stdin/stdout framing test
```

### The compiler

gcc 4.2.3, from the [HP-UX Porting and Archive Centre](http://hpux.connect.org.uk/hppd/hpux/Gnu/gcc-4.2.3/),
the only gcc it has for PA-RISC. Its depot needs four run-time depots; theirs are the newest
versions the Centre still has for PA-RISC on 11.31 (later ones are Itanium only). Install them in
this order with `swinstall -s <file> \*`:

| Depot (`hppa_32-11.31`, gunzipped) | sha256 of the `.depot.gz` |
|---|---|
| `zlib-1.2.11` | `a235b868d2c01b3b09fe2aacbc465d4557fba6753e1cdd1b1fd8b136fe7bf432` |
| `libiconv-1.16` | `56bb5d14e45a18755cf7a5bb12e03dfacf863fc0cb1ff36173ff5416363f77c6` |
| `libunistring-0.9.10` | `38091e823ec80c124c153bb022198c5bdba81d0f9e3afe3ec737a085eb43481f` |
| `gettext-0.21` | `aca6c39cad76dfb5c17735621dddf9e3b7051cb6a6b04fe4b92e09acefdcfaad` |
| `gcc-4.2.3` | `f80345d73fbc6989aab5b8515f9d3cb4aa75afd4e9bce97f8f3136f3fad11177` |

Why not HP's own: HP C (`C-ANSI-C` B.11.31.05) and aC++ are on the Application Software DVD
(BA927-10007), but in the protected bundle B9007AA, which `swinstall` refuses without the DVD's
codeword; no unprotected bundle there has a compiler. The bundled `/usr/ccs/bin/cc` that every HP-UX
has is K&R only: it rejects prototypes and `const`, and cannot build this. With a codeword, HP C
would be `make CC=/opt/ansic/bin/cc CFLAGS="-Ae +DA2.0 -O -D_FILE_OFFSET_BITS=64"`, which has never
run. The agent itself needs nothing of gcc's at run time: it links HP-UX's libc alone. [CLAUDE.md](CLAUDE.md) says how the agent is tried against a guest.

## Installing

`make depot` (or `ci/build-package.sh <dir>`) makes `qemu-guest-agent-<version>.depot`, an SD-UX
depot in tape format with one product, `qemu-guest-agent`, of one fileset, `agent`:

```sh
swinstall -s /path/qemu-guest-agent-0.2.0.depot qemu-guest-agent   # installs and starts it
swremove qemu-guest-agent                                           # stops and removes it
```

| File | What |
|---|---|
| `/opt/qemu-guest-agent/bin/qemu-guest-agent` | the agent |
| `/sbin/init.d/qemu-guest-agent` | its rc script: `start`, `stop`, `start_msg`, `stop_msg` |
| `/sbin/rc3.d/S990qemu-guest-agent`, `/sbin/rc2.d/K010qemu-guest-agent` | started at run level 3, stopped on the way down |
| `/etc/rc.config.d/qemu-guest-agent` | `QEMU_GUEST_AGENT=1` starts it; `QEMU_GUEST_AGENT_ARGS` for more options. The depot carries it in `/usr/newconfig`, and its configure script copies it into place only where there is none |

The configure script (re)starts the agent; the preremove script stops it. The log is
`/var/adm/qemu-guest-agent.log`. Nothing restarts an agent that dies.

From a source tree, as root: `make install` (or `qemu-guest-agent --install`), then
`/sbin/init.d/qemu-guest-agent start`; `qemu-guest-agent --uninstall` removes it.

The Perl agent dompteur's disc installs now is `/sbin/init.d/dompteur-agent`, on TCP. The two do not
share a channel, so they can both run; dompteur's disc is to install this depot in its place.

[`hpux-qemu_guest_agent.yml`](../.forgejo/workflows/hpux-qemu_guest_agent.yml) builds, packages and
tests the depot in an HP-UX guest and publishes it as the generic package `hpux_qemu_guest_agent`,
on a push to `main` that touches `hpux/` and when dispatched. It runs on the `hpux` runner, a host
runner on a Mac with virtualization/hpux's VM (the workflow's header). 0.2.0 was published so on
2026-12-20.

## Source rules

C89 plus `long long`, for gcc 4.2 (and HP C's extended ANSI mode, `-Ae`). No external libraries.
`select()` only. Out of memory exits.
