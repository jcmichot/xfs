#!/usr/bin/env python3
"""Verify current-run qualification from saved transcripts, never old reports.

A missing phase is NOT QUALIFIED, not presumed to pass. The summary
counts complete scenarios per kernel and clean/expected-dirty repair
transcripts separately.
"""
from pathlib import Path
import re
import sys

RESULTS = Path(sys.argv[1])


def contains(group, filename, *markers):
    path = RESULTS / group / filename
    return path.is_file() and all(marker in path.read_text(errors="replace") for marker in markers)


def clean_text(text):
    return ("Phase 7 - verify link counts" in text
            and "No modify flag set, skipping filesystem flush and exiting." in text
            and not re.search(r"valuable metadata changes|should be merged|would clear|would reset|would junk|would rebuild|corrupt",
                              text, re.I))


def clean(group, filename):
    path = RESULTS / group / filename
    return path.is_file() and clean_text(path.read_text(errors="replace"))


def wide(version, prefix, audit_suffix, marker):
    stem = f"{prefix}-{version}"
    return (contains("wide", stem + "-cut.txt", "DA_CUT_OK", "DA_VERIFY_OK", "DA_GUEST_DONE")
            and clean("wide", stem + "-cut.repair")
            and contains("wide", stem + "-" + audit_suffix + ".audit", marker)
            and contains("wide", stem + "-linux-rw.txt", "DA_VERIFY_OK", "LINUX_DONE")
            and clean("wide", stem + "-linux-rw.repair")
            and contains("wide", stem + "-" + audit_suffix + "-linux.audit", marker))


def fault(group, stem, mode, marker):
    return (contains(group, stem + ".prepare.txt", mode + "_PREPARE_OK", mode + "_GUEST_DONE")
            and clean(group, stem + ".before.repair")
            and contains(group, stem + ".fault.txt", mode + "_COMMIT_STOP", mode + "_GUEST_DONE")
            and contains(group, stem + ".dirty.repair", "valuable metadata changes")
            and contains(group, stem + ".linux.txt", "Starting recovery", mode + "_REPLAY_OK", "LINUX_DONE")
            and clean(group, stem + ".linux.repair")
            and contains(group, stem + ".linux.audit", marker)
            and (RESULTS / group / (stem + ".before.audit")).read_bytes()
                == (RESULTS / group / (stem + ".dirty.audit")).read_bytes()
            and (RESULTS / group / (stem + ".before.counters")).read_bytes()
                == (RESULTS / group / (stem + ".dirty.counters")).read_bytes())


