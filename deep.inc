/* SPDX-License-Identifier: BSD-2-Clause
 * Descend by logical block and retain the ancestor pages.
 * Keep the next subtree boundary to reject overlapping inserts.
 */
static int
deep_leaf(struct volume *fs, struct node *n, struct changes *c, unsigned add)
{
	const uint8_t *keys = n->data + CORE + 4;
	unsigned level = be16dec(keys - 4), nr = be16dec(keys - 2);
	unsigned cap = (n->forklen - 4) / 16;
	if (!level || level > 9 || (!c->hole && !c->shrink) || c->cow ||
	    n->count >= (1ULL << 48) - 1)
		return EOPNOTSUPP;
	while (level) {
		if (!nr || nr > cap)
			return EIO;
		unsigned slot = nr - 1;
		if (!c->shrink || c->punch) {
			while (slot && be64dec(keys + slot * 8) > c->logical)
				slot--;
			if (slot + 1 < nr)
				c->upper = be64dec(keys + 8 * (slot + 1));
		}
		c->slot[level] = slot;
		uint64_t lower = be64dec(keys + 8 * slot);
		uint64_t ptr = be64dec(keys + 8 * (cap + slot)), disk;
		if ((c->punch && lower > c->logical) ||
		    (c->upper && (uint64_t)c->logical + add > c->upper) ||
		    physical(fs, ptr, &disk) || !disk ||
		    owner_check(fs, disk, 1, n->ino, BM_OWNER))
			return EOPNOTSUPP;
		if (c->bm) {
			c->path[level].page = c->bm;
			c->path[level].disk = c->bm_disk;
		}
		c->bm = NULL;
		int e = read_block(fs, disk, &c->bm);
		if (e)
			return e;
		c->bm_disk = disk;
		const uint8_t *p = c->bm;
		level--;
		if (be32dec(p) != 0x424d4133 || be16dec(p + 4) != level ||
		    (c->shrink && !c->punch && be64dec(p + 16) != UINT64_MAX) ||
		    be64dec(p + 24) != disk * 8 ||
		    memcmp(p + 40, fs->uuid, 16) || be64dec(p + 56) != n->ino ||
		    !valid_crc(p, BS, 64))
			return EIO;
		keys = p + 72;
		cap = BM_LIMIT;
		nr = be16dec(p + 6);
		if ((level ? be64dec(keys) : be64dec(keys) >> 9) != lower)
			return EIO;
	}
	if (!nr || nr > cap || nr > n->count)
		return EOPNOTSUPP;
	if (nr == cap && !c->shrink) {
		uint8_t *wide = g_malloc(2 * BS, M_WAITOK);
		memcpy(wide, c->bm, BS);
		g_free(c->bm);
		c->bm = wide;
	}
	c->leaf_count = nr;
	return 0;
}
