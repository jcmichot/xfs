/* SPDX-License-Identifier: BSD-2-Clause
 * V5 data forks with an inline root and one or two BMA3 leaves.
 * Each 72-byte header leaves room for 251 extent records.
 */
#define BM_OWNER (1ULL << 62)
static int node_return(struct changes *, struct ranges *, uint8_t *, uint64_t);
static int
bm_stage(struct volume *fs, struct node *n, struct changes *c)
{
	/* Linux frequently reserves an empty attribute fork. The data fork
	 * can therefore hold fewer than the 21 records of a full inode. */
	unsigned inline_capacity = n->forklen / 16;
	unsigned root_capacity = (n->forklen - 4) / 16;
	if (n->forklen < 36 || n->forklen > 512 - CORE ||
	    n->count > 2 * BM_LIMIT)
		return EOPNOTSUPP;
	if (n->data[5] == EXTENTS) {
		if (n->count < inline_capacity)
			return 0;
		if (n->count != inline_capacity)
			return EIO;
		c->bm = g_malloc(BS, M_WAITOK);
		memset(c->bm, 0, BS);
		memcpy(c->bm + 72, n->data + CORE, 16 * n->count);
		return 0;
	}
	unsigned leaves = be16dec(n->data + CORE + 2);
	unsigned pointer_offset = CORE + 4 + 8 * root_capacity;
	if (n->data[5] != BTREE || be16dec(n->data + CORE) != 1 ||
	    !leaves || leaves > 2 || leaves > root_capacity)
		return EOPNOTSUPP;
	c->bm = g_malloc(2 * BS, M_WAITOK);
	unsigned total = 0;
	for (unsigned i = 0; i < leaves; i++) {
		uint64_t disk;
		if (physical(fs, be64dec(n->data + pointer_offset + 8 * i), &disk) || !disk ||
		    owner_check(fs, disk, 1, n->ino, BM_OWNER))
			return EIO;
		uint8_t *p;
		int e = read_block(fs, disk, &p);
		if (e)
			return e;
		unsigned nr = be16dec(p + 6);
		if (be32dec(p) != 0x424d4133 || be16dec(p + 4) || !nr ||
		    nr > BM_LIMIT ||
		    be64dec(p + 8) != (i ? encoded_fsb(fs, c->bm_disk) : UINT64_MAX) ||
		    be64dec(p + 16) != (i + 1 < leaves
					    ? be64dec(n->data + pointer_offset + 8)
					    : UINT64_MAX) ||
		    be64dec(p + 24) != disk * 8 ||
		    memcmp(p + 40, fs->uuid, 16) || be64dec(p + 56) != n->ino ||
		    !valid_crc(p, BS, 64) ||
		    (be64dec(p + 72) >> 9) !=
			be64dec(n->data + CORE + 4 + 8 * i)) {
			g_free(p);
			return EIO;
		}
		if (!i) {
			c->bm_disk = disk;
			memcpy(c->bm, p, 72);
		} else
			c->right_disk = disk;
		memcpy(c->bm + 72 + 16 * total, p + 72, nr * 16);
		total += nr;
		g_free(p);
	}
	if (total != n->count)
		return EIO;
	return 0;
}

/* Consume a second block from the same free tail, so the new leaf,
 * owner record and the directory mapping share one commit. */
