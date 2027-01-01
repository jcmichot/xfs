/* SPDX-License-Identifier: BSD-2-Clause */
/* Decode XFS bmbt records (1 state, 54 offset, 52 start, 21 length bits).
 * A zero mapping denotes a hole or an unwritten allocation. */
static int
records_run(struct volume *fs, const uint8_t *r, unsigned count,
    uint64_t logical, uint64_t *disk, unsigned *run, bool bounded)
{
	for (unsigned i = 0; i < count; i++, r += 16) {
		uint64_t a = be64dec(r), b = be64dec(r + 8);
		uint64_t start = (a & INT64_MAX) >> 9;
		uint32_t len = b & 0x1fffff;
		if (!len)
			return EIO;
		if (logical < start) {
			if (bounded)
				*run = MIN((uint64_t)*run, start - logical);
			break;
		}
		if (logical - start >= len)
			continue;
		uint64_t physical_start;
		if (extent_physical(fs, r, &physical_start))
			return EIO;
		unsigned remaining = len - (logical - start);
		if (bounded)
			*run = MIN(*run, remaining);
		if (a >> 63)
			break;
		if (!bounded)
			*run = remaining;
		*disk = physical_start + (logical - start);
		break;
	}
	if (!*disk)
		atomic_add_64(&holes, 1);
	return 0;
}

/* Read callers retain the original one-block hole semantics. */
static int
records(struct volume *fs, const uint8_t *r, unsigned count, uint64_t logical,
    uint64_t *disk, unsigned *run)
{
	return records_run(fs, r, count, logical, disk, run, false);
}

/* The inode root and internal BMA3 nodes use split key/pointer arrays.
 * Pointers follow the full key capacity, not just the keys in use. */
static int
map_tree_run(struct volume *fs, struct node *n, const uint8_t *p,
    unsigned forklen, uint64_t logical, uint64_t *disk, unsigned *run,
    bool bounded)
{
	*disk = 0;
	if (forklen < 20)
		return EIO;
	unsigned level = be16dec(p), count = be16dec(p + 2),
		 cap = (forklen - 4) / 16;
	if (!level || level > 9)
		return EIO;
	p += 4;
	uint8_t *buf = NULL;
	int e = EIO;
	while (level) {
		if (!count || count > cap)
			goto out;
		unsigned i = 0;
		while (i < count && be64dec(p + i * 8) <= logical)
			i++;
		if (!i) {
			if (bounded)
				*run = MIN((uint64_t)*run, be64dec(p) - logical);
			e = 0;
			goto out;
		}
		/*
		 * Retain the nearest following subtree boundary from each
		 * ancestor. A hole at the end of a leaf may end at a key
		 * belonging to a different parent.
		 */
		if (bounded && i < count)
			*run = MIN((uint64_t)*run, be64dec(p + i * 8) - logical);
		uint64_t ptr = be64dec(p + 8 * (cap + i - 1)), block;
		if (physical(fs, ptr, &block) || !block)
			goto out;
		if (buf)
			g_free(buf);
		buf = NULL;
		e = metadata(fs, block, &buf);
		if (e)
			return e;
		atomic_add_64(&tree_reads, 1);
		e = EIO;
		level--;
		unsigned hdr = fs->v4 ? 24 : 72;
		if (be16dec(buf + 4) != level ||
		    be32dec(buf) != (fs->v4 ? 0x424d4150 : 0x424d4133))
			goto out;
		if (!fs->v4 && (
		    be64dec(buf + 24) != block * (fs->bs / 512) ||
		    memcmp(buf + 40, fs->uuid, 16) ||
		    be64dec(buf + 56) != n->ino || !valid_crc(buf, fs->bs, 64)))
			goto out;
		count = be16dec(buf + 6);
		cap = (fs->bs - hdr) / 16;
		p = buf + hdr;
	}
	if (count && count <= cap)
		e = records_run(fs, p, count, logical, disk, run, bounded);
out:
	if (buf)
		g_free(buf);
	return e;
}

static int
map_tree(struct volume *fs, struct node *n, const uint8_t *p, unsigned forklen,
    uint64_t logical, uint64_t *disk, unsigned *run)
{
	return map_tree_run(fs, n, p, forklen, logical, disk, run, false);
}

/*
 * The V4 transaction writer can change only one extent, or one gap, at
 * a time. Include unwritten allocations beyond EOF and keys of later
 * BMAP branches when calculating the safe window.
 */
static int
v4_write_window(struct volume *fs, struct node *n, uint64_t logical,
    unsigned *run)
{
	const uint8_t *fork = n->data + 100;
	uint64_t disk = 0;

	*run = UINT32_MAX;
	if (n->data[5] == EXTENTS)
		return records_run(fs, fork, n->count, logical, &disk, run, true);
	if (n->data[5] == BTREE)
		return map_tree_run(fs, n, fork, n->forklen, logical, &disk, run,
		    true);
	return EIO;
}

static int
map_run(struct volume *fs, struct node *n, uint64_t logical, uint64_t *disk,
	unsigned *run)
{
	*disk = 0;
	const uint8_t *p = n->data + (fs->v4 ? 100 : CORE);
	if (n->data[5] == EXTENTS)
		return records(fs, p, n->count, logical, disk, run);
	if (n->data[5] != BTREE)
		return EIO;
	return map_tree(fs, n, p, n->forklen, logical, disk, run);
}
static int
map_block(struct volume *fs, struct node *n, uint64_t logical, uint64_t *disk)
{
	unsigned run;
	return map_run(fs, n, logical, disk, &run);
}
