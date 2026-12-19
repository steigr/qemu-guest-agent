# qemu-guest-agent for IRIX

A native QEMU Guest Agent (QGA protocol) for IRIX 6.5, speaking over
[virtio_serial](https://git.stei.gr/virtualization/virtio-drivers/src/branch/main/irix/virtio_serial)
(formerly vioser), the virtio-serial driver, under the [IRIS](https://git.stei.gr/irix/iris) emulator.
It is a port of [the Mac OS X agent](../macos).

## Status

Runs on Indigo2 IMPACT (IP28) under IRIS, on GIO slots `exp0` (interrupts) and
`exp1` (polled): 195 self-test checks and the 77 checks of the end-to-end suite pass (0.2.0,
2026-12-18, on both slots), and the installed agent comes up by itself after a cold boot and after a
reboot. On a Tezro
(IP53, IRIX 6.5.30) it serves `guest-exec`, the file commands and `guest-shutdown`
(dompteur, 2026-12-16). The binary is n32 `-mips3`, which every 6.5 machine can
execute.

Since 0.2.0 it has the Mac OS X agent's commands as of its 0.4.2, over virtio-serial: sessions
(`dompteur exec -i/-t`) and `guest-network-get-listeners`. What of that agent is not here, and why, is
under "Not ported from the Mac OS X agent".

Commands:

- protocol: `guest-ping`, `guest-sync`, `guest-sync-id`, `guest-sync-delimited`, `guest-info`
- file: `guest-file-open/close/read/write/seek/flush`
- exec: `guest-exec`, `guest-exec-status`; sessions (since 0.2.0, see "Sessions"): `guest-exec` with
  `stream`, `stdin` or `tty`, and `guest-exec-read`, `-input`, `-resize`, `-signal`
- system: `guest-get-host-name`/`-hostname`, `guest-get-time`, `guest-set-time`,
  `guest-get-timezone`, `guest-get-load`, `guest-get-osinfo`, `guest-get-vcpus`,
  `guest-get-fsinfo`, `guest-get-users`, `guest-network-get-interfaces`,
  `guest-network-get-listeners` (since 0.2.0, see below), `guest-shutdown`
- hardware: `guest-get-memory-blocks`, `guest-get-memory-block-info` (nominal 128 MiB
  blocks, never offline-able), `guest-get-cpustats`, `guest-get-disks`, `guest-get-diskstats`
- freeze: `guest-fsfreeze-freeze`, `-freeze-list`, `-thaw`, `-status` (see below)
- ssh: `guest-ssh-get/add/remove-authorized-keys`
- user: `guest-set-user-password`

Not registered: `guest-suspend-*`, `guest-fstrim`, `guest-set-vcpus`, `guest-set-memory-blocks`.

### Behaviours worth knowing

- **Freeze is only partly a freeze.** `xfs_freeze` refuses the root filesystem, so
  `/` is only synced. Any other local read-write XFS is really frozen, though no
  test system has had one, so that path has never run. Until `-thaw` the agent
  refuses file, exec, set-time, ssh-key, password and shutdown commands, and does
  not write its log. There is no timeout thaw. `/etc/qemu/fsfreeze-hook freeze|thaw`
  runs if it is executable.
- **A command starts with every signal at its default** and none blocked, whatever the agent's own
  are (since 0.2.0, the Mac OS X agent's 0.4.1): a shell's `&` starts a process with `SIGINT` ignored,
  and bash keeps a signal ignored on entry for what it runs.
- **A command's end is always reported.** One whose exit status the kernel threw away, which it does
  for a process that ignores `SIGCHLD`, is an error from `guest-exec-status`, and not running for
  ever. The agent puts the signal back at its default when it starts.
- **`guest-exec` with a missing binary:** the request succeeds and the child exits 127
  with `exec PATH: reason` on stderr. `--strict-exec` gives upstream qemu-ga semantics
  (the request fails). Captured output is capped at 1 MiB per stream.
- **Built-in `/usr/bin/stat`:** IRIX has none (its `/sbin/stat` is another tool). When
  `guest-exec` is asked for it, the agent re-executes itself as `--applet stat`, which
  understands the BSD (`-f "%z %p %m"`) and GNU (`-c "%s %f %Y"`) spellings.
- **`guest-set-user-password`** writes the hash straight into `/etc/shadow` if the user is
  there, otherwise `/etc/passwd`, through `/etc/ptmp`. `crypt()` is DES: only the first 8
  characters of a password count.
- **`guest-network-get-listeners`** answers `{"listeners":[{"protocol","family","address","port"}],
  "interfaces":[...]}`, as the Mac OS X agent does: TCP sockets in `LISTEN` and UDP sockets with no
  peer, `address` being `*` or the address a socket is bound to, and `interfaces` being
  `guest-network-get-interfaces`' answer. IRIX keeps the socket tables in the kernel, and the layout
  differs between the 32- and 64-bit kernels, so the agent runs `/usr/etc/netstat -an -f inet` and
  reads its table. That takes 0.5 to 1.2 s of an emulated IP28, so the reply comes later, from the
  serve loop, once netstat has exited (`commands/listeners.c`). Requests sent meanwhile are held, and
  answered after it, in order. A netstat that takes more than 30 s is killed and the request fails.
  IPv4 only: IRIX 6.5 has no IPv6.
- **The logs never hold the agent up** (since 0.2.0, the Mac OS X agent's 0.4.2). They are opened
  non-blocking and written with one `write(2)` a line; what a log does not take at once is dropped,
  counted, and the count logged before the next line it takes. A regular file on a frozen filesystem
  still blocks, so the log is not written during a freeze.
- **`guest-get-cpustats`** reports `type: linux`, with IRIX's kernel time as `system`,
  wait as `iowait` and interrupt as `irq`.
- **MAC addresses** come from a snoop socket, which takes root.

## Sessions

What `docker exec -it` and `kubectl exec -it` are, over a channel that knows only request and
reply: a command that runs while the host talks to it (since 0.2.0). The Mac OS X agent's extension
of the protocol (its 0.4.0), with the same commands and answers; upstream qemu-ga has nothing like
it, and the host tells by `guest-info`. `commands/exec.c` is that agent's, changed only where IRIX
differs; the pseudo-terminal is `commands/pty.c`.

- `guest-exec` takes three more booleans. `stream`: the output is read as it comes, by
  `guest-exec-read`, and held back rather than truncated: a stream's unread output past 256 KiB is not
  read from its pipe, so a command that writes faster than the host reads waits in `write(2)`.
  `stdin`: stdin stays open for `guest-exec-input` until it says `eof`. `tty`: the command runs on a
  pseudo-terminal of its own (`_getpty(3C)`, a `/dev/ttyq*`), as the leader of a new session with it
  as its controlling terminal; stdout and stderr are the terminal, and `rows` and `cols` its size.
  Either of the last two implies `stream`. Without `tty` the command leads a process group of its
  own; with it and no `env`, the environment gets `HOME`, `USER`, `LOGNAME`, `SHELL` and `PATH` where
  the rc script left them out, `TERM=vt100` unless set, and it starts in the account's home.
- The terminal's modes are what a host's terminal sends: a new IRIX pty has System V's, with `intr`
  on DEL, no `susp`, and `istrip`, which clears the eighth bit of what is typed. The agent sets `intr`
  `^C`, `quit` `^\`, `erase` DEL, `kill` `^U`, `eof` `^D`, `susp` `^Z`, `cs8`, and no `istrip` or tab
  expansion.
- `guest-exec-read {pid, max-bytes}` answers what the command wrote since the last read (`out-data`,
  `err-data`, together at most `max-bytes`, 48 KiB by default), `stdin-pending`, and `exited`, which is
  true only once the command has exited and everything it wrote has been read: then with its
  `exitcode` or `signal`, and the pid is forgotten. A pipe kept open by something the command left
  running does not hold that back. A command whose exit status was lost is an error, once its output
  has been read.
- `guest-exec-input {pid, input-data, eof}` queues bytes for stdin (at most 256 KiB unwritten) and
  answers `stdin-pending`, and `closed` when the command has closed its stdin. On a terminal `eof`
  is its EOF character, `^D`. It is refused during a freeze, as `guest-exec` is.
- `guest-exec-resize {pid, rows, cols}` sets the terminal's size; the kernel tells the command with
  `SIGWINCH`. `guest-exec-signal {pid, signal}` signals the command's process group.
- A session that is not read for 120 s is sent `SIGHUP`, and `SIGKILL` 30 s later; one that has
  exited and is not read for 150 s is forgotten. A host that went away leaves nothing behind.

The self-test runs a session of each kind: a terminal's size, an echo and a resize, a pipe's stdin to
its end with stdout and stderr apart, signals, and ^C with the agent's `SIGINT` ignored. The
end-to-end suite runs them over the port, with UTF-8 typed on the terminal and 2 MiB held back.

## Not ported from the Mac OS X agent

Everything that agent has had since this one was ported (2026-11-01) is here, but for these:

- **vsock** (`--vsock`, `transport/vsock.c`, the vendored libvsock), and with it 0.3.4's faster vsock
  transfers and the idle back-off of the vsock poll: IRIX has no vsock driver. Serial is the only
  transport here, and the port's wait is the one it was.
- **The netstat applet** (`--applet netstat`, and `guest-exec` of `netstat -an -f inet|inet6`, alone
  or in a `/bin/sh -c` script, rewritten to it): it stands in for a netstat that is too expensive to
  poll, from a sysctl that is cheap. IRIX has no such sysctl, and its own netstat is what the agent
  would run, so there is nothing cheaper to substitute. `guest-network-get-listeners` is the way to
  ask.
- **launchd, StartupItems, `--upgrade`'s plist and the Intel build** (0.3.2, 0.3.3, the Intel CI):
  Mac OS X's own. IRIX has its rc script and inst package.
- **The `--tty off` and `--path` options**: they exist for vsock-only setups and the Intel releases'
  launcher.

## The host's side

In `iris.toml`, with vioser installed in the guest:

```toml
[virtio_serial]
enabled = true
slot    = "exp0"                        # on an Indigo2: exp1 has no interrupt, and is polled

[[virtio_serial.port]]
name   = "org.qemu.guest_agent.0"       # or org.iris.agent.0
socket = "/run/iris/agent.sock"

[[virtio_serial.port]]
name   = "org.iris.log.0"               # optional: the log stream
socket = "/run/iris/log.sock"
```

A host connects to `agent.sock`, sends `0xFF` and a `guest-sync-delimited`, and discards
everything up to the reply's `0xFF`. The socket takes one client at a time.

With no `--tty` the agent looks for `/hw/virtio-ports/org.qemu.guest_agent.0`, then
`org.iris.agent.0`, every 2 s. `--tty PATH` serves another port or a serial line.

## Channel behaviour

- A vioser port reads as end of file while no host is connected. The agent keeps it open and
  tries it every 200 ms; a host that comes back is served at once, with no partial line left
  over from the last connection.
- A host may send requests and hang up without waiting: they are all served, and the replies
  dropped. This needs IRIS's `feature/virtio-serial-combined`; before it, the end of what the
  host sent was lost.
- If the port goes away (a read error) it reopens it every 2 s, and never exits for this.
- After an open, input up to the first newline or `0xFF` is discarded: it may be a stale tail.
  A host that was already connected and does not resync loses its first request.
- `0xFF` on input drops any partial line; `guest-sync-delimited` answers with a leading `0xFF`.
- Writes never block for long: what the host does not drain for 3 s is dropped.
- The driver allows one open of a port, so a second agent logs `cannot open` once and retries.
- A driver with an open port does not unload, so stop the agent before `smake unload`. The rc
  links do this at shutdown.

## Log stream

`--log-stream auto` (the default) follows `/var/adm/SYSLOG` and writes new lines to the
`org.iris.log.0` port if there is one. A host that connects first gets the last 64 KB. After
that, what would block is dropped. `--log-stream off`; `--log-source FILE` for another file.

## Throughput

`tests/iris/bench.py`, IP28 under IRIS built with `lightning,idle-pause`, on a shared and busy
Mac (load 5 to 7 during the `exp0` run, 11 to 22 during `exp1`, so `exp1`'s figures are the
noisier). Medians of 3 runs of 4 MiB, in KiB/s of payload. Agent 0.1.0, 2026-11-01, on the IRIS
device as it was before the hang-up fix in "Channel behaviour".

| | `exp0` (interrupts) | `exp1` (polled) |
|---|---|---|
| File copy in, 4 / 16 / 48 KiB chunks | 342 / 496 / 530 | 231 / 388 / 395 |
| File copy out, 4 / 16 / 48 KiB chunks | 489 / 699 / 800 | 297 / 520 / 412 |
| `guest-exec` captured output, 1 MiB, start to finish | 745 | 402 |
| Bare port, guest to host, no agent | 20025 | 3237 |
| Bare port, host to guest, no agent, through `cat \| wc -c` | 3268 | 3101 |
| `guest-ping` round trip, median | 6.0 ms | 10.0 ms |

- **The agent is the limit, not the port.** During a 16 MiB copy on `exp0` the agent used 29 of 31 s
  (in) and 19 of 21 s (out) of CPU: JSON and base64, a byte at a time, on an emulated CPU.
- **The disk does not show.** `/dev/null` and `/dev/zero` give the same figures as a file, within
  noise. Copies go to the buffer cache, with no fsync.
- **Command output does not stream.** `guest-exec-status` returns output only once the command has
  exited, so one that prints at once and then sleeps 5 s shows nothing for 5 s. More than 1 MiB per
  stream is cut off, with `out-truncated` set.
- Bigger chunks are faster: use the largest that fits. `guest-file-read` takes up to 64 KiB, and a
  request line up to 256 KiB.

## Build and test

Inside IRIX, with MIPSpro, from the repository (`/share` in a guest booted by
`tests/iris/boot-ip28.sh`):

```sh
smake            # /tmp/qemu-guest-agent.obj/qemu-guest-agent
smake test       # the self-test and the stdin/stdout framing test
```

[CLAUDE.md](CLAUDE.md) has the end-to-end suite.

## Installing

[`irix-qemu_guest_agent.yml`](../.forgejo/workflows/irix-qemu_guest_agent.yml) builds, self-tests
and packages the agent in an emulated IRIX machine on a push to `main` that touches `irix/`, installs
the package, checks it, removes it and leaves it installed again. It publishes it to the `virtualization` organisation as
the generic package
[`irix_qemu_guest_agent`](https://git.stei.gr/virtualization/-/packages/generic/irix_qemu_guest_agent/latest),
under its version and `latest`, and to [irix.verfüg.bar](https://irix.xn--verfg-nva.bar). The inst
product inside is still `qemu_guest_agent`. Up to 0.1.0 it was published from `irix/qemu-guest-agent`,
as the `irix` organisation's `qemu_guest_agent`. `virtio_serial` is not in the package, and is
installed from [its own package](https://git.stei.gr/virtualization/virtio-drivers).

```sh
inst -a -f qemu_guest_agent-0.2.0.tardist -I qemu_guest_agent   # installs and starts it
inst -a -R qemu_guest_agent                                     # stops and removes it
```

inst compares versions, so a build reaches a machine that has the package only if `QGA_VERSION` in
`core/dispatch.h` went up. A rebuild of the same version replaces the published file. An upgrade
keeps `chkconfig qemu-guest-agent off`, and then does not restart the agent.

From a source tree:

```sh
smake install                               # or: qemu-guest-agent --install, as root
/etc/init.d/qemu-guest-agent start
chkconfig qemu-guest-agent off              # keep it from starting at boot
qemu-guest-agent --uninstall
```

The binary goes in `/usr/local/libexec`, and the rc links are `S99` and `K01`, either side of
vioser's `S98` and `K02`. The log is `/var/adm/qemu-guest-agent.log`. Nothing restarts an agent
that dies.

## Source rules

C89 plus `long long`, for MIPSpro 7.4. No external libraries. `select()` only.
Out of memory exits.
