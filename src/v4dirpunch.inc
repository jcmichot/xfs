/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Physical reclamation of an empty V4 directory data or free-summary
 * block. Names on other data blocks keep their logical byte addresses.
 * The inode fork, BMAP, allocator and hash/free index edits are private
 * images of one namespace transaction until v4_commit publishes them.
 */

/* Remove exactly one written block from a sorted extent array. A middle
 * cut can create one additional record, so the caller reserves one slot. */
static int
v4_cut_directory_extent(struct v4_extent *extents, unsigned *count,
    uint64_t logical, uint64_t expected_disk)
{
	for (unsigned slot = 0; slot < *count; slot++) {
		struct v4_extent original = extents[slot];
		if (logical < original.off)
			break;
		if (logical - original.off >= original.len)
			continue;
		unsigned before = logical - original.off;
		unsigned after = original.len - before - 1;
		if (original.unwritten || original.disk + before != expected_disk)
			return EIO;
		unsigned retained = (before != 0) + (after != 0);
		memmove(extents + slot + retained, extents + slot + 1,
		    (*count - slot - 1) * sizeof(*extents));
		*count = *count - 1 + retained;
		if (before) {
			extents[slot] = original;
			extents[slot++].len = before;
		}
		if (after)
			extents[slot] = (struct v4_extent){logical + 1,
			    expected_disk + 1, after, false};
		return 0;
	}
	return EIO;
}

#include "v4dirbalance.inc"

/* Punch a directory mapping and account for the complete allocation.
 * Small forks rebalance using the checked whole level-one encoder.
 * Larger trees modify one branch at a time and balance neighboring
 * pages along the actual parent paths. */
static int
v4_punch_directory_page(struct v4_tx *tx, struct v4_directory *directory,
    uint8_t *inode_bytes, unsigned logical, unsigned type, unsigned new_pages)
{
	struct node *inode = directory->inode;
	struct volume *fs = tx->fs;
	uint64_t disk;
	unsigned run;
	int error = v4_dir_mapping(directory, logical, &disk, &run);
	if (error || !disk || !logical || !new_pages)
		return error ? error : EIO;
	struct v4_tree tree = {0};
	struct v4_branch branch = {0};
	bool deep = inode->data[5] == BTREE &&
	    (be16dec(inode->data + V4_CORE) > 1 ||
	    be16dec(inode->data + V4_CORE + 2) >= V4_MAX_LEAVES ||
	    be16dec(inode->data + V4_CORE + 2) >= (inode->forklen - 4) / 16 ||
	    inode->count >= V4_MAX_RECS);
	unsigned count = deep ? V4_BMAP_CAP : inode->count;
	if (!count || count > V4_MAX_RECS)
		return EIO;
	struct v4_extent *extents = g_malloc((count + 1) * sizeof(*extents), M_WAITOK);
	if (deep) {
		error = v4_branch_read(tx, inode, inode_bytes, &branch, logical, extents);
		if (!error) {
			count = branch.old_record_count;
		}
	} else
		error = v4_decode_staged(fs, tx, inode, &tree, extents);
	if (!error)
		error = v4_cut_directory_extent(extents, &count, logical, disk);
	if (!error && deep)
		error = v4_directory_branch_cut(tx, inode, inode_bytes, &branch,
		    extents, count, (uint64_t)new_pages * BS);
	else if (!error)
		error = v4_encode(tx, &tree, inode, inode_bytes, extents, count,
		    (uint64_t)new_pages * BS);
	if (!error)
		error = v4_forget_page(tx, disk, type, true);
	if (!error)
		error = v4_space(tx, disk / fs->agsize, 1, &disk, true);
	if (!error) {
		tx->directory_mappings_changed = true;
		v4_refresh_inode(fs, inode, inode_bytes);
		directory->pages = new_pages;
	}
	g_free(extents);
	return error;
}

/* Leaf1 represents missing data blocks by 0xffff. Trim trailing holes
 * and move the backwards-growing bests array as one unit. LeafN has
 * separate summary blocks; remove a summary when its last data block
 * disappears and derive the new end from the last nonhole slot. */
static int
v4_reclaim_empty_data(struct v4_tx *tx, struct v4_directory *directory,
    uint8_t *inode_bytes, uint8_t *leaf, uint8_t *summary,
    unsigned data_block, bool node)
{
	unsigned new_pages = directory->pages;
	unsigned release_summary = 0;
	if (!data_block || data_block >= new_pages)
		return EIO;
	if (!node) {
		uint8_t *bests = leaf + BS - 4 - 2 * new_pages;
		for (unsigned slot = 0; slot < be16dec(leaf + 12); slot++) {
			unsigned address = be32dec(leaf + 20 + 8 * slot);
			if (address && address / (BS / 8) == data_block)
				return EIO;
		}
		be16enc(bests + 2 * data_block, V4_FREE_HOLE);
		while (new_pages && be16dec(bests + 2 * (new_pages - 1)) == V4_FREE_HOLE)
			new_pages--;
		if (!new_pages)
			return EIO;
		unsigned removed = directory->pages - new_pages;
		if (removed) {
			memmove(bests + 2 * removed, bests, 2 * new_pages);
			memset(bests, 0, 2 * removed);
			be32enc(leaf + BS - 4, new_pages);
		}
	} else {
		unsigned group = data_block / V4_FREE_CAP;
		unsigned slot = data_block % V4_FREE_CAP;
		unsigned valid = be32dec(summary + 8);
		unsigned used = be32dec(summary + 12);
		if (!used || slot >= valid)
			return EIO;
		be16enc(summary + 16 + 2 * slot, V4_FREE_HOLE);
		used--;
		while (valid && be16dec(summary + 16 + 2 * (valid - 1)) == V4_FREE_HOLE)
			valid--;
		if ((!valid) != (!used) || (!group && !used))
			return EIO;
		be32enc(summary + 8, valid);
		be32enc(summary + 12, used);
		if (!used)
			release_summary = V4_FREE_DB + group;
		if (data_block == directory->pages - 1) {
			new_pages = 0;
			for (unsigned index = group + 1; index-- > 0;) {
				unsigned before = tx->count;
				uint8_t *candidate = summary;
				int error;
				if (index != group) {
					uint64_t disk;
					unsigned run;
					error = v4_dir_mapping(directory, V4_FREE_DB + index,
					    &disk, &run);
					if (error)
						return error;
					if (!disk)
						continue;
					if ((error = v4_dir_page(tx, directory,
					    V4_FREE_DB + index, 0x6000, false, &candidate)))
						return error;
				}
				if ((error = v4_summary_check(directory, candidate, index)))
					return error;
				unsigned slots = be32dec(candidate + 8);
				while (slots &&
				    be16dec(candidate + 16 + 2 * (slots - 1)) == V4_FREE_HOLE)
					slots--;
				if (slots)
					new_pages = index * V4_FREE_CAP + slots;
				while (tx->count > before)
					v4_sp_drop_read(tx, before);
				if (new_pages)
					break;
			}
			if (!new_pages)
				return EIO;
		}
	}
	int error = v4_punch_directory_page(tx, directory, inode_bytes, data_block,
	    0x5800, new_pages);
	if (!error && release_summary)
		error = v4_punch_directory_page(tx, directory, inode_bytes,
		    release_summary, 0x6000, new_pages);
	return error;
}
