#!/usr/bin/env python3
"""Verify the documented test evidence. Results from older builds are excluded."""
from pathlib import Path
import re
import sys

root = Path(sys.argv[1])

def contains(group, filename, *markers):
    path = root / group / filename
    return path.is_file() and all(marker in path.read_text(errors="replace") for marker in markers)

def clean(group, filename):
    path = root / group / filename
    if not path.is_file():
        return False
    text = path.read_text(errors="replace")
    return ("Phase 7 - verify link counts" in text
            and "No modify flag set, skipping filesystem flush and exiting." in text
            and not re.search(r"valuable metadata changes|should be merged|would clear|would reset|would junk|would rebuild|corrupt", text, re.I))

def check_orphan(profile, version, mode):
    prefix = f"orphan-{profile}-{version}-{mode}"
    group = {"high": "high", "bmap": "bmap"}.get(mode, "orphan")
    basic = contains(group, prefix + ".linux.txt", "LINUX_DONE") and clean(group, prefix + ".linux.repair")
    basic &= contains(group, prefix + ".linux.agi", "nonempty heads=0")
    if mode == "normal":
        return (basic and clean(group, prefix + ".freebsd.repair")
                and contains(group, prefix + ".freebsd.txt", "ORPHAN_CHAIN_OK", "ORPHAN_MMAP_OK",
                             "ORPHAN_CROSS_RENAME_OK", "ORPHAN_GUEST_DONE")
                and contains(group, prefix + ".linux.txt", "ORPHAN_CHAIN_OK", "ORPHAN_MMAP_OK",
                             "ORPHAN_CROSS_RENAME_OK"))
    if mode == "high":
        return (basic and clean(group, prefix + ".freebsd.repair")
                and contains(group, prefix + ".freebsd.txt", "HIGH_ORPHAN", "extents=48",
                             "ORPHAN_HIGH_OK", "ORPHAN_GUEST_DONE")
                and contains(group, prefix + ".map", "data offset 4294967296")
                and contains(group, prefix + ".linux.txt", "ORPHAN_HIGH_OK"))
    if mode == "bmap":
        return (basic and clean(group, prefix + ".freebsd.repair")
                and contains(group, prefix + ".freebsd.txt", "ORPHAN_LINUX_BMAP_RETIRED extents=64",
                             "ORPHAN_LINUX_BMAP_RETIRED extents=520", "ORPHAN_GUEST_DONE")
                and contains(group, prefix + ".linux.txt", "ORPHAN_LINUX_BMAP_OK"))
    basic &= contains(group, prefix + ".linux.txt", "Starting recovery", "ORPHAN_RECOVERY_OK")
    basic &= contains(group, prefix + ".dirty.repair", "valuable metadata changes")
    if mode == "commit":
        return basic and contains(group, prefix + ".freebsd.txt", "ORPHAN_COMMIT_STOP", "ORPHAN_GUEST_DONE")
    return (basic and contains(group, prefix + ".freebsd.txt", "ORPHAN_DIRTY_READY")
            and contains(group, prefix + ".guard.raw", "ORPHAN_RW_GUARD_OK")
            and contains(group, prefix + ".guard.txt", ".img: OK")
            and contains(group, prefix + ".dirty.agi", "nonempty heads=1"))

