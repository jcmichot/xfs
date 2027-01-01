/* SPDX-License-Identifier: BSD-2-Clause
 * Remove one block from a directory mapping. Keep both residual extents
 * in disk order in the owner tree and in logical order in the BMAP leaf.
 * The caller commits private copies only after all edits succeed. */
static int dir_cut(struct volume *fs, struct changes *c, struct ranges *ranges,
		   uint8_t *ip, uint8_t *bm, unsigned db)
{
	unsigned nr = be16dec(bm + 6);
	if (!nr || nr > BM_LIMIT)
		return EIO;
	for (unsigned i = 0; i < nr; i++) {
		uint8_t *ex = bm + 72 + 16 * i;
		uint64_t key = be64dec(ex), val = be64dec(ex + 8),
			 disk = val >> 21, start = key >> 9;
		unsigned len = val & 0x1fffff;
		if (db < start || db >= start + len)
			continue;
		if ((key & 511) || disk < c->base ||
		    disk - c->base + len > fs->agsize || !be64dec(ip + 64) ||
		    owner_check(fs, disk, len, be64dec(ip + 152), start))
			return EOPNOTSUPP;
		unsigned left = db - start, right = len - left - 1,
			 nrmap = be16dec(c->rmap + 6);
		int delta = (left != 0) + (right != 0) - 1;
		if ((delta > 0 && (nr == BM_LIMIT || nrmap >= RMAP_MAX)) ||
		    (delta < 0 && nr <= BM_LIMIT / 2) ||
		    (!i && !left && bm != c->bm))
			return EOPNOTSUPP;
		for (unsigned j = 0; j < nrmap; j++) {
			uint8_t *rm = c->rmap + 56 + 24 * j;
			if (be32dec(rm) != disk - c->base ||
			    be32dec(rm + 4) != len ||
			    be64dec(rm + 8) != be64dec(ip + 152) ||
			    be64dec(rm + 16) != start)
				continue;
			int e = return_range(ranges, disk - c->base + left, 1);
			if (e)
				return e;
			if (delta) {
				memmove(ex + 16 * (1 + delta), ex + 16,
					16 * (nr - i - 1));
				memmove(rm + 24 * (1 + delta), rm + 24,
					24 * (nrmap - j - 1));
				if (delta < 0) {
					memset(bm + 72 + 16 * (nr - 1), 0, 16);
					memset(c->rmap + 56 + 24 * (nrmap - 1),
					       0, 24);
				}
				be16enc(bm + 6, nr + delta);
				be16enc(c->rmap + 6, nrmap + delta);
				be64enc(ip + 24, be64dec(ip + 24) + delta);
			}
			if (left) {
				be64enc(ex + 8, (disk << 21) | left);
				be32enc(rm + 4, left);
				ex += 16;
				rm += 24;
			}
			if (right) {
				disk += left + 1;
				be64enc(ex, ((uint64_t)db + 1) << 9);
				be64enc(ex + 8, (disk << 21) | right);
				be32enc(rm, disk - c->base);
				be32enc(rm + 4, right);
				be64enc(rm + 8, be64dec(ip + 152));
				be64enc(rm + 16, db + 1);
			}
			be64enc(ip + 64, be64dec(ip + 64) - 1);
			be64enc(c->ag + 144, be64dec(c->ag + 144) + 1);
			if (!i && !left)
				update_minimum(c, ip);
			return 0;
		}
		return EOPNOTSUPP;
	}
	return ENOENT;
}

/* Data and summary blocks can be in separate leaves. The second leaf
 * uses the existing right-hand log slot and cannot change its minimum. */
static int dir_punch(struct volume *fs, struct node *n, struct changes *c,
		     struct ranges *ranges, uint8_t *ip)
{
	int e = dir_cut(fs, c, ranges, ip, c->bm, c->logical);
	if (e || !c->second)
		return e;
	e = dir_cut(fs, c, ranges, ip, c->bm, c->second);
	if (e != ENOENT)
		return e;
	struct changes *other = g_malloc(sizeof(*other), M_WAITOK | M_ZERO);
	other->shrink = other->punch = true;
	other->logical = c->second;
	e = deep_leaf(fs, n, other, 0);
	if (!e && other->bm_disk != c->bm_disk) {
		c->right = other->bm;
		c->right_disk = other->bm_disk;
		other->bm = NULL;
		e = dir_cut(fs, c, ranges, ip, c->right, c->second);
	} else if (!e)
		e = EIO;
	if (other->bm)
		g_free(other->bm);
	for (unsigned i = 1; i <= 9; i++)
		if (other->path[i].page)
			g_free(other->path[i].page);
	g_free(other);
	return e;
}
