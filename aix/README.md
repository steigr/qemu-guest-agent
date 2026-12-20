# qemu-guest-agent for AIX

The QEMU guest agent for AIX 7.3 on POWER: dompteur's `aix73` guest, AIX 7.3 TL4 (7300-04-00) on
an emulated POWER9 (`qemu-system-ppc64 -machine pseries`). It is the macOS agent's C, ported, and it
replaces the Go agent dompteur built into its own image (`cmd/aix-guest-agent` 0.1.1).

## Status

See "What has run" at the end before relying on any of it.

| | |
| --- | --- |
| Version | 0.2.0 (`QGA_VERSION` in `core/dispatch.h`) |
| Channel | `/dev/vty1`, the pseries' second virtual terminal (`spapr-vty`, `reg=0x30001000` in dompteur). Serial only: AIX has no virtio driver, so no virtio-serial and no vsock. |
| Started by | init, from `/etc/inittab`: `qemuga:2:respawn:/usr/sbin/qemu-guest-agent --log /var/adm/qemu-guest-agent.log`, after `rctcpip` |
| Package | installp fileset `qemu_guest_agent.rte` in `qemu_guest_agent-<version>.bff` (`ci/build-package.sh`), published as `aix_qemu_guest_agent` |
| Built with | gcc from the AIX Toolbox (`dnf install gcc make`), 64-bit (`-maix64`), linked with `libperfstat` |

## Commands

The macOS agent's set, but for the listening-port table:

- **Protocol**: `guest-ping`, `guest-sync`, `guest-sync-id`, `guest-sync-delimited`, `guest-info`,
  and `guest-request-part` (below).
- **Exec, with sessions**: `guest-exec` (with `capture-output`, `input-data`, `env`, and `stream`,
  `stdin`, `tty`, `rows`, `cols` for a session), `guest-exec-status`, `guest-exec-read`,
  `guest-exec-input`, `guest-exec-resize`, `guest-exec-signal`. What `dompteur exec -i` and `-t`
  need. A session's terminal is a pty from AIX's `/dev/ptc`.
- **Files**: `guest-file-open`, `-close`, `-read`, `-write`, `-seek`, `-flush`.
- **System**: `guest-get-host-name`, `guest-get-time`, `guest-set-time`, `guest-get-timezone`,
  `guest-get-load`, `guest-get-osinfo` (`oslevel -s`), `guest-get-vcpus`, `guest-get-fsinfo`
  (`mntctl`), `guest-network-get-interfaces`, `guest-get-users`, `guest-shutdown` (`shutdown -F`,
  `-Fh`, `-Fr`).
- **Hardware** (libperfstat): `guest-get-memory-block-info`, `guest-get-memory-blocks`,
  `guest-get-cpustats`, `guest-get-disks`, `guest-get-diskstats`.
- **Freeze**: `guest-fsfreeze-status`, `-freeze`, `-freeze-list`, `-thaw`: JFS2's own freeze
  (`fscntl(FSCNTL_FREEZE)`, what `chfs -a freeze=` does) on every local read-write JFS2, the root last.
  JFS2 wants a timeout: 600 s, after which it thaws itself. The agent refuses file, exec, time and
  shutdown commands and writes no log until `guest-fsfreeze-thaw`.
- **Users**: `guest-set-user-password` (`chpasswd -c`, `-e` for a crypted one),
  `guest-ssh-get-authorized-keys`, `-add-authorized-keys`, `-remove-authorized-keys`.

`/usr/bin/stat`, which the host runs for a file's size, mode and time, does not exist on AIX; a
`guest-exec` of it runs the agent's own `--applet stat`, which takes GNU's `-c "%s %f %Y"` and BSD's
`-f "%z %p %m"`.

## The 4 KB rule and `guest-request-part`

AIX's console driver hangs the port for good when some 4 KB have come to it and not been read while
the agent is in a `write` (dompteur's measurement on 7300-04-00, 2026-12-17: a request of 4070 bytes
went through 300 times, one of 4600 never; the port stays dead until the guest restarts). So:

- **The host sends no line longer than 4 KB.** A longer request goes in parts: each part is
  `{"execute":"guest-request-part","arguments":{"data":BASE64,"first":BOOL,"last":BOOL}}`, where
  `data` is the next piece of the request's own line. Every part but the last is answered with
  `{"return":{}}`, the last with the whole request's reply. dompteur's client does this
  (`internal/qga/parts.go`: 2048 bytes a part, lines under 3000) when `guest-info` lists the command,
  and this agent lists it. A request put together from parts may be 1 MiB.
- **A part may carry its checksum** (0.2.0): `"crc32"`, the CRC-32 (IEEE, Go's
  `crc32.ChecksumIEEE`) of what its `data` decodes to, an integer from 0 to 4294967295. `guest-info`
  lists `"request-part-checksums":["crc32"]`, so that a host knows the agent checks it (0.1.0 ignores
  it). A part that does not match, whose `crc32` is not such an integer, or that has none when an
  earlier part of the request had one is refused with a `desc` that starts `part checksum`. As with
  bad base64, AIX's agent then drops the request: dompteur sends AIX's parts once (`DefaultParts`,
  no retries), and the call fails rather than running a changed request. The HP-UX agent's README,
  "Part checksums", has the same protocol, and why it is there: a serial port that loses bytes.
