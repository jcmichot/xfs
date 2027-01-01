# Disposable-image qualification

All tests use isolated QEMU guests with regular sparse disk images.
Never substitute a real disk or a production volume.

The current release is **alpha-0.3**. The qualification directory
[dev14.12](dev14.12/README.md) retains its original internal fixture name
so that historical references and test scripts remain reproducible.
Earlier directories document the previous development fixtures and their
coverage. They are not claims of current-build requalification unless the
current report lists the corresponding test.

The Git repository includes test sources, scripts, auditors and validation
summaries. The complete validation archive retains the matching module
binaries, raw serial output, selection manifests, allocation audits,
repair transcripts, checksums and earlier development evidence. No
filesystem images, production disk data or private Library identifiers
are published.

Prepare the matching FreeBSD kernel sources and userland sysroots,
Clang/LLD, Debian 13 kernel and modules, xfsprogs, QEMU, genisoimage,
Python and static BusyBox as documented in the test setup. Real rsync
tests use upstream rsync 3.4.1 binaries built for the guest releases.
