#!/usr/bin/env python3
"""Independent DIR3 hash-tree, sibling-chain and data-address audit.

For the V5 wide fixture, select deletions that must merge two leaves
belonging to different parents. Input and output manifests are regular
files; this program never modifies an XFS image.
"""
import argparse
import importlib.util
import json
from pathlib import Path
import re
import sys

sys.dont_write_bytecode = True

BASE = Path(__file__).resolve().parent / "audit-dir3.py"
spec = importlib.util.spec_from_file_location("dir2", BASE)
dir2 = importlib.util.module_from_spec(spec)
spec.loader.exec_module(dir2)
BS, ROOT = dir2.BLOCK_SIZE, dir2.DA_ROOT
CAPACITY = (BS - 64) // 8
LEAF1, LEAFN, NODE = 0x3DF1, 0x3DFF, 0x3EBE
u16, u32, u64 = dir2.u16, dir2.u32, dir2.u64


def name_hash(name):
    value = 0
    for byte in name:
        value = (((value << 7) | (value >> 25)) & 0xFFFFFFFF) ^ byte
    return value


class Index:
    """Check all reachable pages, not only the path selected for deletion."""

    def __init__(self, path, name):
        self.directory = dir2.Directory(path, name)
        self.names = {}
        self.hashes = {}
        self.pages = {}
        self.levels = {}
        self.read_names()
        directory = self.directory
        if not directory.indexes:
            # The fixture currently exercises Leaf1 and larger formats.
            assert len(directory.data) == 1
            page = directory.block(directory.data[0])
            assert page[:4] == b"XDB3"
            count = u32(page, BS - 8)
            self.depth = -1
            self.root_magic = "XDB3"
            self.leaf_entries(page, BS - 8 - count * 8, count, u32(page, BS - 4))
        else:
            assert ROOT in directory.indexes
            root = directory.block(directory.indexes[ROOT])
            magic = u16(root, 8)
            self.depth = u16(root, 58) if magic == NODE else 0
            self.root_magic = f"0x{magic:04x}"
            self.walk(ROOT, self.depth, None)
            assert set(directory.indexes) == set(self.pages), "unreachable DA page"
            for level, order in self.levels.items():
                for slot, block in enumerate(order):
                    page = self.pages[block]
                    assert page["left"] == (order[slot - 1] if slot else 0)
                    assert page["right"] == (order[slot + 1] if slot + 1 < len(order) else 0)
                    if slot:
                        assert self.pages[order[slot - 1]]["high"] <= page["low"]
        assert self.hashes == {address: name_hash(name) for address, name in self.names.items()}
        assert len(set(self.names.values())) == len(self.names)

    def read_names(self):
        for logical, disk in self.directory.data.items():
            page = self.directory.block(disk)
            if page[:4] == b"XDB3":
                assert logical == 0
                end = BS - 8 - 8 * u32(page, BS - 8)
            else:
                assert page[:4] == b"XDD3"
                end = BS
            offset = 64
            while offset < end:
                if u16(page, offset) == 0xFFFF:
                    length = u16(page, offset + 2)
                else:
                    name_length = page[offset + 8]
                    name = page[offset + 9:offset + 9 + name_length]
                    assert name_length and len(name) == name_length
                    address = logical * (BS // 8) + offset // 8
                    assert address not in self.names and u64(page, offset) != 0
                    self.names[address] = name
                    length = (11 + self.directory.ftype + name_length + 7) & ~7
                assert length >= 8 and offset + length <= end
                assert u16(page, offset + length - 2) == offset
                offset += length
            assert offset == end

    def leaf_entries(self, page, offset, count, stale):
        addresses = []
        last_hash = -1
        for slot in range(count):
            key, address = u32(page, offset + 8 * slot), u32(page, offset + 8 * slot + 4)
            assert key >= last_hash
            last_hash = key
            if address:
                assert address not in self.hashes
                self.hashes[address] = key
                addresses.append(address)
        assert count - len(addresses) == stale
        return addresses

    def walk(self, logical, level, parent):
        directory = self.directory
        assert logical not in self.pages and logical in directory.indexes
        page = directory.block(directory.indexes[logical])
        magic, count, field = u16(page, 8), u16(page, 56), u16(page, 58)
        assert 0 < count <= CAPACITY
        keys = [u32(page, 64 + 8 * slot) for slot in range(count)]
        assert keys == sorted(keys)
        self.levels.setdefault(level, []).append(logical)
        state = dict(parent=parent, level=level, disk=directory.indexes[logical],
                     left=u32(page, 4), right=u32(page, 0), count=count,
                     low=keys[0], high=keys[-1])
        self.pages[logical] = state
        if level:
            assert magic == NODE and field == level
            for slot, expected in enumerate(keys):
                child = u32(page, 68 + 8 * slot)
                assert self.walk(child, level - 1, logical) == expected
        else:
            assert magic == LEAFN or (logical == ROOT and magic == LEAF1)
            addresses = self.leaf_entries(page, 64, count, field)
            state["live"] = len(addresses)
            state["addresses"] = addresses
        return keys[-1]

    def report(self):
        self.directory.report()
        print(f"DA_AUDIT depth={self.depth} root={self.root_magic} "
              f"entries={len(self.names)} index_pages={len(self.pages)} "
              f"levels={[(level, len(order)) for level, order in sorted(self.levels.items())]}")
        for level in sorted(self.levels):
            if level:
                print(f"DA_INTERNAL level={level} nodes=" +
                      repr([(logical, self.pages[logical]["count"])
                            for logical in self.levels[level]]))

    def select_cross(self):
        assert self.depth >= 2
        candidates = []
        leaves = self.levels[0]
        for position, logical in enumerate(leaves):
            current = self.pages[logical]
            if any(self.names[address] in (b".", b"..") for address in current["addresses"]):
                continue
            neighbors = [(side, self.pages[neighbor])
                         for side, neighbor in ((0, current["left"]), (1, current["right"]))
                         if neighbor]
            if not neighbors:
                continue
            # The implementation prefers the smaller live sibling, then
            # the left one on a tie. Pick the exact cut at the first
            # merge threshold so the survivor cannot be deleted later.
            side, peer = min(neighbors, key=lambda pair: (pair[1]["live"], pair[0]))
            if peer["parent"] == current["parent"]:
                continue
            survivor = current["left"] if side == 0 else current["right"]
            retained = max(0, min(CAPACITY // 2, CAPACITY * 3 // 4 - peer["live"]))
            remove = max(1, current["live"] - retained)
            if remove > current["live"]:
                continue
            candidates.append((remove, position, logical, survivor))
        if not candidates:
            raise RuntimeError("no deterministic cross-parent merge candidate")
        remove, _, logical, survivor = min(candidates)
        selected = self.pages[logical]
        peer = self.pages[survivor]
        targets = []
        for address in selected["addresses"][:remove]:
            match = re.fullmatch(rb"wide-(\d{6})-[0-9a-f]{8}", self.names[address])
            assert match
            targets.append(int(match[1]))
        assert len(set(targets)) == remove
        info = dict(selected=logical, selected_parent=selected["parent"],
                    selected_disk=selected["disk"], selected_live=selected["live"],
                    survivor=survivor, survivor_parent=peer["parent"],
                    survivor_disk=peer["disk"], survivor_live=peer["live"],
                    total_entries=len(self.names), removed=remove, initial_pages=len(self.pages))
        print("DA_CROSS_SELECTION", json.dumps(info, sort_keys=True))
        return sorted(targets), info

    def select_cross_live(self, right=False):
        # Exercise the opposite direction from the empty-leaf test:
        # the first leaf of the right parent moves live entries into
        # the last leaf of the left parent. Its high key must increase.
        assert self.depth >= 2
        order = self.levels[0]
        for position in range(1, len(order) - 1):
            logical, survivor = order[position], order[position + (1 if right else -1)]
            current, peer = self.pages[logical], self.pages[survivor]
            if current["parent"] == peer["parent"]:
                continue
            outer_live = self.pages[order[position + (-1 if right else 1)]]["live"]
            peer_residual = min(280, outer_live - 1)
            if peer_residual <= CAPACITY // 2 or min(current["live"], peer["live"]) <= peer_residual:
                continue
            current_names = self.wide_targets([logical])
            peer_names = self.wide_targets([survivor])
            current_residual = CAPACITY * 3 // 4 - peer_residual
            trim_peer = peer_names[:peer["live"] - peer_residual]
            trim_current = current_names[:current["live"] - current_residual - 1] + current_names[-1:]
            # The guest cuts in numeric order. Force the final deletion
            # to be in the selected leaf, not in its (non-underfull)
            # receiving peer.
            if max(trim_current) <= max(trim_peer):
                continue
            targets = sorted(trim_current + trim_peer)
            assert len(set(targets)) == len(targets)
            info = dict(selected=logical, selected_parent=current["parent"],
                        selected_disk=current["disk"], selected_live=current["live"],
                        survivor=survivor, survivor_parent=peer["parent"],
                        survivor_disk=peer["disk"], survivor_live=peer["live"],
                        total_entries=len(self.names), removed=len(targets),
                        initial_pages=len(self.pages), moved_live=current_residual,
                        survivor_initial_high=peer["high"],
                        survivor_initial_low=peer["low"], direction="right" if right else "left")
            print("DA_CROSS_LIVE_SELECTION", json.dumps(info, sort_keys=True))
            return targets, info
        raise RuntimeError("no deterministic cross-parent live merge candidate")

    def wide_targets(self, leaves):
        targets = []
        for logical in leaves:
            for address in self.pages[logical]["addresses"]:
                name = self.names[address]
                if name in (b".", b".."):
                    raise ValueError("selected leaf contains a dot name")
                match = re.fullmatch(rb"wide-(\d{6})-[0-9a-f]{8}", name)
                assert match
                targets.append(int(match[1]))
        assert len(set(targets)) == len(targets)
        return sorted(targets)

    def select_compact(self, count):
        # Remove balanced contiguous ranges from both parents with Linux.
        # Leave enough leaves above the join threshold to keep both
        # internal nodes allocated for the prospective FreeBSD exercise.
        assert self.depth == 2 and len(self.levels[1]) == 2 and count % 2 == 0
        selected = []
        for parent in self.levels[1]:
            children = [logical for logical in self.levels[0]
                        if self.pages[logical]["parent"] == parent]
            first = (len(children) - count // 2) // 2
            assert first > 0
            eligible = [logical for logical in children[first:]
                        if all(self.names[a] not in (b".", b"..")
                               for a in self.pages[logical]["addresses"])]
            assert len(eligible) >= count // 2
            selected.extend(eligible[:count // 2])
        targets = self.wide_targets(selected)
        info = dict(selected_leaves=len(selected), removed=len(targets),
                    total_entries=len(self.names), initial_pages=len(self.pages))
        print("DA_LINUX_COMPACT_SELECTION", json.dumps(info, sort_keys=True))
        return targets, info

    def select_recursive(self, prepare=False):
        # The Linux-prepared parent counts must still be above the
        # 75% merge threshold. Delete whole leaves from one internal
        # node, leaving its sibling and the fixed root allocated.
        assert self.depth == 2 and len(self.levels[1]) == 2
        parents = sorted(self.levels[1], key=lambda p: self.pages[p]["count"])
        current, peer = parents
        count = self.pages[current]["count"] + self.pages[peer]["count"]
        required = count - CAPACITY * 3 // 4
        assert 0 < required < self.pages[current]["count"]
        children = [logical for logical in self.levels[0]
                    if self.pages[logical]["parent"] == current]
        # Choose isolated leaves with few names, away from either
        # parent boundary. This makes the selected parent underfull
        # while avoiding removal of its neighbor's boundary leaves.
        # Avoid the existing minimum-fill boundary of earlier BMAP
        # leaves. Select from the last leaf, leaving sufficient records
        # for the metadata retirement itself.
        last_mapping = self.directory.leaves[-1]
        eligible = sorted((self.pages[l]["live"], l) for l in children[1:-1]
                          if l > last_mapping["key"] and
                          all(self.names[a] not in (b".", b"..")
                              for a in self.pages[l]["addresses"]))
        limit = required - 1 if prepare else required + 8
        assert limit > 0 and (last_mapping["count"] - limit >
                              dir2.MIN_BMAP_RECORDS)
        selected = []
        for _, logical in eligible:
            position = children.index(logical)
            if any(abs(position - children.index(other)) <= 1 for other in selected):
                continue
            selected.append(logical)
            if len(selected) == limit:
                break
        assert len(selected) == limit
        targets = self.wide_targets(selected)
        info = dict(selected_parent=current, survivor_parent=peer,
                    initial_leaves=count, planned_leaf_removals=len(selected),
                    removed=len(targets), total_entries=len(self.names))
        print("DA_RECURSIVE_SELECTION", json.dumps(info, sort_keys=True))
        return targets, info

    def select_recursive_fault(self):
        # The Linux-prepared structure is precisely one leaf above
        # the recursive threshold. Make the last selected unlink
        # responsible for both merges and the fixed-root contraction.
        assert self.depth == 2 and len(self.levels[1]) == 2
        assert len(self.levels[0]) == CAPACITY * 3 // 4 + 1
        candidates = []
        order = self.levels[0]
        for position, logical in enumerate(order):
            current = self.pages[logical]
            parent = current["parent"]
            if self.pages[parent]["count"] > CAPACITY // 2:
                continue
            if any(self.names[a] in (b".", b"..") for a in current["addresses"]):
                continue
            neighbors = [(side, self.pages[neighbor]) for side, neighbor in
                         ((0, current["left"]), (1, current["right"])) if neighbor]
            side, peer = min(neighbors, key=lambda pair: (pair[1]["live"], pair[0]))
            if peer["parent"] != parent:
                continue
            retain = max(0, min(CAPACITY // 2, CAPACITY * 3 // 4 - peer["live"]))
            remove = max(1, current["live"] - retain)
            if remove <= current["live"]:
                candidates.append((remove, position, logical))
        remove, _, logical = min(candidates)
        selected = self.pages[logical]
        targets = self.wide_targets([logical])[:remove]
        # wide_targets is sorted, so the diagnostic probe can choose
        # the last numeric entry without needing an on-disk address.
        parent = selected["parent"]
        peer_parent = next(p for p in self.levels[1] if p != parent)
        info = dict(selected_parent=parent, survivor_parent=peer_parent,
                    initial_leaves=len(self.levels[0]), planned_leaf_removals=1,
                    removed=len(targets), total_entries=len(self.names))
        print("DA_RECURSIVE_FAULT_SELECTION", json.dumps(info, sort_keys=True))
        return targets, info

    def verify_recursive(self, info):
        assert len(self.names) == info["total_entries"] - info["removed"]
        assert self.depth == 1 and self.root_magic == "0x3ebe"
        assert info["selected_parent"] not in self.pages
        assert info["survivor_parent"] not in self.pages
        assert len(self.levels[0]) <= CAPACITY * 3 // 4
        print("DA_RECURSIVE_VERIFIED", json.dumps(dict(
            initial_leaves=info["initial_leaves"], final_leaves=len(self.levels[0]),
            retired_internal=[info["selected_parent"], info["survivor_parent"]]), sort_keys=True))

    def select_root_collapse(self):
        assert self.depth == 1 and len(self.levels[0]) == 2
        leaves = self.levels[0]
        candidates = []
        for logical, other in (leaves, leaves[::-1]):
            selected, peer = self.pages[logical], self.pages[other]
            retained = max(0, min(CAPACITY // 2, CAPACITY * 3 // 4 - peer["live"]))
            remove = max(1, selected["live"] - retained)
            addresses = [address for address in selected["addresses"]
                         if self.names[address] not in (b".", b"..")]
            if remove <= len(addresses):
                candidates.append((remove, logical, other, addresses))
        remove, logical, other, addresses = min(candidates)
        targets = []
        for address in addresses[:remove]:
            match = re.fullmatch(rb"wide-(\d{6})-[0-9a-f]{8}", self.names[address])
            assert match
            targets.append(int(match[1]))
        info = dict(selected=logical, survivor=other, removed=remove,
                    total_entries=len(self.names), initial_pages=len(self.pages))
        print("DA_ROOT_SELECTION", json.dumps(info, sort_keys=True))
        return sorted(targets), info

    def verify_root_collapse(self, info):
        assert len(self.names) == info["total_entries"] - info["removed"]
        assert self.depth == 0 and self.root_magic == "0x3df1"
        assert set(self.pages) == {ROOT}
        assert not self.directory.summaries
        assert info["selected"] not in self.pages and info["survivor"] not in self.pages
        print("DA_ROOT_COLLAPSE_VERIFIED node_and_leaf_pages_retired=2 summaries_retired=1")

    def verify_cross(self, info):
        assert len(self.names) == info["total_entries"] - info["removed"]
        assert info["selected"] not in self.pages
        peer = self.pages[info["survivor"]]
        assert peer["disk"] == info["survivor_disk"]
        assert peer["live"] == info["selected_live"] + info["survivor_live"] - info["removed"]
        assert len(self.pages) < info["initial_pages"]
        if "moved_live" in info:
            if info.get("direction") == "right":
                assert peer["low"] < info["survivor_initial_low"]
                print("DA_CROSS_LIVE_VERIFIED", info["moved_live"], "live entries transferred; surviving low key decreased")
            else:
                assert peer["high"] > info["survivor_initial_high"]
                print("DA_CROSS_LIVE_VERIFIED", info["moved_live"], "live entries transferred; surviving high key increased")
        print("DA_CROSS_VERIFIED", json.dumps(dict(
            retired_logical=info["selected"], retired_disk=info["selected_disk"],
            survivor=info["survivor"], survivor_parent=peer["parent"],
            surviving_records=peer["live"], pages=len(self.pages)), sort_keys=True))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image")
    parser.add_argument("--path", default="/wide")
    parser.add_argument("--select-cross", action="store_true")
    parser.add_argument("--select-root-collapse", action="store_true")
    parser.add_argument("--select-cross-live", action="store_true")
    parser.add_argument("--select-cross-right", action="store_true")
    parser.add_argument("--verify-root-collapse")
    parser.add_argument("--select-compact", type=int)
    parser.add_argument("--select-recursive", action="store_true")
    parser.add_argument("--verify-recursive")
    parser.add_argument("--select-recursive-prepare", action="store_true")
    parser.add_argument("--select-recursive-fault", action="store_true")
    parser.add_argument("--targets")
    parser.add_argument("--selection")
    parser.add_argument("--verify-cross")
    args = parser.parse_args()
    index = Index(args.image, args.path)
    index.report()
    if args.select_cross or args.select_root_collapse or args.select_compact or args.select_recursive or args.select_cross_live or args.select_cross_right or args.select_recursive_prepare or args.select_recursive_fault:
        assert args.targets and args.selection
        if args.select_cross:
            targets, info = index.select_cross()
        elif args.select_cross_live or args.select_cross_right:
            targets, info = index.select_cross_live(args.select_cross_right)
        elif args.select_root_collapse:
            targets, info = index.select_root_collapse()
        elif args.select_compact:
            targets, info = index.select_compact(args.select_compact)
        elif args.select_recursive_fault:
            targets, info = index.select_recursive_fault()
        else:
            targets, info = index.select_recursive(args.select_recursive_prepare)
        with open(args.targets, "x", encoding="ascii") as output:
            for target in targets:
                print(target, file=output)
        with open(args.selection, "x", encoding="ascii") as output:
            json.dump(info, output, indent=2)
            output.write("\n")
    if args.verify_root_collapse:
        index.verify_root_collapse(json.loads(Path(args.verify_root_collapse).read_text()))
    if args.verify_recursive:
        index.verify_recursive(json.loads(Path(args.verify_recursive).read_text()))
    if args.verify_cross:
        index.verify_cross(json.loads(Path(args.verify_cross).read_text()))


if __name__ == "__main__":
    main()
