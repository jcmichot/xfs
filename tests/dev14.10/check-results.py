#!/usr/bin/env python3
"""Recheck the current revision's saved guest markers and repair transcripts."""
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
    group = {"high": "high", "bmap": "bmap"}.get(mode, "oldfault" if mode == "commit" else "orphan")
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
            contains("oldfault", prefix + ".freebsd.txt", "testing final orphan-chain transaction",
                     "ORPHAN_RETIRE_COMMIT_STOP", "RETIREMENT_FAULT_GUEST_DONE")
            and contains("oldfault", prefix + ".linux.txt", "Starting recovery",
                         "ORPHAN_RETIRE_REPLAY_OK", "LINUX_DONE")
            and contains("oldfault", prefix + ".linux.agi", "nonempty heads=0")
            and clean("oldfault", prefix + ".linux.repair"))
        prefix = f"open-unlink-{profile}-{version}"
        yield f"{profile.upper()} POSIX open unlink and replacement regression", (
            contains("orphan", prefix + ".freebsd.txt", "OPEN_UNLINK_POSIX_OK", "OPEN_UNLINK_GUEST_DONE")
            and contains("orphan", prefix + ".linux.txt", "OPEN_UNLINK_POSIX_OK", "LINUX_DONE")
            and clean("orphan", prefix + ".freebsd.repair")
            and clean("orphan", prefix + ".linux.repair"))
        prefix = f"rsync-open-{profile}-{version}"
        yield f"{profile.upper()} real rsync replacing/deleting open destinations", (
            contains("orphan", prefix + ".freebsd.txt", "rsync  version 3.4.1",
                     "RSYNC_OPEN_POSIX_OK", "RSYNC_OPEN_GUEST_DONE")
            and contains("orphan", prefix + ".linux.txt", "RSYNC_OPEN_VERIFY_OK", "LINUX_DONE")
            and clean("orphan", prefix + ".freebsd.repair")
            and clean("orphan", prefix + ".linux.repair"))
    for profile, physical in (("20tb", "byte=19791209451553 AG=18"),
                              ("20tib", "byte=21303038029857 AG=31")):
        yield f"V4 {profile} high-inode open BMAP retirement", check_orphan(profile, version, "high")
        prefix = f"dev149-window-{profile}-{version}"
        yield f"V4 {profile} file operations across BMAP and physical boundary", (
            contains("finalreg", prefix + "-write.txt", "WINDOW_PASS", "DONE_WINDOW")
            and contains("finalreg", prefix + "-write.map", "PHYSICAL_PASS " + physical)
            and contains("finalreg", prefix + "-linux-read.txt", "WINDOW_PASS", "LINUX_DONE")
            and clean("finalreg", prefix + "-write.repair"))
    yield "V5 open Linux-created 64/520-extent BMAP retirement", check_orphan("v5", version, "bmap")
    prefix = f"dev149-native-{version}"
    yield "V5 native 20 TiB + 32 MiB formatter and multi-AG file operations", (
        contains("finalreg", prefix + "-format.txt", "DONE_V5", "agcount=81")
        and contains("finalreg", prefix + "-write.txt", "CREATE_OK", "APPEND_OK",
                     "TRUNCATE_OK", "SPARSE_OK", "MULTI_OK", "V5_READ_PASS")
        and contains("finalreg", prefix + "-write.map", "55 payloads checked in 55 allocation groups")
        and contains("finalreg", prefix + "-linux-read.txt", "V5_READ_PASS", "LINUX_DONE")
        and contains("finalreg", prefix + "-audit.txt", "RMAP_AG_AUDIT_PASS")
        and clean("finalreg", prefix + "-format.repair")
        and clean("finalreg", prefix + "-write.repair"))
    for profile in ("20tb", "20tib", "v5"):
        prefix = f"dev147-sparse-{profile}-{version}"
        yield f"Real rsync interrupted/sparse/incremental/delete {profile}", (
            contains("sparse", prefix + "-interrupt.txt", "RSYNC_INTERRUPT_PERSIST_OK")
            and contains("sparse", prefix + "-resume.txt", "RSYNC_RESUME_OK",
                         "RSYNC_INCREMENTAL_OK", "RSYNC_SPARSE_FINAL_OK")
            and contains("sparse", prefix + "-linux-ro.txt", "RSYNC_SPARSE_CONTENTS_OK", "LINUX_DONE")
            and contains("sparse", prefix + "-linux-rw.txt", "RSYNC_SPARSE_CONTENTS_OK", "LINUX_DONE")
            and clean("sparse", prefix + "-interrupt.repair")
            and clean("sparse", prefix + "-resume.repair")
            and clean("sparse", prefix + "-linux-rw.repair")
            and (profile != "v5" or contains("sparse", prefix + "-audit.txt", "RMAP_AG_AUDIT_PASS")))
    prefix = f"dev146-{version}.img"
    yield "V5 closed BMAP retirement, large indexed directories and rsync", (
        contains("v5retire", prefix + "-write.txt", "BMAP_RSYNC_DELETE_OK",
                 "BMAP_RSYNC_COPY_UPDATE_OK", "DONE_DEV146")
        and contains("v5retire", prefix + "-linux-read.txt", "VERIFY_RETIREMENT_OK", "LINUX_DONE")
        and contains("v5retire", prefix + "-linux-rw.txt", "VERIFY_RETIREMENT_OK", "LINUX_DONE")
        and clean("v5retire", prefix + "-write.repair")
        and clean("v5retire", prefix + "-linux-rw.repair"))
    yield "V5 dense Leaf1 reclamation, indexed replacement and rsync reuse", (
        contains("v5leaf", f"partial-{version}.txt", "DONE_DEV148")
        and contains("v5leaf", f"empty-{version}.txt", "LEAF1_RSYNC_EMPTY_OK")
        and contains("v5leaf", f"reuse-{version}.txt", "LEAF1_VERIFY_REUSE_OK")
        and contains("v5leaf", f"linux-rw-{version}.txt", "LEAF1_VERIFY_REUSE_OK", "LINUX_DONE")
        and all(clean("v5leaf", f"{phase}-{version}.repair") for phase in ("partial", "empty", "reuse", "linux-rw")))

