from pathlib import Path
import sys
import re
root=Path(sys.argv[1])
def contains(name, *markers):
    p=root/name
    if not p.is_file():
        return False
    s=p.read_text(errors="replace")
    return all(marker in s for marker in markers)
def clean(name):
    p=root/name
    if not p.is_file():
        return False
    s=p.read_text(errors="replace")
    return ("Phase 7 - verify link counts" in s and
            "No modify flag set, skipping filesystem flush and exiting." in s and
            not re.search(r"valuable metadata changes|should be merged|would clear|would reset|corrupt", s, re.I))
def qualification(version):
    yield "RMAP reuse and Linux RW", (
        contains(f"final-v5-reuse-{version}-write.txt", "DONE_DEV145", "V5_RSYNC_STALE_REUSE_OK", "V5_MOVE_CONTENTS_OK 7135")
        and contains(f"final-v5-reuse-{version}-linux-ro.txt", "V5_RETIRE_CONTENTS_OK", "LINUX_DONE")
        and contains(f"final-v5-reuse-{version}-linux-rw.txt", "V5_RETIRE_CONTENTS_OK", "LINUX_DONE")
        and contains(f"final-v5-reuse-{version}-audit.txt", "RMAP_AG_AUDIT_PASS")
        and contains(f"final-v5-reuse-{version}-linux-audit.txt", "RMAP_AG_AUDIT_PASS")
        and contains(f"final-v5-reuse-{version}-counts.txt", "COUNTERS_OK")
        and clean(f"final-v5-reuse-{version}-write.repair")
        and clean(f"final-v5-reuse-{version}-linux-rw.repair"))
    yield "Diagnostic Linux recovery", (
        contains(f"fault-{version}/fault-v5dynamic-{version}.freebsd.raw", "NAMESPACE_COMMIT_STOP", "DONE_FAULT")
        and contains(f"fault-{version}/fault-v5dynamic-{version}.dirty.repair", "valuable metadata changes")
        and contains(f"fault-{version}/fault-v5dynamic-{version}.linux.raw", "Starting recovery", "DYNAMIC_ROOT_REPLAY_OK 6500", "LINUX_DONE")
        and contains(f"fault-{version}/rmap-audit.txt", "RMAP_AG_AUDIT_PASS")
        and clean(f"fault-{version}/fault-v5dynamic-{version}.clean.repair"))
    for profile in ("20tb","20tib","v5"):
        folder=f"dev147-sparse-{profile}-{version}"
        yield f"rsync partial, sparse, incremental ({profile})", (
            contains(folder+"-interrupt.txt", "RSYNC_INTERRUPT_PERSIST_OK", "partial=1")
            and contains(folder+"-resume.txt", "RSYNC_RESUME_OK", "RSYNC_INCREMENTAL_OK", "RSYNC_SPARSE_FINAL_OK", "bytes=71303425")
            and contains(folder+"-linux-ro.txt", "RSYNC_SPARSE_CONTENTS_OK changed=1", "LINUX_DONE")
            and contains(folder+"-linux-rw.txt", "RSYNC_SPARSE_CONTENTS_OK changed=1", "LINUX_DONE")
            and clean(folder+"-interrupt.repair")
            and clean(folder+"-resume.repair")
            and clean(folder+"-linux-rw.repair")
            and (profile != "v5" or contains(folder+"-audit.txt", "RMAP_AG_AUDIT_PASS")))
    for profile, physical in (("20tb","byte=19791209451553 AG=18"),("20tib","byte=21303038029857 AG=31")):
        folder=f"final-window-{profile}-{version}"
        yield f"V4 physical last-AG / boundary writes ({profile})", (
            contains(folder+"-write.txt", "DONE_WINDOW", "WINDOW_PASS")
            and contains(folder+"-write.map", "PHYSICAL_PASS "+physical)
            and contains(folder+"-linux-read.txt", "WINDOW_PASS", "LINUX_DONE")
            and clean(folder+"-write.repair"))
    folder=f"final-native-{version}"
    yield "Native V5 20 TiB + 32 MiB, payloads in 55 of 81 AGs", (
        contains(folder+"-format.txt", "DONE_V5", "agcount=81")
        and contains(folder+"-write.txt", "CREATE_OK", "APPEND_OK", "TRUNCATE_OK", "SPARSE_OK", "MULTI_OK", "V5_READ_PASS")
        and contains(folder+"-write.map", "55 payloads checked in 55 allocation groups")
        and contains(folder+"-linux-read.txt", "V5_READ_PASS", "LINUX_DONE")
        and contains(folder+"-audit.txt", "RMAP_AG_AUDIT_PASS")
        and clean(folder+"-format.repair")
        and clean(folder+"-write.repair"))
    folder=f"final-bmap-retirement-{version}"
    yield "BMAP retirement and rsync (dev14.6 repeat)", (
        contains(folder+"-write.txt", "BMAP_RSYNC_DELETE_OK", "BMAP_RSYNC_COPY_UPDATE_OK", "DONE_DEV146")
        and contains(folder+"-audit.txt", "RMAP_AG_AUDIT_PASS")
        and contains(folder+"-linux-ro.txt", "VERIFY_RETIREMENT_OK", "LINUX_DONE")
        and contains(folder+"-linux-rw.txt", "VERIFY_RETIREMENT_OK", "LINUX_DONE")
        and clean(folder+"-write.repair")
        and clean(folder+"-linux-rw.repair"))
    for profile in ("v4", "v5"):
        folder=f"open-unlink-{profile}-{version}"
        yield f"Open unlink guard + Linux POSIX ({profile})", (
            contains(folder+".freebsd.txt", "OPEN_UNLINK_GUARD_OK", "OPEN_UNLINK_GUEST_DONE")
            and contains(folder+".linux.txt", "OPEN_UNLINK_POSIX_OK", "LINUX_DONE")
            and clean(folder+".freebsd.repair")
            and clean(folder+".linux.repair"))
left=dict(qualification("14.5"))
right=dict(qualification("15.2"))
print("| Scenario | FreeBSD 14.5 | FreeBSD 15.2 |")
print("|---|---|---|")
for name, first in left.items():
    print(f"| {name} | {'PASS' if first else 'NOT QUALIFIED'} | {'PASS' if right[name] else 'NOT QUALIFIED'} |")
