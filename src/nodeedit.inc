/* SPDX-License-Identifier: BSD-2-Clause
 * XDD3 entries cannot be moved by compaction without updating all
 * referencing leaves. Coalesce only free records and keep the three
 * largest free regions in the data header.
 */
static bool
da_valid_data(struct volume *fs, struct node *n, uint64_t disk, uint8_t *p)
{
	return be32dec(p) == 0x58444433 && valid_crc(p, BS, 4) &&
	       be64dec(p + 8) == disk * 8 && !memcmp(p + 24, fs->uuid, 16) &&
	       be64dec(p + 40) == n->ino;
}

static void
da_unused(uint8_t *p, unsigned off, unsigned len)
{
	be16enc(p + off, 0xffff);
	be16enc(p + off + 2, len);
	be16enc(p + off + len - 2, off);
}

static int
da_rescan(uint8_t *p)
{
	memset(p + 48, 0, 12);
	for (unsigned off = 64; off < BS;) {
		unsigned start = off;
		bool unused = be16dec(p + off) == 0xffff;
		do {
			if (!unused && BS - off < 16)
				return EIO;
			unsigned size = unused ? be16dec(p + off + 2)
					       : roundup2(12 + p[off + 8], 8);
			if (size < 8 || size % 8 || size > BS - off ||
			    be16dec(p + off + size - 2) != off)
				return EIO;
			off += size;
		} while (unused && off < BS && be16dec(p + off) == 0xffff);
		if (!unused)
			continue;
		unsigned len = off - start;
		da_unused(p, start, len);
		for (unsigned j = 0; j < 3; j++) {
			uint8_t *best = p + 48 + 4 * j;
			if (len <= be16dec(best + 2))
				continue;
			memmove(best + 4, best, 4 * (2 - j));
			be16enc(best, start);
			be16enc(best + 2, len);
			break;
		}
	}
	return 0;
}

static int
da_place(uint8_t *p, struct componentname *cn, uint64_t ino, unsigned type,
	 unsigned *where)
{
	unsigned pos = be16dec(p + 48), len = be16dec(p + 50),
		 step = roundup2(12 + cn->cn_namelen, 8);
	if (len < step)
		return ENOSPC;
	if (pos < 64 || pos % 8 || len % 8 || pos + len > BS ||
	    be16dec(p + pos) != 0xffff || be16dec(p + pos + 2) != len ||
	    be16dec(p + pos + len - 2) != pos)
		return EIO;
	uint8_t *r = p + pos;
	memset(r, 0, step);
	be64enc(r, ino);
	r[8] = cn->cn_namelen;
	memcpy(r + 9, cn->cn_nameptr, r[8]);
	r[9 + r[8]] = type;
	be16enc(r + step - 2, pos);
	if (len > step)
		da_unused(p, pos + step, len - step);
	*where = pos;
	return da_rescan(p);
}

/* Select an ordinary name, never dot/dotdot, nor a rename destination
 * whose physical address must remain stable in the staged operation.
 * The caller has validated the complete record/tag chain. */
static bool
da_movable(const uint8_t *r, const struct componentname *avoid)
{
	unsigned len = r[8];
	if (!len || (r[9] == '.' &&
	    (len == 1 || (len == 2 && r[10] == '.'))))
		return false;
	if (avoid && len == avoid->cn_namelen &&
	    !memcmp(r + 9, avoid->cn_nameptr, len))
		return false;
	unsigned type = r[9 + len];
	return type == XFT_REG || type == XFT_SYMLINK || type == XFT_DIR;
}

/*
 * A LeafN cannot be removed independently of its parent and siblings.
 * Preserve its last hash as a stale separator when the final live name
 * is removed. Reuse stale slots before a later insertion, without
 * growing the leaf or inventing a missing hash.
 */
static int
da_compact_stale(uint8_t *leaf, unsigned *live)
{
	unsigned count = be16dec(leaf + 56), stale = be16dec(leaf + 58);
	if (!count || count > 504 || stale > count)
		return EIO;
	unsigned output = 0;
	for (unsigned slot = 0; slot < count; slot++) {
		const uint8_t *record = leaf + 64 + 8 * slot;
		if (slot && be32dec(record) < be32dec(record - 8))
			return EIO;
		if (!be32dec(record + 4))
			continue;
		if (output != slot)
			memmove(leaf + 64 + 8 * output, record, 8);
		output++;
	}
	if (output != count - stale)
		return EIO;
	memset(leaf + 64 + 8 * output, 0, 8 * (count - output));
	be16enc(leaf + 56, output);
	be16enc(leaf + 58, 0);
	*live = output;
	return 0;
}

/* Resolve hash collisions against the full entry and its inode. All
 * edits are on private copies until the caller logs one transaction. */