def audit(group, filename):
    path = root / group / filename
    if not path.is_file():
        return {}
    return {key: int(value) for key, value in re.findall(r"(\w+)=(\d+)", path.read_text().splitlines()[0])}


def current(version):
    prefix = f"dir2-partial-dev1410-final-{version}"
    yield "V4 exact dev14.9 directory deletion counterexample (257 unlinks)", (
        contains("finalrepro", prefix + ".freebsd.txt", "DIR2_PARTIAL_DONE")
        and contains("finalrepro", prefix + ".status", "Repair exit status: 0")
        and clean("finalrepro", prefix + ".repair"))
    for inode_size in (256, 512):
        prefix = f"dir2-{inode_size}-{version}-revised"
        partial = (contains("dir2", prefix + "-partial.txt", "DIR2_PARTIAL_OK", "DIR2_VERIFY_PARTIAL_OK",
                            "DIR2_RENAME_OK /mnt/rename-leaf-a", "DIR2_RENAME_OK /mnt/rename-node-a", "DONE_DIR2")
                   and clean("dir2", prefix + "-partial.repair"))
        yield f"V4 {inode_size}-byte inode: Leaf1, LeafN and BMAP partial deletion and replacement", partial
        seed_geometry = root / "dir2" / f"v4-{inode_size}.img-seed.geometry"
        refill_geometry = root / "dir2" / (prefix + "-refill.geometry")
        def directory_geometry(path):
            if not path.is_file():
                return ""
            return path.read_text().split("/rename-node-a\n", 1)[-1].split("/rename-node-b\n", 1)[0]
        promoted = ("magic = 0xd2ff" in directory_geometry(seed_geometry) and
                    re.search(r"data offset 8388609 .* count 2 flag 0", directory_geometry(refill_geometry)))
        yield f"V4 {inode_size}-byte inode: sparse slot reuse and root LeafN promotion", (
            partial and bool(promoted) and contains("dir2", prefix + "-refill.txt", "DIR2_REFILL_OK",
                "DIR2_VERIFY_REFILL_OK", "DONE_DIR2") and clean("dir2", prefix + "-refill.repair"))
        yield f"V4 {inode_size}-byte inode: real rsync, remount and Linux RW", (
            contains("dir2", prefix + "-rsync.txt", "rsync  version 3.4.1", "DIR2_RSYNC_OK", "DONE_DIR2")
            and all(contains("dir2", prefix + f"-linux-{mode}.txt", "DIR2_VERIFY_RSYNC_OK", "LINUX_DONE")
                    for mode in ("ro", "rw"))
            and all(clean("dir2", prefix + f"-{phase}.repair") for phase in ("rsync", "linux-rw")))
        prefix = f"double-{inode_size}-{version}"
        yield f"V4 {inode_size}-byte inode: same/cross-parent replacement of singleton pages", (
            contains("dir2", prefix + "-mutate.txt", "DIR2_DOUBLE_RENAME_OK /mnt/rename-leaf-a",
                     "DIR2_DOUBLE_RENAME_OK /mnt/rename-node-a", "DIR2_DOUBLE_VERIFY_OK", "DONE_DIR2")
            and contains("dir2", prefix + "-linux-rw.txt", "DIR2_DOUBLE_VERIFY_OK", "LINUX_DONE")
            and clean("dir2", prefix + "-mutate.repair")
            and clean("dir2", prefix + "-linux-rw.repair"))
    prefix = f"deep-{version}"
    seed = audit("deep", "deep-seed.img-seed.audit")
    tail = audit("deep", prefix + "-tail.audit")
    last = audit("deep", prefix + "-last.audit")
    first = audit("deep", prefix + "-first-merge.audit")
    for phase, description, condition in (
        ("tail", "V4 depth-two BMAP: retire last data page and XD2F summary", bool(seed and tail and
            seed["data"] - tail["data"] == 1 and seed["blocks"] - tail["blocks"] == 2 and
            contains("deep", prefix + "-tail.audit", "summaries=[0]"))),
        ("last", "V4 depth-two BMAP: merge right-edge leaf into left neighbor", bool(tail and last and
            tail["metadata"] > last["metadata"])),
        ("first-merge", "V4 BMAP: left-edge redistribution, merge and inode-root contraction", bool(last and first and
            last["metadata"] > first["metadata"] and last["depth"] > first["depth"]))):
        yield description, (condition and contains("deep", prefix + f"-{phase}.txt", "DEEP_CUT_OK",
                                                   "DEEP_VERIFY_OK", "DEEP_GUEST_DONE")
                            and clean("deep", prefix + f"-{phase}.repair"))
    yield "V4 large Linux-created DIR2: final Linux RW and complete payload check", (
        contains("deep", prefix + "-linux-rw.txt", "DEEP_VERIFY_OK", "LINUX_DONE")
        and clean("deep", prefix + "-linux-rw.repair"))
    prefix = f"refill-{version}"
    before = audit("deep", prefix + "-cut.audit")
    after = audit("deep", prefix + "-write.audit")
    yield "V4 XD2F reallocation and complete Linux RW verification", (
        bool(before and after and after["data"] == before["data"] + 1 and
             after["end"] == before["end"] + 1 and after["blocks"] >= before["blocks"] + 2)
        and contains("deep", prefix + "-write.audit", "summaries=[0, 1]")
        and contains("deep", prefix + "-write.txt", "DEEP_REFILL_OK", "DEEP_VERIFY_OK live=30615 removed=0", "DEEP_GUEST_DONE")
        and contains("deep", prefix + "-linux-rw.txt", "DEEP_VERIFY_OK live=30615 removed=0", "LINUX_DONE")
        and all(clean("deep", prefix + f"-{phase}.repair") for phase in ("cut", "write", "linux-rw")))
    for mode in ("leaf", "node"):
        prefix = f"dir2-fault-{mode}-{version}"
        yield f"V4 {mode} indexed replacement: Linux replay after durable COMMIT (diagnostic)", (
            contains("fault", prefix + ".freebsd.txt", "DIR2_COMMIT_STOP", "DIR2_FAULT_GUEST_DONE")
            and contains("fault", prefix + ".dirty.repair", "valuable metadata changes")
            and contains("fault", prefix + ".linux.txt", "Starting recovery", "DIR2_REPLAY_OK", "LINUX_DONE")
            and clean("fault", prefix + ".linux.repair")
            and bool(audit("fault", prefix + ".before.audit") and audit("fault", prefix + ".after.audit") and
                     audit("fault", prefix + ".before.audit")["data"] - audit("fault", prefix + ".after.audit")["data"] == 1))


left = dict(list(current("14.5")) + list(qualification("14.5")))
right = dict(list(current("15.2")) + list(qualification("15.2")))
print("| Scenario | FreeBSD 14.5 | FreeBSD 15.2 |")
print("|---|---|---|")
for name, first in left.items():
    print(f"| {name} | {'PASS' if first else 'NOT QUALIFIED'} | {'PASS' if right[name] else 'NOT QUALIFIED'} |")
groups = ("dir2", "deep", "fault", "finalreg", "finalrepro", "sparse", "orphan", "oldfault", "high", "bmap", "v5leaf", "v5retire")
count = sum(clean(p.parent.name, p.name) for group in groups for p in (root / group).glob("*.repair"))
dirty = sum(1 for group in groups for p in (root / group).glob("*.dirty.repair")
            if "valuable metadata changes" in p.read_text(errors="replace"))
print(f"\nClean offline repair transcripts (including fresh seeds): **{count}**. Expected dirty-log refusals: **{dirty}**.")
for group in groups:
    for p in sorted((root / group).glob("*.repair")):
        if not clean(group, p.name) and not (p.name.endswith(".dirty.repair") and contains(group, p.name, "valuable metadata changes")):
            print(f"- Unqualified repair transcript: `{group}/{p.name}`")
