/* SPDX-License-Identifier: BSD-2-Clause */
/* Decode XFS bmbt records (1 state, 54 offset, 52 start, 21 length bits).
 * A zero mapping denotes a hole or an unwritten allocation. */
static int
records(struct volume *fs, const uint8_t *r, unsigned count, uint64_t logical,
	uint64_t *disk, unsigned *run)
{
	for (unsigned i = 0; i < count; i++, r += 16) {
		uint64_t a = be64dec(r), b = be64dec(r + 8);
		uint64_t start = (a & INT64_MAX) >> 9;
		uint64_t fsb = ((a & 511) << 43) | (b >> 21);
		uint32_t len = b & 0x1fffff;
		if (!len)
			return EIO;
		if (logical < start)
			break;
		if (logical - start >= len)
			continue;
		if (a >> 63)
			break;
		*run = len - (logical - start);
		if ((fsb & ((1U << fs->aglog) - 1)) + len > fs->agsize ||
		    physical(fs, fsb + logical - start, disk) || !*disk)
			return EIO;
		break;
	}
	if (!*disk)
		atomic_add_64(&holes, 1);
	return 0;
}

/* The inode root and internal BMA3 nodes use split key/pointer arrays.
 * Pointers follow the full key capacity, not just the keys in use. */
static int
map_tree(struct volume *fs, struct node *n, const uint8_t *p, unsigned forklen,
	 uint64_t logical, uint64_t *disk, unsigned *run)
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
			e = 0;
			goto out;
		}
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
		if (be32dec(buf) != 0x424d4133 || be16dec(buf + 4) != level ||
		    be64dec(buf + 24) != block * (fs->bs / 512) ||
		    memcmp(buf + 40, fs->uuid, 16) ||
		    be64dec(buf + 56) != n->ino || !valid_crc(buf, fs->bs, 64))
			goto out;
		count = be16dec(buf + 6);
		cap = (fs->bs - 72) / 16;
		p = buf + 72;
	}
	if (count && count <= cap)
		e = records(fs, p, count, logical, disk, run);
out:
	if (buf)
		g_free(buf);
	return e;
}

static int
map_run(struct volume *fs, struct node *n, uint64_t logical, uint64_t *disk,
	unsigned *run)
{
	*disk = 0;
	const uint8_t *p = n->data + CORE;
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
