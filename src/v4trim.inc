/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Right-edge V4 BMAP truncation. One bounded transaction edits a suffix
 * of the rightmost leaf. The left neighbour is located through the
 * parent tree, not trusted solely on the strength of a sibling pointer.
 * Merge or redistribute underfull pages and retire metadata bottom-up.
 * No retired BMAP buffer is written back as a live metadata block.
 */
#define V4_TRIM_BATCH 32
#define V4_TRIM_RETIRED (2 * V4_BMAP_MAX_DEPTH + 1)

struct v4_trim_retired {
	uint64_t pointers[V4_TRIM_RETIRED];
	unsigned count;
};

static int
v4_trim_retire(struct v4_trim_retired *retired, uint64_t pointer)
{
	if (pointer == UINT64_MAX || retired->count == V4_TRIM_RETIRED)
		return EIO;
	for (unsigned index = 0; index < retired->count; index++)
		if (retired->pointers[index] == pointer)
			return EIO;
	retired->pointers[retired->count++] = pointer;
	return 0;
}

/* The retiring page was staged by the BMAP editor. Drop it before
 * returning the block, since the free-space editor may reuse the block
 * as allocator metadata during this same transaction. */
static int
v4_trim_release_pages(struct v4_tx *tx, struct v4_trim_retired *retired)
{
	struct volume *fs = tx->fs;
	for (unsigned index = 0; index < retired->count; index++) {
		uint64_t physical_block;
		if (physical(fs, retired->pointers[index], &physical_block) ||
		    !v4_range(fs, physical_block, 1))
			return EIO;
		unsigned slot = 0;
		while (slot < tx->count && tx->item[slot].sector != physical_block * 8)
			slot++;
		if (slot == tx->count || tx->item[slot].type != 0x2000 ||
		    be32dec(tx->item[slot].data) != 0x424d4150)
			return EIO;
		g_free(tx->item[slot].data);
		memmove(tx->item + slot, tx->item + slot + 1,
		    (tx->count - slot - 1) * sizeof(*tx->item));
		tx->count--;
		int error = v4_space(tx, physical_block / fs->agsize, 1,
		    &physical_block, true);
		if (error)
			return error;
	}
	return 0;
}

/* Verify an external page before it can become a balancing peer. The
 * supplied low key comes from its actual parent's key array. */
static int
v4_trim_page(struct v4_tx *tx, uint64_t pointer, unsigned level,
    uint64_t low_key, uint64_t upper_key, uint8_t **page)
{
	uint64_t physical_block;
	if (physical(tx->fs, pointer, &physical_block) ||
	    !v4_range(tx->fs, physical_block, 1))
		return EIO;
	int error = v4_get(tx, physical_block * 8, 0x2000, page);
	if (error)
		return error;
	unsigned count = be16dec(*page + 6);
	if (be32dec(*page) != 0x424d4150 || be16dec(*page + 4) != level ||
	    !count || count > V4_BMAP_CAP)
		return EIO;
	uint64_t previous_end = low_key;
	for (unsigned slot = 0; slot < count; slot++) {
		const uint8_t *record = *page + V4_BMAP_HDR + slot * (level ? 8 : 16);
		uint64_t key, end;
		if (level) {
			key = be64dec(record);
			uint64_t child_pointer = be64dec(record + 8 * V4_BMAP_CAP);
			uint64_t child_disk;
			if (key >> 54 || key == UINT64_MAX || child_pointer == pointer ||
			    physical(tx->fs, child_pointer, &child_disk) ||
			    !v4_range(tx->fs, child_disk, 1))
				return EIO;
			end = key + 1;
		} else {
			struct v4_extent extent;
			if (v4_unpack(tx->fs, record, &extent) ||
			    (physical_block >= extent.disk &&
			    physical_block - extent.disk < extent.len))
				return EIO;
			key = extent.off;
			end = key + extent.len;
		}
		if ((!slot && key != low_key) || key < previous_end || end > upper_key)
			return EIO;
		previous_end = end;
	}
	return 0;
}

/* Search the nearest ancestor with a preceding child and descend its
 * right edge to the requested level. This also handles peers belonging
 * to different parents. Intermediate read-only pages are not logged. */
