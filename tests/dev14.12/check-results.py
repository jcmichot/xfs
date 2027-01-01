#!/usr/bin/env python3
"""Qualify only scenarios with all required current-run evidence.

A missing phase, failed structural check or dirty unexpected repair
transcript is not qualified. Diagnostic builds and preliminary V4-only
results are reported separately from the packaged normal modules.
"""
from pathlib import Path
import re
import sys

RESULTS = Path(sys.argv[1])


def has(group, filename, *markers):
    path = RESULTS / group / filename
    return path.is_file() and all(
        marker in path.read_text(errors="replace") for marker in markers
    )


def clean_text(text):
    return (
        "Phase 7 - verify link counts" in text
        and "No modify flag set, skipping filesystem flush and exiting." in text
        and not re.search(
            r"valuable metadata changes|should be merged|would clear|would reset|"
            r"would junk|would rebuild|corrupt",
            text, re.I,
        )
    )


def clean(group, filename):
    path = RESULTS / group / filename
    return path.is_file() and clean_text(path.read_text(errors="replace"))


def da(group, stem, marker, audit_name="verified"):
    return (
        has(group, stem + "-cut.txt", "DA_CUT_OK", "DA_VERIFY_OK", "DA_GUEST_DONE")
        and clean(group, stem + "-cut.repair")
        and has(group, stem + "-" + audit_name + ".audit", marker)
        and has(group, stem + "-linux-rw.txt", "DA_VERIFY_OK", "LINUX_DONE")
        and clean(group, stem + "-linux-rw.repair")
        and has(group, stem + "-linux-" + audit_name + ".audit", marker)
    )


def fault(version, mode):
    stem = f"cross-{version}-{mode}"
    stop = ("layout COMMIT durable, stopping before home writes" if mode == "fault"
            else "stopped after 5 directory home writes before allocator checkpoint")
    return (
        has("fault", stem + "-stop.txt", "DA_FAULT_UNLINK_OK", "DA_GUEST_DONE", stop)
        and has("fault", stem + "-stop.dirty-repair", "valuable metadata changes")
        and has("fault", stem + "-linux-rw.txt", "Starting recovery",
                "DA_VERIFY_OK entries=279559 removed=441", "LINUX_DONE")
        and clean("fault", stem + "-linux-rw.repair")
        and has("fault", stem + "-replayed.audit", "DA_CROSS_LIVE_VERIFIED")
    )


def shrink(group, stem, each_linux=False):
    for phase in ("block", "local", "grow", "empty"):
        name = f"{stem}-{phase}"
        if not (has(group, name + ".txt", "SHRINK_PHASE_OK " + phase,
                    "SHRINK_PHASE_OK verify-" + phase, "SHRINK_GUEST_DONE")
                and clean(group, name + ".repair")):
            return False
        if each_linux and not (
            has(group, name + "-linux.txt", "SHRINK_PHASE_OK verify-" + phase, "LINUX_DONE")
            and clean(group, name + "-linux.repair")
        ):
            return False
    if not each_linux and not (
        has(group, stem + "-linux-rw.txt", "SHRINK_PHASE_OK verify-empty", "LINUX_DONE")
        and clean(group, stem + "-linux-rw.repair")
    ):
        return False
    return (
        has(group, stem + "-block.geometry", "core.format = 2 (extents)",
            "core.nblocks = 1")
        and has(group, stem + "-local.geometry", "core.format = 1 (local)",
                "core.nblocks = 0")
        and has(group, stem + "-empty.geometry", "core.format = 1 (local)",
                "core.nblocks = 0")
    )


def high(version, profile):
    stem = f"dev149-window-{profile}-{version}"
    physical = ("byte=19791209451553 AG=18" if profile == "20tb"
                else "byte=21303038029857 AG=31")
    return (
        has("regression", stem + "-write.txt", "WINDOW_PASS", "DONE_WINDOW")
        and has("regression", stem + "-write.map", "PHYSICAL_PASS " + physical)
        and clean("regression", stem + "-write.repair")
        and has("regression", stem + "-linux-read.txt", "WINDOW_PASS", "LINUX_DONE")
    )


def native(version):
    stem = f"dev149-native-{version}"
    return (
        has("regression", stem + "-format.txt", "DONE_V5", "agcount=81")
        and has("regression", stem + "-write.txt", "CREATE_OK", "APPEND_OK",
                "TRUNCATE_OK", "SPARSE_OK", "MULTI_OK", "V5_READ_PASS")
        and has("regression", stem + "-write.map", "55 payloads checked in 55 allocation groups")
        and has("regression", stem + "-linux-read.txt", "V5_READ_PASS", "LINUX_DONE")
        and has("regression", stem + "-audit.txt", "RMAP_AG_AUDIT_PASS")
        and clean("regression", stem + "-format.repair")
        and clean("regression", stem + "-write.repair")
    )


