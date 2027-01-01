/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * V5 orphan handling. Namespace removal logs the AGI and inode core
 * plus an inode-buffer item for di_next_unlinked (Linux replays that
 * field separately from inode cores). Last-reference retirement uses the
 * same checked inode bitmap and data-fork owner editors as regular
 * retirement, never recycling an inode slot while a descriptor is open.
 */

static bool
v5_orphan_agi(struct volume *fs, const uint8_t *agi, unsigned ag)
{
	return ag < fs->agcount && be32dec(agi) == 0x58414749 &&
	    be32dec(agi + 4) == 1 && be32dec(agi + 8) == ag &&
	    be32dec(agi + 12) == MIN((uint64_t)fs->agsize,
	    fs->blocks - (uint64_t)ag * fs->agsize) &&
	    !memcmp(agi + 296, fs->uuid, 16) && valid_crc(agi, 512, 312);
}

/*
 * Linux XFS_BLF_INODE_BUF records carry the next-unlinked pointer. The
 * writable profile uses 512-byte inodes and four-block inode clusters.
 * Log precisely the 128-byte region containing that pointer, with the
 * same cluster address/length as the inode-core item.
 */
static uint8_t *
log_iunlink(uint8_t *p, uint32_t tid, const uint8_t *inode,
    uint64_t inode_block, uint64_t inode_number)
{
	unsigned unit = (inode_number % 32) * 4;
	p = xw_op(p, tid, 36, 0);
	le16enc(p, 0x123c);
	le16enc(p + 2, 2);
	le16enc(p + 4, 0x4001);
	le16enc(p + 6, 32);
	le64enc(p + 8, inode_log_sector(inode_number, inode_block));
	le32enc(p + 16, 4);
	for (unsigned word = 0; word < 4; word++)
		le32enc(p + 20 + 4 * word, word == unit / 32 ?
		    1U << (unit % 32) : 0);
	p = xw_op(p + 36, tid, 128, 0);
	memcpy(p, inode, 128);
	return p + 128;
}

/* Private copy of the inode-allocation leaves and their header. The
 * existing paired-tree traversal supplies the target leaf. A full
 * chunk can reappear in an independent leaf FINOBT, as in create.inc. */
struct orphan_inode_slot {
	struct inode_pair pair;
	uint8_t *page[6];
	uint64_t disk[6];
};

static void
v5_orphan_drop_slot(struct orphan_inode_slot *slot)
{
	for (unsigned i = 0; i < nitems(slot->pair.extra); i++)
		if (slot->pair.extra[i])
			g_free(slot->pair.extra[i]);
	for (unsigned i = 0; i < nitems(slot->page); i++)
		if (slot->page[i])
			g_free(slot->page[i]);
}