def scenarios(version):
    yield "V4 empty LeafN across different parents (280,000 entries)", wide(
        version, "wide", "cross", "DA_CROSS_VERIFIED")
    yield "V4 live LeafN entries moved across different parents, opposite direction", wide(
        version, "wide-live", "cross", "DA_CROSS_LIVE_VERIFIED")
    yield "V4 recursive internal join, two-level root contracts to one", wide(
        version, "wide-recursive", "recursive", "DA_RECURSIVE_VERIFIED")
    yield "V4 join and conversion to Leaf1, Linux replays durable COMMIT", fault(
        "rootfault", f"root-fault-{version}", "DA_ROOT", "DA_ROOT_COLLAPSE_VERIFIED")
    yield "V4 recursive internal join, Linux replays durable COMMIT", fault(
        "wide", f"recursive-fault-{version}", "DA_RECURSIVE", "DA_RECURSIVE_VERIFIED")
    for inode_size in (256, 512):
        stem = f"dir2-{inode_size}-{version}"
        yield f"V4 DIR2 {inode_size}-byte inodes: partial deletion, refill, real rsync --delete", (
            contains("dir2", stem + "-partial.txt", "DIR2_PARTIAL_OK", "DIR2_VERIFY_PARTIAL_OK", "DONE_DIR2")
            and contains("dir2", stem + "-refill.txt", "DIR2_REFILL_OK", "DIR2_VERIFY_REFILL_OK", "DONE_DIR2")
            and contains("dir2", stem + "-rsync.txt", "rsync  version 3.4.1", "DIR2_RSYNC_OK",
                         "DIR2_VERIFY_RSYNC_OK", "DONE_DIR2")
            and contains("dir2", stem + "-linux-ro.txt", "DIR2_VERIFY_RSYNC_OK", "LINUX_DONE")
            and contains("dir2", stem + "-linux-rw.txt", "DIR2_VERIFY_RSYNC_OK", "LINUX_DONE")
            and all(clean("dir2", stem + "-" + phase + ".repair") for phase in ("partial", "refill", "rsync", "linux-rw")))
        stem = f"double-{inode_size}-{version}"
        yield f"V4 DIR2 {inode_size}-byte inodes: both data pages retired during rename replacement", (
            contains("double", stem + "-mutate.txt", "DIR2_DOUBLE_RENAME_OK", "DIR2_DOUBLE_VERIFY_OK", "DONE_DIR2")
            and contains("double", stem + "-linux-rw.txt", "DIR2_DOUBLE_VERIFY_OK", "LINUX_DONE")
            and clean("double", stem + "-mutate.repair")
            and clean("double", stem + "-linux-rw.repair"))
    stem = f"empty-256-{version}"
    yield "V4 6,500-name BMAP directory: rsync empties, final rmdir, space reused", (
        contains("empty", stem + "-mutate.txt", "rsync  version 3.4.1", "DA_EMPTY_PARENT",
                 "DA_EMPTY_RMDIR_OK", "DA_EMPTY_VERIFY_OK", "DA_EMPTY_DONE")
        and contains("empty", stem + "-linux-rw.txt", "DA_EMPTY_VERIFY_OK", "LINUX_DONE")
        and contains("empty", stem + ".agi", "nonempty heads=0")
        and clean("empty", stem + "-mutate.repair") and clean("empty", stem + "-linux-rw.repair"))
    stem = f"deep-{version}"
    yield "V4 Linux 30,615-name fragmented deep BMAP: tail/interval/pair cuts", (
        all(contains("deep", stem + "-" + phase + ".txt", "DEEP_CUT_OK", "DEEP_VERIFY_OK", "DEEP_GUEST_DONE")
            and clean("deep", stem + "-" + phase + ".repair")
            and contains("deep", stem + "-" + phase + ".audit", "DIR2_AUDIT")
            for phase in ("tail", "last", "first-merge"))
        and contains("deep", stem + "-linux-rw.txt", "DEEP_VERIFY_OK", "LINUX_DONE")
        and clean("deep", stem + "-linux-rw.repair"))
    for profile, physical in (("20tb", "byte=19791209451553 AG=18"),
                              ("20tib", "byte=21303038029857 AG=31")):
        stem = f"dev149-window-{profile}-{version}"
        yield f"V4 {profile}: physical last AG, high inode, BMAP-boundary writes", (
            contains("large", stem + "-write.txt", "WINDOW_PASS", "DONE_WINDOW")
            and contains("large", stem + "-write.map", "PHYSICAL_PASS " + physical)
            and contains("large", stem + "-linux-read.txt", "WINDOW_PASS", "LINUX_DONE")
            and clean("large", stem + "-write.repair"))
    for profile in ("20tb", "20tib"):
        stem = f"orphan-{profile}-{version}-high"
        yield f"V4 {profile}: high inode and open BMAP final retirement", (
            contains("high", stem + ".freebsd.txt", "HIGH_ORPHAN", "extents=48",
                     "ORPHAN_HIGH_OK", "ORPHAN_GUEST_DONE")
            and contains("high", stem + ".map", "data offset 4294967296")
            and contains("high", stem + ".linux.txt", "ORPHAN_HIGH_OK", "LINUX_DONE")
            and contains("high", stem + ".linux.agi", "nonempty heads=0")
            and clean("high", stem + ".freebsd.repair") and clean("high", stem + ".linux.repair"))
    stem = f"orphan-v5-{version}-bmap"
    yield "V5 open Linux-created 64/520-extent BMAP final retirement", (
        contains("v5bmap", stem + ".freebsd.txt", "ORPHAN_LINUX_BMAP_RETIRED extents=64",
                 "ORPHAN_LINUX_BMAP_RETIRED extents=520", "ORPHAN_GUEST_DONE")
        and contains("v5bmap", stem + ".linux.txt", "ORPHAN_LINUX_BMAP_OK", "LINUX_DONE")
        and contains("v5bmap", stem + ".linux.agi", "nonempty heads=0")
        and clean("v5bmap", stem + ".freebsd.repair") and clean("v5bmap", stem + ".linux.repair"))
    stem = f"dev149-native-{version}"
    yield "V5 native 20 TiB + 32 MiB formatter; multi-AG file operations", (
        contains("large", stem + "-format.txt", "DONE_V5", "agcount=81")
        and contains("large", stem + "-write.txt", "CREATE_OK", "APPEND_OK",
                     "TRUNCATE_OK", "SPARSE_OK", "MULTI_OK", "V5_READ_PASS")
        and contains("large", stem + "-write.map", "55 payloads checked in 55 allocation groups")
        and contains("large", stem + "-linux-read.txt", "V5_READ_PASS", "LINUX_DONE")
        and contains("large", stem + "-audit.txt", "RMAP_AG_AUDIT_PASS")
        and clean("large", stem + "-format.repair") and clean("large", stem + "-write.repair"))
    stem = f"dev146-{version}.img"
    yield "V5 closed BMAP retirement, large indexed directories, real rsync", (
        contains("v5retire", stem + "-write.txt", "BMAP_RSYNC_DELETE_OK",
                 "BMAP_RSYNC_COPY_UPDATE_OK", "DONE_DEV146")
        and contains("v5retire", stem + "-linux-read.txt", "VERIFY_RETIREMENT_OK", "LINUX_DONE")
        and contains("v5retire", stem + "-linux-rw.txt", "VERIFY_RETIREMENT_OK", "LINUX_DONE")
        and clean("v5retire", stem + "-write.repair")
        and clean("v5retire", stem + "-linux-rw.repair"))
    for profile in ("20tb", "20tib", "v5"):
        stem = f"dev147-sparse-{profile}-{version}"
        yield f"Real rsync interrupted/sparse/incremental/delete {profile}", (
            contains("sparse", stem + "-interrupt.txt", "RSYNC_INTERRUPT_PERSIST_OK")
            and contains("sparse", stem + "-resume.txt", "RSYNC_RESUME_OK",
                         "RSYNC_INCREMENTAL_OK", "RSYNC_SPARSE_FINAL_OK")
            and contains("sparse", stem + "-linux-ro.txt", "RSYNC_SPARSE_CONTENTS_OK", "LINUX_DONE")
            and contains("sparse", stem + "-linux-rw.txt", "RSYNC_SPARSE_CONTENTS_OK", "LINUX_DONE")
            and all(clean("sparse", stem + "-" + phase + ".repair")
                    for phase in ("interrupt", "resume", "linux-rw"))
            and (profile != "v5" or contains("sparse", stem + "-audit.txt", "RMAP_AG_AUDIT_PASS")))
    for profile in ("v4", "v5"):
        stem = f"open-unlink-{profile}-{version}"
        yield f"{profile.upper()} open last-link removal and replacement", (
            contains("open", stem + ".freebsd.txt", "OPEN_UNLINK_POSIX_OK", "OPEN_UNLINK_GUEST_DONE")
            and contains("open", stem + ".linux.txt", "OPEN_UNLINK_POSIX_OK", "LINUX_DONE")
            and clean("open", stem + ".freebsd.repair") and clean("open", stem + ".linux.repair"))
        stem = f"rsync-open-{profile}-{version}"
        yield f"{profile.upper()} actual rsync open replacement/delete", (
            contains("open", stem + ".freebsd.txt", "rsync  version 3.4.1", "RSYNC_OPEN_POSIX_OK",
                     "RSYNC_OPEN_GUEST_DONE")
            and contains("open", stem + ".linux.txt", "RSYNC_OPEN_VERIFY_OK", "LINUX_DONE")
            and clean("open", stem + ".freebsd.repair") and clean("open", stem + ".linux.repair"))
        stem = f"orphan-{profile}-{version}-normal"
        yield f"{profile.upper()} same-bucket AGI chain, mmap and cross-directory rename", (
            contains("open", stem + ".freebsd.txt", "ORPHAN_CHAIN_OK", "ORPHAN_MMAP_OK",
                     "ORPHAN_CROSS_RENAME_OK", "ORPHAN_GUEST_DONE")
            and contains("open", stem + ".linux.txt", "ORPHAN_CHAIN_OK", "ORPHAN_MMAP_OK",
                         "ORPHAN_CROSS_RENAME_OK", "LINUX_DONE")
            and contains("open", stem + ".linux.agi", "nonempty heads=0")
            and clean("open", stem + ".freebsd.repair") and clean("open", stem + ".linux.repair"))


