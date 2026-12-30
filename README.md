# qemu-guest-agent

A native QEMU Guest Agent (QGA protocol) for systems QEMU's own agent never ran on: IRIX 6.5 under
the [IRIS](https://git.stei.gr/irix/iris) emulator, Mac OS X 10.0 to 10.15 under QEMU, and HP-UX 11i
v3 on an emulated PA-RISC A400. All come from one C89 source that has been ported, not shared: the
IRIX agent started as a copy of the Mac OS X one, the HP-UX agent as a copy of the IRIX one, and each
now has its own folder, build file, README and release workflow. Their
drivers are in [virtio-drivers](https://git.stei.gr/virtualization/virtio-drivers).

## Agents

| Agent | Platform | Channel | Version | Package |
| --- | --- | --- | --- | --- |
| [aix](aix) | AIX 7.3 on POWER (pseries) | the second virtual terminal, `/dev/vty1` (serial only) | 0.2.0 | `aix_qemu_guest_agent` (installp fileset `qemu_guest_agent.rte`) |
| [hpux](hpux) | HP-UX 11i v3 (B.11.31), PA-RISC | serial: the Diva card's second port, `/dev/tty0p1` | 0.2.0 | `hpux_qemu_guest_agent` (SD-UX product `qemu-guest-agent`) |
| [irix](irix) | IRIX 6.5 | virtio-serial ([virtio_serial](https://git.stei.gr/virtualization/virtio-drivers/src/branch/main/irix/virtio_serial)) | 0.2.0 | `irix_qemu_guest_agent` (inst product `qemu_guest_agent`) |
| [macos](macos) | Mac OS X 10.0 to 10.5 PowerPC, 10.4 to 10.15 Intel | virtio console or pci-serial, and vsock ([virtio_vsock](https://git.stei.gr/virtualization/virtio-drivers/src/branch/main/macos/virtio_vsock)) | 0.4.2 | `macos_qemu_guest_agent` |

The version is `QGA_VERSION` in each agent's `core/dispatch.h`.

## Layout

```
aix/                 sources, Makefile, tests, README.md, CLAUDE.md; aix/tests/ its host tests
aix/ci/              builds the installp fileset and installs, removes and installs it again, on AIX
hpux/                sources, Makefile (HP-UX make, gcc), tests, README.md, CLAUDE.md
hpux/ci/             builds and checks the SD-UX depot in the HP-UX guest; guest.sh reaches it by ssh
irix/                sources, Makefile (smake), tests, README.md, CLAUDE.md (the end-to-end suite)
irix/ci/             builds, installs and describes the inst package in the IRIX guest
macos/               sources, Makefile, build-intel.sh (the Intel binary), tests, README.md
macos/ci/            builds and packages the agent in the Panther guest of the macosx-ppc runner
ci/                  runner side, both platforms: package registry and verfuegbar publisher uploads
tests/               host tests of both agents' portable code (make -C tests)
.forgejo/workflows/  one workflow per agent: <platform>-qemu_guest_agent.yml, and ci.yml
```

## Host tests

`make -C tests` builds each agent's portable code on a Linux host, with ASan, UBSan and warnings
as errors, and runs it twice: as `test_agent`, which is the agent's own `selftest.c` (without
its checks of the guest-only commands) plus the cases the self-test leaves out, and as the agent
binary itself, through its `tests/stdio.sh` and `tests/agent/cli.sh`. The guest-only parts
(hardware, system, freeze, user, install, vsock) are stood in for and are tested in the
guests. `ci.yml` runs the host tests on every pull request and push, with coverage
([gocov](https://code.stei.gr/coverage)), and lints `ci/` with shellcheck and the sources with
cppcheck. The host tests live outside `irix/` and `macos/` so that changing them does not
rebuild and republish an agent. For HP-UX there is one, `test_hpux`: `guest-request-part` and its
checksums, on a channel that loses bytes as HP-UX's serial port does; the rest of that agent is
tested by its self-test in the guest, and `hpux/` is not in the coverage report. AIX's host tests
are its own, `aix/tests`, which its workflow runs.

## Releases

Each agent's workflow runs on a push to `main` that touches it, and on demand. It builds the agent
in its platform's guest, checks the package there, and publishes it twice:

- to this organisation's generic packages, as `<platform>_qemu_guest_agent`
  ([list](https://git.stei.gr/virtualization/-/packages)), under its version and `latest`;
- to the verfuegbar publisher, which serves it at
  `https://updates.xn--verfg-nva.bar/<platform>_qemu_guest_agent/`; the IRIX package is listed on
  [irix.verfüg.bar](https://irix.xn--verfg-nva.bar).

**A version is published once.** `ci/publish-package.sh` looks for each file in the version
before it uploads: a file that is there with the same bytes is left alone (a re-run), and one there
with other bytes ends the job before anything is uploaded, since hosts pin the files by SHA-256
(virtualization/dompteur's `guest/*.tsv`). A rebuild of the same version would make other bytes, so
a change that is to be built needs a new `QGA_VERSION`, and one that is not (a README) is merged
with `[skip ci]` in the merge commit's message. `latest` moves only with a new version.
`REPLACE=1`, by hand, replaces a version that nothing pins yet. `make -C tests publish` tests this.

All tokens are the job's ID token. The registry accepts it through an Authorized Integration whose
audience is the repository variable `AUD`. The publisher accepts it through its policy for this repository and each
workflow.

Nothing about the infrastructure is in this repository. The workflows take it from the repository's
Actions variables and secrets:

| Name | Kind | Used by | What |
| --- | --- | --- | --- |
| `AUD` | variable | both | audience of the package-upload integration |
| `PUBLISHER_URL` | secret | both | the verfuegbar publisher's service |
| `PUBLISHER_AUDIENCE` | variable | both | the audience the publisher accepts |
| `UPDATES_URL` | variable | irix | where the publisher serves packages (the published changelog) |
| `IRIS_SSH_DIR` | variable | irix | where the runner keeps the IRIX guest's ssh key |
| `GUEST_SSH` | variable | macos | `user@host` the runner reaches the PowerPC guest as |
| `SHARE_DIR` | variable | macos | the share on the runner |
| `GUEST_SHARE` | variable | macos | the same share in the guest |
| `AIX_RUNNER` | variable | aix | the label of the runner that reaches an AIX guest (now `aix`, qga-guests-mac); unset, the AIX workflow builds no package |
| `AIX_GUEST_SSH` | variable | aix | `user@host` that runner reaches the AIX guest as (root: installp) |
| `MACOS_GUEST_PASSWORD` | variable (the organisation's) | macos | the guest account's password, for `sudo` (mkbom runs as root); the scripts read it as `GUEST_PASSWORD` |

The scripts take the same names from the environment and stop when one is missing, rather than
falling back to a default.

## Mirror

This repository lives at <https://git.stei.gr/virtualization/qemu-guest-agent>;
<https://github.com/steigr/qemu-guest-agent> is a mirror of it. Pull requests opened on GitHub are imported
there, reviewed and merged, and reach GitHub with the next export.