static int
v4_trim_left(struct v4_tx *tx, struct v4_branch *branch, unsigned level,
    uint64_t current_pointer, uint8_t *current_page, uint64_t old_key,
    uint64_t *left_pointer, uint8_t **left_page)
{
	*left_pointer = UINT64_MAX;
	*left_page = NULL;
	if (be64dec(current_page + 16) != UINT64_MAX)
		return EIO;
	for (unsigned ancestor = level; ancestor < branch->depth; ancestor++) {
		struct v4_bmap_parent *parent = &branch->parents[ancestor];
		if (!parent->child_slot)
			continue;
		unsigned header_size = ancestor + 1 == branch->depth ? 4 : V4_BMAP_HDR;
		unsigned slot = parent->child_slot - 1;
		const uint8_t *keys = parent->page + header_size;
		uint64_t key = be64dec(keys + 8 * slot);
		uint64_t upper_key = be64dec(keys + 8 * (slot + 1));
		uint64_t pointer = be64dec(keys + 8 * (parent->capacity + slot));
		if (upper_key != old_key)
			return EIO;
		for (unsigned peer_level = ancestor;; peer_level--) {
			uint8_t *page;
			unsigned old_count = tx->count;
			if (pointer == current_pointer)
				return EIO;
			int error = v4_trim_page(tx, pointer, peer_level, key, upper_key, &page);
			if (error)
				return error;
			if (peer_level == level) {
				if (be64dec(current_page + 8) != pointer ||
				    be64dec(page + 16) != current_pointer)
					return EIO;
				*left_pointer = pointer;
				*left_page = page;
				return 0;
			}
			unsigned last = be16dec(page + 6) - 1;
			key = be64dec(page + V4_BMAP_HDR + 8 * last);
			pointer = be64dec(page + V4_BMAP_HDR + 8 * (V4_BMAP_CAP + last));
			v4_sp_drop_read(tx, old_count);
		}
	}
	return be64dec(current_page + 8) == UINT64_MAX ? 0 : EIO;
}

/* Scratch records are fixed 16-byte pairs. A leaf already has this
 * representation; internal key/pointer arrays need interleaving. */
static void
v4_trim_unpack(uint8_t *records, const uint8_t *page, unsigned level)
{
	unsigned count = be16dec(page + 6);
	if (!level) {
		memcpy(records, page + V4_BMAP_HDR, 16 * count);
		return;
	}
	for (unsigned slot = 0; slot < count; slot++) {
		memcpy(records + 16 * slot, page + V4_BMAP_HDR + 8 * slot, 8);
		memcpy(records + 16 * slot + 8,
		    page + V4_BMAP_HDR + 8 * (V4_BMAP_CAP + slot), 8);
	}
}

static void
v4_trim_store(uint8_t *page, unsigned level, const uint8_t *records, unsigned count)
{
	be16enc(page + 6, count);
	memset(page + V4_BMAP_HDR, 0, BS - V4_BMAP_HDR);
	if (!level) {
		memcpy(page + V4_BMAP_HDR, records, 16 * count);
		return;
	}
	for (unsigned slot = 0; slot < count; slot++) {
		memcpy(page + V4_BMAP_HDR + 8 * slot, records + 16 * slot, 8);
		memcpy(page + V4_BMAP_HDR + 8 * (V4_BMAP_CAP + slot), records + 16 * slot + 8, 8);
	}
}

/* Change a child's low separator. If it is the first child, its
 * containing page's own low separator changes as well. */
static void
v4_trim_set_low_key(struct v4_branch *branch, unsigned level, uint64_t key)
{
	for (unsigned ancestor = level; ancestor < branch->depth; ancestor++) {
		struct v4_bmap_parent *parent = &branch->parents[ancestor];
		unsigned header_size = ancestor + 1 == branch->depth ? 4 : V4_BMAP_HDR;
		be64enc(parent->page + header_size + 8 * parent->child_slot, key);
		if (parent->child_slot)
			break;
	}
}

/* The right edge is the last child at every level. Remove its key and
 * pointer, then process the shortened parent on the next iteration. */