first = list(scenarios("14.5"))
second = list(scenarios("15.2"))
assert [label for label, _ in first] == [label for label, _ in second]
print("| Complete current-run scenario | FreeBSD 14.5 | FreeBSD 15.2 |")
print("|---|:---:|:---:|")
for (label, a), (_, b) in zip(first, second):
    print(f"| {label} | {'PASS' if a else 'NOT QUALIFIED'} | {'PASS' if b else 'NOT QUALIFIED'} |")
print(f"\n**Complete accepted scenarios:** 14.5: {sum(p for _, p in first)}/{len(first)}; "
      f"15.2: {sum(p for _, p in second)}/{len(second)}. Missing phases are not counted.")
repairs, expected_dirty, other = [], [], []
for path in sorted(RESULTS.glob("*/*.repair")):
    if path.parent.name in ("exploratory", "build"):
        continue
    text = path.read_text(errors="replace")
    if clean_text(text):
        repairs.append(path)
    elif path.name.endswith(".dirty.repair") and "valuable metadata changes" in text:
        expected_dirty.append(path)
    else:
        other.append(path)
print(f"\n**Debian 13 offline checks:** {len(repairs)} clean repair transcripts; "
      f"{len(expected_dirty)} deliberately dirty journal transcripts; {len(other)} other/non-clean transcripts.")
for path in other:
    print(f"- Review: `{path.relative_to(RESULTS)}`")
