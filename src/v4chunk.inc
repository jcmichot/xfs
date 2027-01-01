/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * V4 uses complete chunks of 64 inodes, with one INOBT record per chunk.
 * The first page is logged with the newly claimed inode. The remaining
 * pages are still free space until COMMIT. Initialize them before the
 * log barrier so that recovery cannot publish uninitialized inodes.
 */
static void
v4_empty_inodes(struct volume *fs, uint8_t *page)
{
	memset(page, 0, BS);
	for (unsigned off = 0; off < BS; off += fs->isize) {
		uint8_t *p = page + off;
		be16enc(p, 0x494e);
		p[4] = 2;
		be32enc(p + 92, arc4random());
		be32enc(p + 96, UINT32_MAX);
	}
}

static int
v4_prepare_chunk(struct v4_tx *tx)
{
	struct volume *fs = tx->fs;
	uint8_t *page = g_malloc(BS, M_WAITOK);
	int e = 0;
	for (unsigned i = 1; i < (64U >> fs->inoplog) && !e; i++) {
		v4_empty_inodes(fs, page);
		e = g_write_data(fs->cp, (tx->chunk + i) * BS, page, BS);
	}
	g_free(page);
	return e;
}

static int
v4_add_chunk(struct v4_tx *tx, unsigned ag, uint8_t *agi, uint8_t *sb,
	     uint8_t **record)
{
	struct volume *fs = tx->fs;
	unsigned len = 64U >> fs->inoplog;
	uint64_t count = be64dec(sb + 128), available = be64dec(sb + 136);
	if (be32dec(agi + 16) > UINT32_MAX - 64 || be32dec(sb + 180) > len ||
	    tx->chunk)
		return EOPNOTSUPP;
	if (count > (fs->blocks << fs->inoplog) || available > count || sb[127] > 100)
		return EIO;
	if (sb[127] && count + 64 > ((fs->blocks * sb[127] / 100) << fs->inoplog))
		return ENOSPC;

	/* Allocate an exactly sized, AG-aligned chunk; a suitable 4-block
	 * extent is enough for 64 256-byte inodes. Leave unused prefix and
	 * suffix in the paired indexes, rather than over-allocating seven
	 * blocks and freeing the edges in separate tree operations. */
	uint64_t block;
	int e = v4_space_with_alignment(tx, ag, len, len, &block, false);
	if (e)
		return e;
	uint64_t start = (block % fs->agsize) << fs->inoplog;
	if (start + 64 > (1ULL << 32))
		return EOVERFLOW;
	uint8_t *first;
	if ((e = v4_get(tx, block * 8, 0x4000, &first)))
		return e;
	v4_empty_inodes(fs, first);
	tx->chunk = block;
	if ((e = v4_ib_insert(tx, ag, agi, start, record)))
		return e;
	be32enc(agi + 16, be32dec(agi + 16) + 64);
	be32enc(agi + 28, 64);
	be32enc(agi + 32, start);
	be64enc(sb + 128, count + 64);
	be64enc(sb + 136, available + 64);

	return 0;
}