def qualification(version):
    for profile in ("v4", "v5"):
        for mode, name in (("normal", "same-bucket chain, mmap, metadata and cross-directory rename"),
                           ("commit", "Linux replay after insertion COMMIT (diagnostic)"),
                           ("dirty", "post-home power loss, RW refusal and Linux cleanup")):
            yield f"{profile.upper()} {name}", check_orphan(profile, version, mode)
        prefix = f"retirement-fault-{profile}-{version}"
        yield f"{profile.upper()} Linux replay of middle-chain retirement (diagnostic)", (
            contains("retirementfault", prefix + ".freebsd.txt", "testing final orphan-chain transaction",
                     "ORPHAN_RETIRE_COMMIT_STOP", "RETIREMENT_FAULT_GUEST_DONE")
            and contains("retirementfault", prefix + ".linux.txt", "Starting recovery",
                         "ORPHAN_RETIRE_REPLAY_OK", "LINUX_DONE")
            and contains("retirementfault", prefix + ".linux.agi", "nonempty heads=0")
            and clean("retirementfault", prefix + ".linux.repair"))
        prefix = f"open-unlink-{profile}-{version}"
        yield f"{profile.upper()} POSIX open unlink and replacement regression", (
            contains("rsyncopen", prefix + ".freebsd.txt", "OPEN_UNLINK_POSIX_OK", "OPEN_UNLINK_GUEST_DONE")
            and contains("rsyncopen", prefix + ".linux.txt", "OPEN_UNLINK_POSIX_OK", "LINUX_DONE")
            and clean("rsyncopen", prefix + ".freebsd.repair")
            and clean("rsyncopen", prefix + ".linux.repair"))
        prefix = f"rsync-open-{profile}-{version}"
        yield f"{profile.upper()} real rsync replacing/deleting open destinations", (
            contains("rsyncopen", prefix + ".freebsd.txt", "rsync  version 3.4.1",
                     "RSYNC_OPEN_POSIX_OK", "RSYNC_OPEN_GUEST_DONE")
            and contains("rsyncopen", prefix + ".linux.txt", "RSYNC_OPEN_VERIFY_OK", "LINUX_DONE")
            and clean("rsyncopen", prefix + ".freebsd.repair")
            and clean("rsyncopen", prefix + ".linux.repair"))
    for profile, physical in (("20tb", "byte=19791209451553 AG=18"),
                              ("20tib", "byte=21303038029857 AG=31")):
        yield f"V4 {profile} high-inode open BMAP retirement", check_orphan(profile, version, "high")
        prefix = f"dev149-window-{profile}-{version}"
        yield f"V4 {profile} file operations across BMAP and physical boundary", (
            contains("regression", prefix + "-write.txt", "WINDOW_PASS", "DONE_WINDOW")
            and contains("regression", prefix + "-write.map", "PHYSICAL_PASS " + physical)
            and contains("regression", prefix + "-linux-read.txt", "WINDOW_PASS", "LINUX_DONE")
            and clean("regression", prefix + "-write.repair"))
    yield "V5 open Linux-created 64/520-extent BMAP retirement", check_orphan("v5", version, "bmap")
    prefix = f"dev149-native-{version}"
    yield "V5 native 20 TiB + 32 MiB formatter and multi-AG file operations", (
        contains("regression", prefix + "-format.txt", "DONE_V5", "agcount=81")
        and contains("regression", prefix + "-write.txt", "CREATE_OK", "APPEND_OK",
                     "TRUNCATE_OK", "SPARSE_OK", "MULTI_OK", "V5_READ_PASS")
        and contains("regression", prefix + "-write.map", "55 payloads checked in 55 allocation groups")
        and contains("regression", prefix + "-linux-read.txt", "V5_READ_PASS", "LINUX_DONE")
        and clean("regression", prefix + "-format.repair")
        and clean("regression", prefix + "-write.repair"))
    for profile in ("20tb", "20tib", "v5"):
        prefix = f"dev147-sparse-{profile}-{version}"
        yield f"Real rsync interrupted/sparse/incremental/delete {profile}", (
            contains("rsync", prefix + "-interrupt.txt", "RSYNC_INTERRUPT_PERSIST_OK")
            and contains("rsync", prefix + "-resume.txt", "RSYNC_RESUME_OK",
                         "RSYNC_INCREMENTAL_OK", "RSYNC_SPARSE_FINAL_OK")
            and contains("rsync", prefix + "-linux-ro.txt", "RSYNC_SPARSE_CONTENTS_OK", "LINUX_DONE")
            and contains("rsync", prefix + "-linux-rw.txt", "RSYNC_SPARSE_CONTENTS_OK", "LINUX_DONE")
            and clean("rsync", prefix + "-interrupt.repair")
            and clean("rsync", prefix + "-resume.repair")
            and clean("rsync", prefix + "-linux-rw.repair"))
    prefix = f"dev149-closedretirement-{version}"
    yield "V5 closed BMAP retirement, large indexed directories and rsync", (
        contains("closedretirement", prefix + "-write.txt", "BMAP_RSYNC_DELETE_OK",
                 "BMAP_RSYNC_COPY_UPDATE_OK", "DONE_DEV146")
        and contains("closedretirement", prefix + "-linux-ro.txt", "VERIFY_RETIREMENT_OK", "LINUX_DONE")
        and contains("closedretirement", prefix + "-linux-rw.txt", "VERIFY_RETIREMENT_OK", "LINUX_DONE")
        and contains("closedretirement", prefix + "-audit.txt", "RMAP_AG_AUDIT_PASS")
        and clean("closedretirement", prefix + "-write.repair")
        and clean("closedretirement", prefix + "-linux-rw.repair"))
    yield "V5 dense Leaf1 reclamation, indexed replacement and rsync reuse", (
        contains("leaf1", f"partial-{version}.txt", "DONE_DEV148")
        and contains("leaf1", f"empty-{version}.txt", "LEAF1_RSYNC_EMPTY_OK")
        and contains("leaf1", f"reuse-{version}.txt", "LEAF1_VERIFY_REUSE_OK")
        and contains("leaf1", f"linux-rw-{version}.txt", "LEAF1_VERIFY_REUSE_OK", "LINUX_DONE")
        and all(clean("leaf1", f"{phase}-{version}.repair") for phase in ("partial", "empty", "reuse", "linux-rw")))

left = dict(qualification("14.5"))
right = dict(qualification("15.2"))
print("| Scenario | FreeBSD 14.5 | FreeBSD 15.2 |")
print("|---|---|---|")
for name, first in left.items():
    print(f"| {name} | {'PASS' if first else 'NOT QUALIFIED'} | {'PASS' if right[name] else 'NOT QUALIFIED'} |")
count = sum(clean(p.parent.name, p.name) for p in root.glob("*/*.repair"))
dirty = sum(1 for p in root.glob("*/*.dirty.repair")
            if "valuable metadata changes" in p.read_text(errors="replace"))
print(f"\nClean offline repair transcripts: **{count}**. Expected dirty-log refusals: **{dirty}**.")