static int
v4_trim_balance(struct v4_tx *tx, struct v4_branch *branch,
    struct v4_trim_retired *retired)
{
	uint8_t *records = g_malloc(2 * V4_BMAP_CAP * 16, M_WAITOK);
	uint8_t *page = branch->leaf;
	uint64_t pointer = branch->leaf_pointer;
	int error = 0;
	for (unsigned level = 0; level < branch->depth; level++) {
		struct v4_bmap_parent *parent = &branch->parents[level];
		unsigned header_size = level + 1 == branch->depth ? 4 : V4_BMAP_HDR;
		uint8_t *keys = parent->page + header_size;
		unsigned count = be16dec(page + 6), slot = parent->child_slot;
		if (slot + 1 != parent->count || count > V4_BMAP_CAP ||
		    be64dec(keys + 8 * (parent->capacity + slot)) != pointer ||
		    be64dec(page + 16) != UINT64_MAX) {
			error = EIO;
			break;
		}
		if (count >= V4_BMAP_CAP / 2)
			break;
		uint64_t left_pointer;
		uint8_t *left_page;
		uint64_t old_key = be64dec(keys + 8 * slot);
		error = v4_trim_left(tx, branch, level, pointer, page, old_key,
		    &left_pointer, &left_page);
		if (error)
			break;
		if (left_page) {
			unsigned left_count = be16dec(left_page + 6);
			v4_trim_unpack(records, left_page, level);
			v4_trim_unpack(records + 16 * left_count, page, level);
			unsigned combined = left_count + count;
			if (combined > V4_BMAP_CAP) {
				unsigned retained_left = combined / 2;
				v4_trim_store(left_page, level, records, retained_left);
				v4_trim_store(page, level, records + 16 * retained_left,
				    combined - retained_left);
				uint64_t new_key = be64dec(records + 16 * retained_left);
				if (!level)
					new_key = (new_key & INT64_MAX) >> 9;
				v4_trim_set_low_key(branch, level, new_key);
				break;
			}
			v4_trim_store(left_page, level, records, combined);
			be64enc(left_page + 16, UINT64_MAX);
		} else if (count) {
			/* Sole page at this level. Root contraction handles it. */
			break;
		}
		if ((error = v4_trim_retire(retired, pointer)))
			break;
		be64enc(keys + 8 * slot, 0);
		be64enc(keys + 8 * (parent->capacity + slot), 0);
		be16enc(parent->page + (header_size == 4 ? 2 : 6), slot);
		page = parent->page;
		pointer = parent->pointer;
	}
	g_free(records);
	return error;
}

/* Collapse a small sole external child into the inode's actual fork,
 * retaining the attribute fork, or convert the last leaf to extents. */
static int
v4_trim_root(struct v4_tx *tx, struct node *inode, uint8_t *inode_bytes,
    unsigned total_records, struct v4_trim_retired *retired)
{
	uint8_t *root = inode_bytes + V4_CORE;
	unsigned capacity = (inode->forklen - 4) / 16;
	while (be16dec(root + 2) <= 1) {
		unsigned depth = be16dec(root), count = be16dec(root + 2);
		if (!count) {
			if (total_records)
				return EIO;
			memset(root, 0, inode->forklen);
			inode_bytes[5] = EXTENTS;
			return 0;
		}
		if (!depth || depth > V4_BMAP_MAX_DEPTH)
			return EIO;
		uint64_t key = be64dec(root + 4);
		uint64_t pointer = be64dec(root + 4 + 8 * capacity);
		uint8_t *child;
		int error = v4_trim_page(tx, pointer, depth - 1, key, UINT64_MAX, &child);
		if (error)
			return error;
		if (be64dec(child + 8) != UINT64_MAX || be64dec(child + 16) != UINT64_MAX)
			return EIO;
		count = be16dec(child + 6);
		if (depth == 1) {
			if (count != total_records)
				return EIO;
			if (count > inode->forklen / 16)
				break;
			memset(root, 0, inode->forklen);
			memcpy(root, child + V4_BMAP_HDR, 16 * count);
			inode_bytes[5] = EXTENTS;
			return v4_trim_retire(retired, pointer);
		}
		if (count > capacity)
			break;
		memset(root, 0, inode->forklen);
		be16enc(root, depth - 1);
		be16enc(root + 2, count);
		memcpy(root + 4, child + V4_BMAP_HDR, 8 * count);
		memcpy(root + 4 + 8 * capacity,
		    child + V4_BMAP_HDR + 8 * V4_BMAP_CAP, 8 * count);
		if ((error = v4_trim_retire(retired, pointer)))
			return error;
	}
	return 0;
}

/* One transaction frees a bounded suffix of physical data extents.
 * For a multi-transaction truncate, retain an intermediate EOF covering
 * every surviving initialized extent. Unwritten extents may cross EOF. */