static int
bm_finish(struct volume *fs, struct node *n, struct changes *c, uint8_t *dir,
	  uint8_t *updated)
{
	unsigned count = be64dec(updated + 24);
	be64enc(dir + 24, count);
	be64enc(dir + 64, be64dec(updated + 64));
	/* Return surplus leaves only after validating their reverse maps.
	 * The inode root and both siblings change in the same transaction. */
	unsigned data_fork_bytes = n->forklen;
	unsigned inline_capacity = data_fork_bytes / 16;
	unsigned root_capacity = (data_fork_bytes - 4) / 16;
	unsigned pointer_offset = CORE + 4 + 8 * root_capacity;
	unsigned wanted = count <= inline_capacity ? 0 : count <= BM_LIMIT ? 1 : 2;
	if (data_fork_bytes < 36 || data_fork_bytes > 512 - CORE ||
	    count > 2 * BM_LIMIT || wanted > root_capacity || (wanted && !c->bm))
		return ENOSPC;
	unsigned have = c->right_disk ? 2 : c->bm_disk ? 1 : 0;
	uint8_t *p = c->bm;
	if (have != wanted) {
		uint8_t *agf = (c->base ? c->other : c->ag) + 512;
		struct ranges ranges __attribute__((cleanup(ranges_cleanup))) = {0};
		int e = read_ranges(c, agf, &ranges, fs->agsize);
		if (e)
			return e;
		while (have > wanted) {
			uint64_t *disk =
			    have == 2 ? &c->right_disk : &c->bm_disk;
			e = node_return(c, &ranges, dir, *disk);
			if (e)
				return e;
			*disk = 0;
			have--;
		}
		if (have < wanted) {
			struct interval *tail = ranges.item + ranges.count - 1;
			unsigned nr = be16dec(c->rmap + 6);
			if (nr >=
				(c->rm_capacity ? c->rm_capacity : RMAP_MAX) ||
			    tail->length < 2 || !be64dec(c->ag + 144))
				return ENOSPC;
			uint64_t *disk = have ? &c->right_disk : &c->bm_disk;
			*disk = c->base + tail->start;
			uint8_t *r = c->rmap + 56 + nr * 24;
			be32enc(r, tail->start++);
			be32enc(r + 4, 1);
			be64enc(r + 8, n->ino);
			be64enc(r + 16, BM_OWNER);
			be16enc(c->rmap + 6, nr + 1);
			tail->length--;
			be64enc(c->ag + 144, be64dec(c->ag + 144) - 1);
			be64enc(dir + 64, be64dec(dir + 64) + 1);
		}
		write_ranges(c, agf, &ranges);
	}
	if (!wanted) {
		if (p) {
			memset(dir + CORE, 0, data_fork_bytes);
			memcpy(dir + CORE, p + 72, 16 * count);
			g_free(p);
			c->bm = NULL;
		} else if (dir != updated)
			memcpy(dir + CORE, updated + CORE, 16 * count);
		dir[5] = EXTENTS;
		return 0;
	}
	memset(dir + CORE, 0, data_fork_bytes);
	dir[5] = BTREE;
	be32enc(dir + CORE, 0x10000 + wanted);
	unsigned left = wanted == 2 ? count / 2 : count;
	if (wanted == 2) {
		c->right = g_malloc(BS, M_WAITOK);
		memset(c->right, 0, BS);
		memcpy(c->right + 72, p + 72 + left * 16, 16 * (count - left));
	}
	memset(p + 72 + left * 16, 0, BS - 72 - left * 16);
	for (unsigned i = 0; i < wanted; i++) {
		uint8_t *leaf = i ? c->right : p;
		uint64_t disk = i ? c->right_disk : c->bm_disk;
		memset(leaf, 0, 72);
		be32enc(leaf, 0x424d4133);
		be16enc(leaf + 6, i ? count - left : left);
		be64enc(leaf + 8, i ? encoded_fsb(fs, c->bm_disk) : UINT64_MAX);
		be64enc(leaf + 16,
			(!i && wanted == 2) ? encoded_fsb(fs, c->right_disk) : UINT64_MAX);
		be64enc(leaf + 24, disk * 8);
		memcpy(leaf + 40, fs->uuid, 16);
		be64enc(leaf + 56, n->ino);
		be64enc(dir + CORE + 4 + 8 * i, be64dec(leaf + 72) >> 9);
		be64enc(dir + pointer_offset + 8 * i, encoded_fsb(fs, disk));
	}
	return 0;
}
