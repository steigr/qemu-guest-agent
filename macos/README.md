# qemu-guest-agent for Mac OS X

Native QEMU Guest Agent (QGA protocol) for Mac OS X 10.0 - 10.5 on PPC, speaking over the
`/dev/cu.virtio-N` node exposed by
[virtio_console](https://git.stei.gr/virtualization/virtio-drivers/src/branch/main/macos/virtio_console),
and for the Intel releases 10.4 - 10.15 over the pci-serial port the host gives them (see "Intel").

## Status

Implemented (all commands of plan 5.1-5.3 that are feasible), 115 self-test checks:

- protocol: `guest-ping`, `guest-sync`, `guest-sync-id`, `guest-sync-delimited`, `guest-info`
- file: `guest-file-open/close/read/write/seek/flush`
- exec: `guest-exec`, `guest-exec-status`; sessions (since 0.4.0, see "Sessions"): `guest-exec` with
  `stream`, `stdin` or `tty`, and `guest-exec-read`, `-input`, `-resize`, `-signal`
- system: `guest-get-host-name`/`-hostname`, `guest-get-time`, `guest-set-time`, `guest-get-timezone`,
  `guest-get-load`, `guest-get-osinfo`, `guest-get-vcpus`, `guest-get-fsinfo`, `guest-get-users`,
  `guest-network-get-interfaces` (IPv4 + MAC via ioctl, IPv6 by parsing `ifconfig -a`),
  `guest-network-get-listeners` (PowerPC, see below), `guest-shutdown`
- hardware: `guest-get-memory-blocks`, `guest-get-memory-block-info` (nominal 128 MiB blocks, never
  offline-able), `guest-get-cpustats` (Mach, `type: linux` with user/nice/system/idle),
  `guest-get-disks` (`/dev/diskN[sM]`), `guest-get-diskstats` (IOKit `IOBlockStorageDriver`; sectors
  and ios, ticks in ms; other Linux fields omitted)
- freeze: `guest-fsfreeze-freeze`, `-freeze-list`, `-thaw`, `-status`
- ssh: `guest-ssh-get/add/remove-authorized-keys`
- user: `guest-set-user-password` (see below)

Deliberately not registered (plan 5.3): `guest-suspend-*`, `guest-fstrim`, `guest-set-vcpus`,
`guest-set-memory-blocks`.

Verified on 10.0.4 (GCC 2.95.2), 10.1.5 (GCC 2.95.2) and 10.2.8
(GCC 3.1): self-test (115 checks, no source change needed between releases), the installed StartupItem as live
agent, the host's `macos exec` / `macos cp` (100 KB binary round trip), every read-only command by hand, and a
throwaway NetInfo user for ssh keys (dedupe, remove, reset, owner/mode), passwords (stored hash verified with
`crypt()`) and freeze. The `dscl` (10.3+) and launchd (10.4+) paths are untested. None of 10.0, 10.1 or 10.2 has
`/usr/bin/stat` or `dscl`; 10.0 also has no `/dev/random`, which matters for Dropbear, not for this agent.

### Behaviours worth knowing

- **Freeze is not a freeze.** HFS+ has no kernel freeze. `guest-fsfreeze-freeze` runs
  `/etc/qemu/fsfreeze-hook freeze` if executable, `sync()`s, and `fcntl(F_FULLFSYNC)`s every local
  read-write mount (EINVAL is ignored where unsupported); `-status` then reports `frozen`, and the agent
  refuses file, exec, set-time, ssh-key, password and shutdown commands until `-thaw` (which runs the hook
  with `thaw`). Nothing else on the guest is quiesced, and there is no timeout thaw.
- **`guest-exec` with a missing binary:** by default the request succeeds and the child exits 127 with
  `exec PATH: reason` on stderr, as the Perl agent did (the host's `Stat` relies on it). `--strict-exec`
  gives upstream qemu-ga semantics (the request fails). Captured output is capped at 1 MiB per stream.
- **Built-in `/usr/bin/stat`:** 10.0/10.1 ship none. When `guest-exec` is asked for `/usr/bin/stat` and it is
  not executable, the agent re-executes itself as `--applet stat`, which understands the BSD
  (`-f "%z %p %m"`) and GNU (`-c "%s %f %Y"`) spellings the host uses.
- **`netstat` is too expensive to poll on PowerPC.** One `netstat -an -f inet` makes about 11,200 `lseek` and
  11,100 `read` calls and takes 2 to 3 s of system time under TCG (10.3.9, 2026-11-05). So a PowerPC build
  answers two ways without it, from the `net.inet.tcp.pcblist` and `net.inet.udp.pcblist` sysctls (`commands/netstat.c`):
  - `guest-network-get-listeners` returns `{"listeners":[{"protocol","family","address","port"}],"interfaces":[...]}`,
    `interfaces` being `guest-network-get-interfaces`' answer. `family` is `ipv4`, `ipv6` or `dual`; `address` is
    `*`, or the address the socket is bound to, so that a host can tell one NIC from another. The orchestrator
    uses it when the agent has it.
  - `guest-exec` of exactly `netstat -an -f inet` or `-f inet6`, alone or inside a `/bin/sh -c` script, runs
    `--applet netstat` instead: the same table, without the `icm6` row, for an orchestrator or script that
    still asks for netstat. Any other netstat is left alone.

  A kernel whose records are not this build's layout gets the real netstat, or from the command an error.
  The Intel binary is one build for 10.4 to 10.15 and has neither.
- **`guest-set-user-password`:** `dscl . -passwd` where `/usr/bin/dscl` exists (plain text only);
  otherwise NetInfo: `niutil -createprop . /users/NAME passwd HASH` with a `crypt()` hash (DES: only the
  first 8 characters count). The password is passed to the tool as an argument, so it is briefly visible in `ps`.

## Sessions

What `docker exec -it` and `kubectl exec -it` are, over a channel that knows only request and
reply: a command that runs while the host talks to it. This agent's own extension of the protocol
(0.4.0); upstream qemu-ga has nothing like it, and the host tells by `guest-info`.

- `guest-exec` takes three more booleans. `stream`: the output is read as it comes, by
  `guest-exec-read`, and held back rather than truncated: a stream's unread output past 256 KiB is not
  read from its pipe, so a command that writes faster than the host reads waits in `write(2)`.
  `stdin`: stdin stays open for `guest-exec-input` until it says `eof`. `tty`: the command runs on a
  pseudo-terminal of its own (`/dev/ptmx` from 10.4, the BSD `/dev/ptyXY` pairs before), as the leader
  of a new session with it as its controlling terminal; stdout and stderr are the terminal, and `rows`
  and `cols` its size. Either of the last two implies `stream`. Without `tty` the command leads a
  process group of its own; with it and no `env`, the environment gets `HOME`, `USER`, `LOGNAME`,
  `SHELL` and `PATH` where launchd left them out, `TERM=vt100` unless set, and it starts in the
  account's home.
- `guest-exec-read {pid, max-bytes}` answers what the command wrote since the last read (`out-data`,
  `err-data`, together at most `max-bytes`, 48 KiB by default), `stdin-pending`, and `exited`, which is
  true only once the command has exited and everything it wrote has been read: then with its
  `exitcode` or `signal`, and the pid is forgotten. A pipe kept open by something the command left
  running does not hold that back.
- `guest-exec-input {pid, input-data, eof}` queues bytes for stdin (at most 256 KiB unwritten) and
  answers `stdin-pending`, and `closed` when the command has closed its stdin. On a terminal `eof`
  is its EOF character, `^D`.
- `guest-exec-resize {pid, rows, cols}` sets the terminal's size; the kernel tells the command with
  `SIGWINCH`. `guest-exec-signal {pid, signal}` signals the command's process group.
- A command, session or not, starts with every signal at its default and none blocked, whatever the
  agent's own are (since 0.4.1): 10.0-10.3's SystemStarter starts the agent with `SIGINT` ignored, and
  bash keeps a signal ignored on entry for what it runs, so before that ^C stopped nothing on Jaguar
  and Panther.
- A command's exit status is known even where the agent was started with `SIGCHLD` ignored (since
  0.4.2): the agent puts it back at its default first. Before, the kernel reaped the command and
  `guest-exec-status` answered `"exited": false` for ever. A status lost in some other way is an
  error, once a session's output has been read.
- A session that is not read for 120 s is sent `SIGHUP`, and `SIGKILL` 30 s later; one that has
  exited and is not read for 150 s is forgotten. A host that went away leaves nothing behind.

The self-test runs a session of each kind: a terminal's size, an echo and a resize, a pipe's stdin to
its end with stdout and stderr apart, and a signal.

## Intel

The Intel releases before Big Sur have no agent of their own, and since 2026-10-08 run this one in
place of mav2287/mac-guest-agent: one universal binary, i386 and x86_64, which the orchestrator
stages as `/usr/local/bin/qemu-guest-agent` and launchd runs as `qemu-guest-agent --path
/dev/cu.pci-serial2` (`--path` is `--tty`, under the name that agent's launcher used).

- **Built on Snow Leopard** with Xcode 3.2.6 from its retail DVD (`make intel`): i386 with GCC 4.0
  and the 10.4u SDK, x86_64 with GCC 4.2 and the 10.5 SDK, both with 10.4 as the minimum, joined
  with `lipo`. i386 runs on 10.4 to 10.14; 10.15 runs only x86_64.
- **Tiger takes the x86_64 slice** on a 64-bit CPU, and has an x86_64 libSystem but no x86_64 IOKit
  or CoreFoundation. That slice links them weakly, so it loads there; `guest-get-diskstats`, the only
  command that needs IOKit, says so instead of answering. The installer stages Tiger's copy thinned
  to i386 (`ditto --arch i386`), which has both, so this matters only for the agent the installer
  runs from its provisioning media.
- **The UART is polled.** A pci-serial port is read every 20 ms whether or not `select()` says so,
  and reopened after ten minutes without a request: mav2287/mac-guest-agent measured that Tiger's
  serial driver can stop waking `select()` with bytes queued, and loses input queued past ~1.3 KB
  before it is read. The virtio console is not polled.
- `build-intel.sh` does all of it against a running Snow Leopard guest in a Kubernetes pod (the
  script's header names the environment it needs): the Xcode packages from the DVD image
  (verified by SHA-256, installed one by one), the source, the build, both slices' self-tests,
  and the binary back with a `BUILD-INFO`.

Verified: 121 self-test checks on 10.6.8 (both slices, `arch -i386` / `arch -x86_64`) and on
10.4.11 (the x86_64 slice, which is the one Tiger chose). In an extended test run of 2026-10-10
to 2026-10-12, 0.2.3 was the agent of every release from
10.0 to 10.15, each installed from nothing: on the virtio console on PowerPC, on pci-serial on Intel,
through the install, the update restarts and the checks. Two faults remain open: an
Intel guest's agent sometimes half-stalls after a boot, and Leopard's first boot after
10.5.8 hangs every command run through /bin/sh.

## Layout

- `core/` JSON parser/serializer, base64, command registry + dispatcher, buffer/log helpers.
- `transport/` channels: `tty.c` raw termios open and `/dev/cu.virtio-*` discovery, `vsock.c` libvsock
  (PowerPC) or stubs, `serve.c` the one loop serving both with the line framing.
- `commands/` one file per command family (`protocol`, `file`, `exec`, `system`, `hw`, `freeze`, `ssh`, `user`, `stat` applet); each exposes a `qga_*_register()`.
- `selftest.c`, `tests/stdio.sh` host/guest tests.

## Build and test

```sh
make test                          # host or guest: unit tests + stdio framing test
make ARCH_FLAGS="-arch ppc"        # cross-arch flag if needed; on a PPC guest the default is ppc
./qemu-guest-agent --tty auto               # the only /dev/cu.virtio-*; --tty PATH to pin; --tty - for stdio
./qemu-guest-agent --vsock 7700              # vsock as well (default: auto, port 7700 when there is a device)
printf '{"execute":"guest-ping"}\n' | ./qemu-guest-agent --tty -
```

The flags are probed, so GCC 2.95 (10.0/10.1) and 3.1 (10.2) get only the ones they take. An older
release's build on a newer system names that release's headers and libraries:

```sh
make CC=<10.0's cc> TOOLKIT=/opt/toolkit-10.0 SYSROOT=/opt/sysroot-10.0 LDEXTRA=-Wl,-flat_namespace
```

`TOOLKIT` is its Developer Tools unpacked beside the system's own (headers first on the path),
`SYSROOT` its libSystem, IOKit and CoreFoundation ([ci/sysroot.sh](ci/sysroot.sh)), which the agent
links against, so that a symbol the release lacks fails the link and not the launch.

## Channel behaviour (plan section 4.1)

- Never exits when the channel disappears: rediscovers and reopens every 2 s.
- After (re)open, input up to the first newline or `0xFF` is discarded (may be a stale tail).
- `0xFF` on input drops any partial line (host resync); `guest-sync-delimited` answers with a
  leading `0xFF`.
- Writes never block indefinitely; data is dropped if the host does not drain it.
- Several `cu.virtio-*` nodes and no `--tty`: refuses to guess, logs the candidates, retries.

## vsock

Besides the serial channel the agent listens on a vsock port, through VirtioVsock's libvsock
(vendored in [`transport/libvsock`](transport/libvsock) from virtio-drivers' `macos/virtio_vsock`), compiled in from there on every platform (since 0.3.0: on Intel it takes 10.5's
`IOConnectCall*Method` in the x86_64 slice and 10.0's calls in the i386 one; where there is no kext,
every host among them, it says there is no device). On Intel the host dials vsock first and
pci-serial after it, and the kext is put on the installed system by the installer. `--vsock auto`, the default, listens
on port 7700 when the guest has a vsock device (`VirtioVsock.kext` loaded; the device is
`vhost-vsock-pci`, so the host is Linux) and stays quiet when it has none, retrying every 10 s in
case the kext loads later; `--vsock PORT` asks for a port and logs every failure; `--vsock off`;
`--tty off` serves vsock alone. Both channels are served from one loop and share the commands'
state (open files, exec'd children, the freeze); vsock handles are not file descriptors, so while
vsock is up `select()` waits and the handles are polled after it (since 0.3.4): the handle is read until it is empty,
then the wait is 1 ms after any bytes, a response or a connection, doubling with each empty wait up to 500 ms (20 ms
beside a pci-serial port), which is how long the first request of a burst may wait. A transfer is paced by that wait,
and 10.9 and later stretch a daemon's timers several times over, in proportion to their length: with 0.3.3's 20 ms, 2 MiB
in the host's 32 KiB chunks moved at 177 KB/s in and 420 KB/s out on 10.9.5, and at 631 and 957 KB/s with
`kern.timer.coalescing_enabled=0` (live, 2026-11-27). The virtio console is not affected. One connection at a time: a
new one replaces the old, which is what a host that reconnects needs. The host connects to the
guest's CID, port 7700, with `AF_VSOCK`.

Proven on all four PowerPC releases (2026-10-04, QEMU's vhost-vsock, each agent built
with that release's tools, VirtioVsock loaded from `/tmp`, the agent run with `--tty off`
beside the installed one): 10.0.4, 10.1.5, 10.2.8 and 10.3.9 each answered sync, osinfo and exec on port 7700, read 1 MiB of
`/mach_kernel` at 948-1119 KB/s, and on port 7701 gave the log's history on connect and then a line
`logger` wrote 10 s before. Earlier, on 10.2.8, the agent built there with GCC 3.1: from the
host, `guest-sync-delimited`, `guest-ping`, `guest-get-osinfo`, `guest-exec` with captured output,
1 MiB of `/mach_kernel` through `guest-file-read` at 940 KB/s (the Perl agent over its channel: 25
KB/s), a reconnect, and a second connection replacing the first. With no vsock device (10.2.8) the agent serves the virtio console as before.

## Log stream

`--log-stream auto` (the default) follows `/var/log/system.log` -- where syslogd writes what the
system and the kernel log on these releases; the unified log is 10.12's -- and writes every new line
to vsock port 7701 and to the second virtio console (`/dev/cu.virtio-1`: with two, the lowest is the
agent's, so the host gives the agent's console the lower PCI slot). A host that connects over vsock
first gets the last 64 KB, then live lines; the log channels never wait (a console nobody reads on
the host would stall the agent): what would block is dropped. The file is polled once a second and
followed across newsyslog's rotation. `--log-stream off`; `--log-source FILE` for another file.
Proven over vsock on 10.0.4 to 10.3.9 (above); over the second console by a virtio console test.

## Running and installing

```sh
./qemu-guest-agent --install      # as root: /usr/local/libexec + StartupItem (<10.4) or LaunchDaemon (10.4+)
./qemu-guest-agent --upgrade      # same, overwriting; --uninstall removes it
./qemu-guest-agent --daemon       # detach; log /var/log/qemu-guest-agent.log, pid /var/run/qemu-guest-agent.pid
```

The installer warns when the Perl agent's StartupItem (`MacGuestAgent`) is present: two agents on the
one channel would fight, so remove one. The package's postflight removes it, and an install
with the guest add-ons never puts it there. The StartupItem script avoids `RunService` (missing in 10.1's
`rc.common`). Not implemented: a config file.

## Releases

[`macos-qemu_guest_agent.yml`](../.forgejo/workflows/macos-qemu_guest_agent.yml) builds the agent
for PowerPC in the Panther guest of the `macosx-ppc` runner, once per release
([ci/component.sh](ci/component.sh), [ci/build-guest.sh](ci/build-guest.sh)): `gcc2-10.0` and
`gcc2-10.1` with those releases' GCC 2.95.2 and headers, `gcc3-10.2` with Panther's GCC 3.3, each
linked against its release's own libraries from `/opt/sysroot-<release>` (made from the install CD
by [ci/sysroot.sh](ci/sysroot.sh)), and `gcc3-10.3` for 10.3 to 10.5. It runs on a push to `main`
that touches `macos/`, packages each as `QemuGuestAgent.pkg`, checks the packages in the guest, and publishes package and stage to the `virtualization`
organisation as the generic package
[`macos_qemu_guest_agent`](https://git.stei.gr/virtualization/-/packages/generic/macos_qemu_guest_agent/latest)
(`QGA_VERSION.<run number>` and `latest`), and to `updates.verfüg.bar/macos_qemu_guest_agent/`.
The Intel binary is built with `build-intel.sh`, outside CI.

## Source rules

C89 plus `long long`; no external libraries, no `poll()`/`kqueue`, `select()` only; hand-rolled
`cfmakeraw`. Out of memory exits (service wrapper restarts it).