static int
v4_trim_step(struct v4_tx *tx, struct node *inode, uint8_t *inode_bytes,
    uint64_t target_size, unsigned budget, bool *complete)
{
	struct volume *fs = tx->fs;
	struct v4_branch branch = {0};
	struct v4_tree tree = {0};
	struct v4_trim_retired retired = {0};
	bool btree = inode_bytes[5] == BTREE;
	unsigned count = btree ? V4_BMAP_CAP : inode->count;
	if (!btree && count > inode->forklen / 16)
		return EIO;
	struct v4_extent *extents = malloc(MAX(count, 1U) * sizeof(*extents), M_XRO, M_WAITOK);
	int error = btree ? v4_branch_read(tx, inode, inode_bytes, &branch, UINT64_MAX, extents) :
	    v4_decode(fs, inode, &tree, extents);
	if (error)
		goto out;
	if (btree)
		count = branch.old_record_count;
	unsigned old_count = count;
	uint64_t keep_blocks = howmany(target_size, BS);
	uint64_t released_blocks = 0, cutoff = 0;
	while (budget && count && extents[count - 1].off + extents[count - 1].len > keep_blocks) {
		struct v4_extent *extent = &extents[count - 1];
		unsigned retained = keep_blocks > extent->off ? keep_blocks - extent->off : 0;
		unsigned length = extent->len - retained;
		uint64_t physical_block = extent->disk + retained;
		if ((error = v4_space(tx, physical_block / fs->agsize, length,
		    &physical_block, true)))
			goto out;
		cutoff = extent->off + retained;
		released_blocks += length;
		extent->len = retained;
		if (!retained)
			count--;
		budget--;
	}
	unsigned total_records = inode->count - (old_count - count);
	*complete = count ? extents[count - 1].off + extents[count - 1].len <= keep_blocks :
	    (!btree || !total_records || branch.first_key <= keep_blocks);
	if (!*complete && !released_blocks) {
		error = EIO;
		goto out;
	}
	uint64_t intermediate_size = target_size;
	if (!*complete) {
		/* A retained unwritten allocation can lie beyond the old EOF. */
		intermediate_size = cutoff >= howmany(inode->size, BS) ? inode->size :
		    MAX(target_size, cutoff * BS);
	}
	if (!btree) {
		error = v4_encode(tx, &tree, inode, inode_bytes, extents, count, intermediate_size);
		goto out;
	}
	/* Preserve record boundaries in a leaf; do not unnecessarily
	 * coalesce existing extents when the right edge is unchanged. */
	be16enc(branch.leaf + 6, count);
	memset(branch.leaf + V4_BMAP_HDR, 0, BS - V4_BMAP_HDR);
	for (unsigned index = 0; index < count; index++)
		if ((error = v4_pack(fs, branch.leaf + V4_BMAP_HDR + 16 * index, &extents[index])))
			goto out;
	if ((error = v4_trim_balance(tx, &branch, &retired)) ||
	    (error = v4_trim_root(tx, inode, inode_bytes, total_records, &retired)))
		goto out;
	uint64_t old_blocks = be64dec(inode_bytes + 64);
	if (released_blocks + retired.count > old_blocks) {
		error = EIO;
		goto out;
	}
	if ((error = v4_trim_release_pages(tx, &retired)))
		goto out;
	be32enc(inode_bytes + 76, total_records);
	be64enc(inode_bytes + 64, old_blocks - released_blocks - retired.count);
	be64enc(inode_bytes + 56, intermediate_size);
	error = v4_stamp(inode_bytes, false);
out:
	free(extents, M_XRO);
	return error;
}

/* Serialized by the mount's inode lock; each successful suffix commit
 * refreshes the vnode before the next transaction. If a later commit
 * fails, the caller sees an error and the actual intermediate EOF. */
static int
v4_resize(struct vnode *vp, uint64_t target_size)
{
	struct volume *fs = VOL(vp);
	struct node *inode = NODE(vp);
	int error = vinvalbuf(vp, 0, 0, 0);
	if (error)
		return error;
	sx_xlock(&fs->inode_lock);
	bool growing = target_size > inode->size, complete = false;
	unsigned budget = V4_TRIM_BATCH;
	while (!complete && !error) {
		struct v4_tx tx = {.fs = fs};
		uint8_t *inode_bytes;
		error = fs->failed ? EIO : v4_inode(&tx, inode->ino, inode, &inode_bytes);
		if (!error && growing) {
			/* Growth does not deallocate Linux KEEP_SIZE preallocation. */
			be64enc(inode_bytes + 56, target_size);
			error = v4_stamp(inode_bytes, false);
			if (!error)
				error = v4_zero_tail(fs, inode);
			complete = true;
		} else if (!error)
			error = v4_trim_step(&tx, inode, inode_bytes, target_size, budget, &complete);
		if (!error) {
			error = v4_commit(&tx);
			if (!error) {
				memcpy(inode->data, inode_bytes, fs->isize);
				inode->size = be64dec(inode_bytes + 56);
				inode->count = be32dec(inode_bytes + 76);
			}
		} else if (!growing && error == EOPNOTSUPP && budget > 1 && !fs->failed) {
			/* A smaller batch may require fewer AG pages in the log. */
			budget /= 2;
			complete = false;
			error = 0;
		}
		v4_discard(&tx);
	}
	sx_xunlock(&fs->inode_lock);
	vnode_pager_setsize(vp, inode->size);
	return error;
}