static int
v5_orphan_stage_slot(struct volume *fs, uint64_t number,
    struct orphan_inode_slot *slot)
{
	struct inode_pair *pair = &slot->pair;
	unsigned ag;
	uint32_t relative;
	int error = orphan_address(fs, number, &ag, &relative);
	if (error || !namespace_inode(fs, number))
		return EIO;
	pair->agno = ag;
	pair->base = (uint64_t)ag * fs->agsize;
	pair->length = MIN((uint64_t)fs->agsize, fs->blocks - pair->base);
	pair->ino_base = number - relative;
	uint64_t *disk = slot->disk;
	uint8_t **page = slot->page;
	disk[1] = pair->base + 3;
	disk[2] = pair->base + 4;
	disk[5] = pair->base;
	if ((error = read_block(fs, 0, &page[0])))
		return error;
	if (ag && (error = read_block(fs, pair->base, &page[5])))
		return error;
	pair->header = ag ? page[5] : page[0];
	uint8_t *agi = pair->header + 1024, *sb = page[0];
	if (!valid_crc(sb, 512, 224) || !v5_orphan_agi(fs, agi, ag))
		return EIO;
	if (be32dec(agi + 20) != 3 || be32dec(agi + 328) != 4 ||
	    pair->length <= 4)
		return EOPNOTSUPP;
	for (unsigned i = 1; i <= 2; i++)
		if ((error = read_block(fs, disk[i], &page[i])))
			return error;
	if ((error = inode_select(fs, pair, page, disk, relative)))
		return error;
	uint8_t *inobt = page[1], *finobt = page[2];
	unsigned chunks = be16dec(inobt + 6), free_count = pair->other_free;
	unsigned leaf_free = 0;
	bool independent = false, leaf_roots = !pair->existing;
	if (!chunks || chunks > MAX_CHUNKS ||
	    be32dec(agi + 16) != 64U * (pair->other_count + chunks) ||
	    be32dec(agi + 24) != 1 + pair->existing ||
	    be32dec(agi + 332) != 1 + pair->existing ||
	    (leaf_roots && (!leaf_ok(fs, inobt, disk[1], 0x49414233) ||
	    !leaf_ok(fs, finobt, disk[2], 0x46494233) ||
	    inode_leaf_validate(inobt, finobt, &leaf_free, &independent))) ||
	    (!leaf_roots && (be16dec(finobt + 6) != chunks ||
	    memcmp(inobt + 56, finobt + 56, 16 * chunks))))
		return EIO;
	uint8_t *record = NULL;
	for (unsigned i = 0; i < chunks; i++) {
		uint8_t *candidate = inobt + 56 + 16 * i;
		unsigned start = be32dec(candidate), available = candidate[7];
		if (start % 64 || start / 8 + 8 > pair->length ||
		    be16dec(candidate + 4) || candidate[6] != 64 ||
		    (!leaf_roots && !available) ||
		    available != __builtin_popcountll(be64dec(candidate + 8)) ||
		    (i && start <= be32dec(candidate - 16)))
			return EIO;
		free_count += available;
		if (relative >= start && relative - start < 64)
			record = candidate;
	}
	if (!record || (leaf_roots && free_count != leaf_free) ||
	    be32dec(agi + 28) != free_count ||
	    be64dec(sb + 136) < free_count ||
	    be64dec(sb + 136) >= be64dec(sb + 128))
		return EIO;
	uint64_t bit = 1ULL << (relative - be32dec(record));
	uint64_t mask = be64dec(record + 8);
	if (mask & bit)
		return EIO;
	be64enc(record + 8, mask | bit);
	record[7]++;
	if (leaf_roots) {
		if ((error = inode_leaf_update_free(finobt, record)))
			return error;
	} else
		memcpy(finobt + (record - inobt), record, 16);
	be32enc(agi + 28, free_count + 1);
	be64enc(sb + 136, be64dec(sb + 136) + 1);
	return 0;
}

/* Verify that the current INOBT/FINOBT profile can free this inode
 * before unlinking it. Only private scratch copies are modified. */
static int
v5_orphan_preflight(struct volume *fs, uint64_t number)
{
	struct orphan_inode_slot slot = {0};
	int error = v5_orphan_stage_slot(fs, number, &slot);
	v5_orphan_drop_slot(&slot);
	return error;
}

static int
v5_orphan_inode(struct volume *fs, struct node *node, uint64_t *disk,
    uint8_t **page, uint8_t **inode)
{
	if (physical(fs, node->ino >> 3, disk) ||
	    owner_check(fs, *disk, 1, (uint64_t)-7, 0))
		return EIO;
	int error = read_block(fs, *disk, page);
	if (error)
		return error;
	*inode = *page + (node->ino % 8) * 512;
	if (!valid_crc(*inode, 512, 100) || memcmp(*inode, node->data, 512) ||
	    be32dec(*inode + 16) || (be16dec(*inode + 2) & S_IFMT) != S_IFREG ||
	    !node->orphan)
		return EIO;
	return 0;
}