static int
da_modify(struct volume *fs, struct node *n, struct block_image *b,
	  struct leaf_image *l, struct componentname *from,
	  struct componentname *to, uint64_t ino, unsigned type)
{
	uint8_t *root = l->page, *space, *child = NULL;
	unsigned pages = n->size / BS, children = be16dec(root + 56);
	if (!children || children > MAX_CHILD || be16dec(root + 58) != 1 ||
	    pages > (BS - 64) / 2 - 1 ||
	    be64dec(n->data + 64) !=
		pages + children + 2 + (n->data[5] == BTREE))
		return EOPNOTSUPP;
	int e = da_page(fs, n, l, FREE_DB, 0, &space);
	if (e)
		return e;
	if (be32dec(space + 48) || be32dec(space + 52) != pages ||
	    be32dec(space + 56) != pages)
		return EIO;
	uint32_t hash = name_hash(from);
	unsigned slot, j = 0, nr = 0, db = 0, pos = 0;
	for (slot = 0; slot < children; slot++) {
		uint8_t *key = root + 64 + 8 * slot;
		if (be32dec(key) < hash)
			continue;
		if ((e = da_page(fs, n, l, be32dec(key + 4), 0, &child)))
			return e;
		nr = be16dec(child + 56);
		if (!nr || nr > 504 || be16dec(child + 58) > nr ||
		    be32dec(child + 56 + 8 * nr) != be32dec(key))
			return EOPNOTSUPP;
		for (j = 0; j < nr; j++) {
			uint8_t *rec = child + 64 + 8 * j;
			unsigned addr = be32dec(rec + 4);
			if (be32dec(rec) != hash || !addr)
				continue;
			db = addr / (BS / 8);
			pos = addr % (BS / 8) * 8;
			if (db >= pages || pos < 64 || pos + 16 > BS ||
			    map_block(fs, n, db, &b->disk) || !b->disk ||
			    owner_check(fs, b->disk, 1, n->ino, db))
				return EIO;
			if ((e = read_block(fs, b->disk, &b->page)))
				return e;
			if (!da_valid_data(fs, n, b->disk, b->page))
				return EIO;
			uint8_t *r = b->page + pos;
			if (be64dec(r) == ino && r[8] == from->cn_namelen &&
			    pos + 12 + r[8] <= BS &&
			    !memcmp(r + 9, from->cn_nameptr, r[8]) &&
			    r[9 + r[8]] == (type))
				goto found;
			g_free(b->page);
			b->page = NULL;
		}
		g_free(child);
		memset(&l->extra[--l->used], 0, sizeof(struct da_buffer));
		if (be32dec(key) > hash)
			break;
	}
	return ENOENT;
found:;
	unsigned step = roundup2(12 + from->cn_namelen, 8);
	if (be16dec(b->page + pos + step - 2) != pos)
		return EIO;
	da_unused(b->page, pos, step);
	if ((e = da_rescan(b->page)))
		return e;
	be16enc(space + 64 + 2 * db, be16dec(b->page + 50));
	if (nr == 1) {
		/* Keep the separator until the leaf can be reclaimed with
		 * its parent. A subsequent insert may reuse this slot. */
		be32enc(child + 68, 0);
		be16enc(child + 58, 1);
	} else {
		nr--;
		memmove(child + 64 + 8 * j, child + 72 + 8 * j, 8 * (nr - j));
		memset(child + 64 + 8 * nr, 0, 8);
		be16enc(child + 56, nr);
		be32enc(root + 64 + 8 * slot, be32dec(child + 56 + 8 * nr));
	}
	l->node = true;
	if (!to)
		return 0;

	/* A longer name may need another existing page. */
	uint8_t *data = b->page;
	unsigned need = roundup2(12 + to->cn_namelen, 8);
	if (be16dec(data + 50) < need) {
		for (db = 0; db < pages && be16dec(space + 64 + 2 * db) < need;
		     db++) {
		}
		if (db == pages)
			return ENOSPC;
		struct da_buffer *z = &l->extra[l->used++];
		z->type = 0x5800;
		z->bytes = BS;
		if (map_block(fs, n, db, &z->disk) || !z->disk ||
		    owner_check(fs, z->disk, 1, n->ino, db))
			return EIO;
		if ((e = read_block(fs, z->disk, &z->p)))
			return e;
		data = z->p;
		if (!da_valid_data(fs, n, z->disk, data))
			return EIO;
	}
	if ((e = da_place(data, to, ino, type, &pos)))
		return e;
	be16enc(space + 64 + 2 * db, be16dec(data + 50));
	hash = name_hash(to);
	unsigned dst = 0;
	while (dst + 1 < children && be32dec(root + 64 + 8 * dst) < hash)
		dst++;
	if (dst != slot) {
		if ((e = da_page(fs, n, l, be32dec(root + 68 + 8 * dst), 0,
				 &child)))
			return e;
		nr = be16dec(child + 56);
		if (!nr || nr > 504 || be16dec(child + 58) > nr ||
		    be32dec(child + 56 + 8 * nr) !=
			be32dec(root + 64 + 8 * dst))
			return EOPNOTSUPP;
	}
	if ((e = da_compact_stale(child, &nr)))
		return e;
	if (nr >= 504)
		return ENOSPC;
	j = nr;
	while (j && be32dec(child + 56 + 8 * j) > hash) {
		memcpy(child + 64 + 8 * j, child + 56 + 8 * j, 8);
		j--;
	}
	be32enc(child + 64 + 8 * j, hash);
	be32enc(child + 68 + 8 * j, (db * BS + pos) / 8);
	be16enc(child + 56, nr + 1);
	be32enc(root + 64 + 8 * dst, be32dec(child + 64 + 8 * nr));
	return 0;
}
