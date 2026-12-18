# qemu-guest-agent for AIX

The QEMU guest agent for AIX 7.3 on POWER: dompteur's `aix73` guest, AIX 7.3 TL4 (7300-04-00) on
an emulated POWER9 (`qemu-system-ppc64 -machine pseries`). It is the macOS agent's C, ported, and it
replaces the Go agent dompteur built into its own image (`cmd/aix-guest-agent` 0.1.1).

## Status

See "What has run" at the end before relying on any of it.

| | |
| --- | --- |
| Version | 0.1.0 (`QGA_VERSION` in `core/dispatch.h`) |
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
ksh ci/test-package.sh /tmp/out/qemu_guest_agent-0.1.0.bff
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
shellcheck on an ordinary runner for every change to `aix/`. Its `package` job needs an AIX runner,
and there is none: it runs only where the repository variable `AIX_RUNNER` names one, a host runner
that reaches an AIX 7.3 guest over ssh (`AIX_GUEST_SSH`). There it builds, self-tests, packages,
installs, removes and installs again, and on `main` publishes the `.bff` to the organisation's
generic packages as `aix_qemu_guest_agent` (its version and `latest`) and to the verfuegbar publisher.

## What has run

- **The host tests**, on macOS 15 (clang) and Debian (gcc), with ASan and UBSan: the self-test's
  portable checks and the host tests (220 checks), and `tests/stdio.sh` against the host build.
- **Not yet on AIX.** Nothing AIX-only (`commands/system.c`, `hw.c`, `freeze.c`, `user.c`,
  `install.c`, the `/dev/ptc` terminal, the port's behaviour) has been compiled or run, and the
  installp fileset has not been made. Its template's fields are from IBM's `mkinstallp`
  documentation, not from a run.