/* Return the data fork, inode slot and chain entry atomically once the
 * final vnode reference is gone. Multi-transaction file growth while
 * unlinked is allowed; if a fork no longer fits the checked retirement
 * path, leave the orphan for Linux recovery and fail the mount closed. */
static int
v5_orphan_retire(struct vnode *vp)
{
	struct volume *fs = VOL(vp);
	struct node *node = NODE(vp), *predecessor = NULL;
	struct orphan_inode_slot slot = {0};
	struct retire_directory retired = {0};
	uint8_t *inode = NULL, *previous_page = NULL, *previous_inode = NULL;
	uint64_t previous_disk = 0;
	bool shared = false;
	if (vp->v_type != VREG || !node->orphan || be32dec(node->data + 16))
		return EIO;
	int error = xw_drain(vp, true);
	if (!error)
		error = vinvalbuf(vp, 0, 0, 0);
	if (error)
		return error;

	sx_xlock(&fs->inode_lock);
	if (fs->failed) {
		error = EIO;
		goto out;
	}
	error = v5_orphan_stage_slot(fs, node->ino, &slot);
	if (error)
		goto out;
	uint8_t **page = slot.page;
	uint64_t *disk = slot.disk;
	struct inode_pair *pair = &slot.pair;
	uint8_t *sb = page[0], *agi = pair->header + 1024;
	error = v5_orphan_inode(fs, node, disk + 4, page + 4, &inode);
	if (error)
		goto out;
	error = orphan_detach_link(fs, node, inode, agi, &predecessor);
	if (error)
		goto out;
	if (predecessor) {
		error = v5_orphan_inode(fs, predecessor, &previous_disk,
		    &previous_page, &previous_inode);
		if (error)
			goto out;
		if (previous_disk == disk[4]) {
			/* The two slots share a home buffer. */
			g_free(previous_page);
			previous_page = NULL;
			previous_inode = page[4] + (predecessor->ino % 8) * 512;
			shared = true;
		}
		be32enc(previous_inode + 96, be32dec(inode + 96));
	}
	if (node->count)
		error = prepare_fork_retirement(fs, node, 0, false, &retired);
	else if (be64dec(inode + 64))
		error = EIO;
	if (error)
		goto out;
	if (retired.released > fs->blocks - be64dec(sb + 144)) {
		error = EIO;
		goto out;
	}
	be64enc(sb + 144, be64dec(sb + 144) + retired.released);
	uint32_t generation = be32dec(inode + 92);
	memset(inode, 0, 512);
	be16enc(inode, 0x494e);
	inode[4] = 3;
	inode[5] = inode[83] = EXTENTS;
	be32enc(inode + 92, generation + 1);
	be32enc(inode + 96, XFS_NULL_AGINO);
	be64enc(inode + 104, 1);
	be64enc(inode + 120, 24);
	be64enc(inode + 152, node->ino);
	memcpy(inode + 160, fs->uuid, 16);

	unsigned regions = 12 + (predecessor ? 2 : 0) + retired_regions(&retired);
	if (regions > 512) {
		error = EOPNOTSUPP;
		goto out;
	}
	uint32_t tid = 0xc000000 + fs->next;
	uint64_t lsn = ((uint64_t)fs->cycle << 32) | fs->next;
	uint8_t *h = g_malloc(2 * CHAIN_MAX + (size_t)regions * (BS + 64),
	    M_WAITOK | M_ZERO);
	uint8_t *p = xw_op(h + 512, tid, 0, 1);
	p = xw_op(p, tid, 16, 0);
	memcpy(p, "NART", 4);
	le32enc(p + 4, 40);
	le32enc(p + 8, tid);
	le32enc(p + 12, regions);
	p += 16;
	p = log_iunlink(p, tid, inode, disk[4], node->ino);
	if (predecessor)
		p = log_iunlink(p, tid, previous_inode, previous_disk, predecessor->ino);
	p = creation_item(p, tid, inode, disk[4], 0);
	for (unsigned group = 0; group < retired.count; group++)
		p = log_trees(p, tid, &retired.groups[group]);
	p = log_prefix(p, tid, pair->base * 8 + 2, 1, 0x3800, agi, 384);
	p = log_prefix(p, tid, disk[1] * 8, 8, 0x2000, page[1], ib_bytes(page[1]));
	p = log_prefix(p, tid, disk[2] * 8, 8, 0x2000, page[2], ib_bytes(page[2]));
	p = log_prefix(p, tid, 0, 1, 0x9000, sb, 384);
	if (p + 12 > h + 512 + CHAIN_MAX) {
		g_free(h);
		error = ENOSPC;
		goto out;
	}
	error = finish_transaction(fs, h, p, tid, regions);
	if (error)
		goto failed;

	for (unsigned i = 0; i < retired.count; i++) {
		struct changes *group = &retired.groups[i];
		if ((error = write_trees(fs, group, lsn)))
			goto failed;
		if (!group->base) {
			memcpy(sb + 512, group->ag + 512, 512);
			if (group->fl_dirty)
				memcpy(sb + 1536, group->ag + 1536, 512);
		} else if (group->base == pair->base) {
			memcpy(pair->header + 512, group->other + 512, 512);
			if (group->fl_dirty)
				memcpy(pair->header + 1536, group->other + 1536, 512);
			g_free(group->other);
			group->other = NULL;
		}
	}
	/* Only the inode core changes its LSN. A next-pointer-only edit
	 * follows Linux and recalculates the predecessor's CRC. */
	be64enc(inode + 112, lsn);
	seal_block(inode, 512, 100);
	if (predecessor)
		seal_block(previous_inode, 512, 100);
	be64enc(agi + 320, lsn);
	seal_block(agi, 512, 312);
	be64enc(sb + 240, lsn);
	seal_block(sb, 512, 224);
	for (unsigned i = 1; i <= 2; i++) {
		be64enc(page[i] + 24, lsn);
		seal_block(page[i], BS, 52);
	}
	if (predecessor && !shared &&
	    (error = g_write_data(fs->cp, previous_disk * BS, previous_page, BS)))
		goto failed;
	if (pair->base &&
	    (error = g_write_data(fs->cp, pair->base * BS + 1024, agi, 512)))
		goto failed;
	for (unsigned i = 0; i < 5; i++)
		if (page[i] && (error = g_write_data(fs->cp, disk[i] * BS, page[i], BS)))
			goto failed;
	if ((error = g_io_flush(fs->cp)))
		goto failed;
	if (predecessor) {
		memcpy(predecessor->data + 96, previous_inode + 96, 4);
		memcpy(predecessor->data + 100, previous_inode + 100, 4);
	}
	if (previous_page) {
		drop_line(publish(fs->cache, &fs->cache->meta[
		    (previous_disk ^ (previous_disk >> 9)) % META_LINES],
		    previous_disk, BS, previous_page));
		previous_page = NULL;
	}
	fs->freeblocks = be64dec(sb + 144);
	memcpy(node->data, inode, 512);
	node->size = node->count = 0;
	orphan_untrack(fs, node);
	vfs_hash_remove(vp);
	node->removed = true;
	for (unsigned i = 0; i < nitems(slot.page); i++)
		if (page[i]) {
			uint64_t block = disk[i];
			drop_line(publish(fs->cache, &fs->cache->meta[
			    (block ^ (block >> 9)) % META_LINES], block, BS, page[i]));
			page[i] = NULL;
		}
	goto out;
failed:
	fs->failed = true;
out:
	if (previous_page)
		g_free(previous_page);
	v5_orphan_drop_slot(&slot);
	drop_retired_directory(fs, &retired, error);
	sx_xunlock(&fs->inode_lock);
	if (!error)
		vnode_pager_setsize(vp, 0);
	return error;
}