def sparse(version, profile):
    stem = f"dev147-sparse-{profile}-{version}"
    return (
        has("regression", stem + "-interrupt.txt", "RSYNC_INTERRUPT_PERSIST_OK")
        and has("regression", stem + "-resume.txt", "rsync  version 3.4.1",
                "RSYNC_RESUME_OK", "RSYNC_INCREMENTAL_OK", "RSYNC_SPARSE_FINAL_OK")
        and has("regression", stem + "-linux-ro.txt", "RSYNC_SPARSE_CONTENTS_OK", "LINUX_DONE")
        and has("regression", stem + "-linux-rw.txt", "RSYNC_SPARSE_CONTENTS_OK", "LINUX_DONE")
        and all(clean("regression", stem + "-" + phase + ".repair")
                for phase in ("interrupt", "resume", "linux-rw"))
        and (profile != "v5" or has("regression", stem + "-audit.txt", "RMAP_AG_AUDIT_PASS"))
    )


def current(version):
    yield "V4 small Leaf1/block/shortform, regrowth and final empty", shrink(
        "shrink", f"final-v4-{'256' if version == '14.5' else '512'}-{version}")
    yield "V5 cross-parent live leaf merge, left", da(
        "da5", f"final-cross-live-{version}", "DA_CROSS_LIVE_VERIFIED")
    yield "V5 cross-parent live leaf merge, right", da(
        "da5", f"final-cross-right-{version}", "DA_CROSS_LIVE_VERIFIED")
    yield "V5 recursive join, 390 to 370 leaves; both old parents retired", da(
        "da5", f"recursive2-{version}", "DA_RECURSIVE_VERIFIED")
    yield "V5 dense root contraction to Leaf1, including summary", da(
        "da5small", f"final-root-{version}", "DA_ROOT_COLLAPSE_VERIFIED")
    for profile in ("20tb", "20tib"):
        yield f"V4 {profile}: physical final AG, high inode, BMAP-boundary writes", high(version, profile)
    yield "V5 native 20 TiB + 32 MiB, 55-AG file operations", native(version)
    for profile in ("20tb", "20tib", "v5"):
        yield f"Real rsync 3.4.1 interrupted/sparse/incremental/delete {profile}", sparse(version, profile)


def table(title, entries):
    print(f"\n### {title}\n")
    print("| Scenario | FreeBSD 14.5 | FreeBSD 15.2 |")
    print("|---|:---:|:---:|")
    versions = [dict(entries(version)) for version in ("14.5", "15.2")]
    assert versions[0].keys() == versions[1].keys()
    count = [0, 0]
    for label in versions[0]:
        statuses = []
        for i, version in enumerate(versions):
            result = version[label]
            count[i] += bool(result)
            statuses.append("PASS" if result else "NOT QUALIFIED")
        print(f"| {label} | {statuses[0]} | {statuses[1]} |")
    print(f"\nComplete scenarios: {count[0]}/{len(versions[0])} and {count[1]}/{len(versions[1])}.")


def preliminary(version):
    for profile in ("20tb", "20tib"):
        yield f"V4 {profile}: full format-shrink cycle (before V5-only capacity change)", shrink(
            "shrinklarge", f"{profile}-{version}", True)


def diagnostics(version):
    yield "Cross-parent DA join: Linux replay after durable COMMIT", fault(version, "fault")
    yield "Cross-parent DA join: Linux replay after five partial home writes", fault(version, "fault-partial")


table("Packaged normal modules", current)
table("Earlier normal modules in this development (identical V4 edits)", preliminary)
table("Explicit diagnostic modules, not distributed as normal modules", diagnostics)
print("\n### Host-only capacity boundary")
print("PASS" if has("build", "space-capacity.txt", "SPACE_CAPACITY_PASS 505 records")
      else "NOT QUALIFIED")
print("\n### Offline checks retained in this run")
clean_count, dirty_count, other = 0, 0, []
for p in sorted(RESULTS.rglob("*")):
    if p.is_file() and p.name.endswith((".repair", ".dirty-repair", ".repair.exploratory")):
        contents = p.read_text(errors="replace")
        if clean_text(contents):
            clean_count += 1
        elif "valuable metadata changes" in contents:
            dirty_count += 1
        else:
            other.append(str(p.relative_to(RESULTS)))
print(f"{clean_count} clean transcripts, {dirty_count} deliberately dirty pre-replay transcripts, "
      f"{len(other)} other/non-clean transcripts (including exploratory runs).")
for path in other:
    print(f"- Exploratory/unqualified: `{path}`")