- **The agent never sits in a write while input waits.** The port is non-blocking, and while a reply
  goes out, what arrives is read into the agent's own buffer before the next write
  (`transport/serve.c`). Requests read so are answered in order once the reply has gone.

Replies are not limited: the agent's lines to the host may be long (a `guest-exec-read` is up to 64
KiB of base64).

## Building, testing, installing

On AIX, as root, with gcc and make from the AIX Toolbox:

```sh
make                 # ./qemu-guest-agent
make test            # --self-test, then tests/stdio.sh
make install         # /usr/sbin/qemu-guest-agent and its inittab entry; --uninstall takes both away
ksh ci/build-package.sh /tmp/out    # the installp fileset, needs bos.adt.insttools
ksh ci/test-package.sh /tmp/out/qemu_guest_agent-0.2.0.bff
```

`--install` (and so the fileset's configuration script) also removes the inittab entry `dompteur`
when it runs dompteur's `aix-guest-agent`, and stops it: two agents on one port take each other's
bytes.

On any Linux or macOS host, the portable part (`core/`, the exec, file, ssh and stat commands, the
serve loop) is tested with the sanitizers:

```sh
make -C aix/tests
```

## Layout

```
core/        JSON, base64, the command table, guest-request-part, the log. Portable.
commands/    one file per family; system.c, hw.c, freeze.c and user.c are AIX's, the rest POSIX
transport/   tty.c (the port, raw) and serve.c (the one loop)
install.c    --install/--uninstall (/etc/inittab), --daemon
ci/          build-package.sh (mkinstallp) and test-package.sh (installp), run on AIX
tests/       stdio.sh (the binary over stdin/stdout, on AIX and the host); the host tests
```

## CI and publishing

`.forgejo/workflows/aix-qemu_guest_agent.yml`. Its `host` job runs the host tests, cppcheck and
shellcheck on an ordinary runner for every change to `aix/`. Its `package` job runs where the
repository variable `AIX_RUNNER` names a runner: a host runner that reaches an AIX 7.3 guest over
ssh (`AIX_GUEST_SSH`), now qga-guests-mac (label `aix`), with dompteur's `aix73` beside it. There it
builds, self-tests, packages, installs, removes and installs again, and on `main` publishes the
`.bff` to the organisation's generic packages as `aix_qemu_guest_agent` (its version and `latest`)
and to the verfuegbar publisher.

## What has run

- **On AIX 7.3 TL4 (7300-04-00-2546)**, a guest freshly installed from its DVD by dompteur's `aix73`
  path (`dompteur run --release aix73 --install --aix-dvd`, on a Mac, QEMU 11.1.2 with the AIX patch,
  TCG), on 2026-12-18:
  - built with gcc 13.3 from the AIX Toolbox, 64-bit, without warnings; `make test`: the self-test's
    172 checks (sessions on a `/dev/ptc` terminal, perfstat, mntctl, the freeze's state) and
    `tests/stdio.sh`;
  - a real JFS2 freeze of `/home` (`guest-fsfreeze-freeze-list`): a write to it waited until the
    thaw and went through then;
  - `ci/build-package.sh` (mkinstallp from `bos.adt.insttools`) and `ci/test-package.sh`: installed,
    started by init, removed with nothing left, installed again. The install took over `/dev/vty1`
    from dompteur's Go agent (its `dompteur` inittab entry removed, the process ended);
  - dompteur itself against the installed agent on `/dev/vty1`: `dompteur exec`, `exec -i`, `exec -t`
    (the terminal's size, ^C), `dompteur cp` of 1 MiB both ways (in: 4.7 s, in 2,260 requests,
    every long one in parts; out: 0.8 s; the same bytes back), and the shutdown dompteur asks for when
    it stops (`guest-shutdown`: AIX off 67 s later). Idle, the agent uses no CPU.
- **0.2.0, by the workflow's `package` job** in the AIX guest of the `aix` runner, on 2026-12-20
  (run 73 of `aix-qemu_guest_agent.yml`): built with gcc, the self-test's 183 checks (the part
  checksums' among them) and `tests/stdio.sh`, the fileset made, installed and checked, and
  published.
- **The host tests**, on macOS 15 (clang) and Debian (gcc), with ASan and UBSan; 0.2.0's on macOS 26
  (clang) and Ubuntu 24.04 (gcc 13), on 2026-12-20, and by the workflow's `host` job.
- **Not run**: a freeze of `/` and of every filesystem at once, `guest-set-user-password`,
  `guest-set-time`, and a host sending checked parts to 0.2.0 over `/dev/vty1` (dompteur's AIX path
  with the agent pinned at 0.2.0).
