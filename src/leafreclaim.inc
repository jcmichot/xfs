/* SPDX-License-Identifier: BSD-2-Clause
 * Dense V5 Leaf1 directories. A data block above zero must never be
 * left empty. Refill it within the namespace transaction, or move a
 * tail singleton and remove its mapping in a separate layout commit.
 * Keep the dense Leaf1 bests array and dot entries in block zero.
 */

/* Return the sole exact hash-address slot. Duplicate addresses or a
 * mismatched hash are corruption, not an opportunity to guess. */
static uint8_t *
leaf1_address(uint8_t *root, unsigned db, unsigned off,
    struct componentname *cn)
{
	uint8_t *found = NULL;
	uint32_t address = db * (BS / 8) + off / 8, hash = name_hash(cn);
	for (unsigned j = 0; j < be16dec(root + 56); j++) {
		uint8_t *r = root + 64 + 8 * j;
		if (be32dec(r + 4) != address)
			continue;
		if (found || be32dec(r) != hash)
			return NULL;
		found = r;
	}
	return found;
}

/* A last-entry unlink in a nonzero data page needs a donor. The
 * destination data and Leaf1 index are already private transaction
 * images. Add just one checked donor page to the existing journal. */
static int
leaf1_refill(struct volume *fs, struct node *n, struct block_image *b,
    struct leaf_image *l)
{
	uint8_t *root = l->page;
	uint8_t *best = root + BS - 4 - 2 * l->pages;
	if (!l->db || be16dec(b->page + 50) != BS - 64)
		return EIO;
	for (unsigned db = l->pages; db-- > 0;) {
		if (db == l->db || be16dec(best + 2 * db) == UINT16_MAX)
			continue;
		uint8_t *source;
		uint64_t disk;
		int e = large_page(fs, n, db, &disk, &source);
		if (e)
			return e;
		if (!da_valid_data(fs, n, disk, source) || da_rescan(source) ||
		    be16dec(source + 50) != be16dec(best + 2 * db)) {
			g_free(source);
			return EIO;
		}
		unsigned live = 0, off = 0;
		for (unsigned j = 64; j < BS;) {
			uint8_t *r = source + j;
			if (be16dec(r) == 0xffff) {
				j += be16dec(r + 2);
				continue;
			}
			live++;
			if (!off && da_movable(r, l->avoid_name))
				off = j;
			j += roundup2(12 + r[8], 8);
		}
		if (live < 2 || !off) {
			g_free(source);
			continue;
		}
		uint8_t *r = source + off;
		struct componentname cn = {.cn_nameptr = (char *)r + 9,
		    .cn_namelen = r[8]};
		uint8_t *item = leaf1_address(root, db, off, &cn);
		unsigned pos;
		if (!item || l->used >= nitems(l->extra)) {
			g_free(source);
			return EIO;
		}
		e = da_place(b->page, &cn, be64dec(r), r[9 + r[8]], &pos);
		if (!e) {
			da_unused(source, off, roundup2(12 + r[8], 8));
			e = da_rescan(source);
		}
		if (e) {
			g_free(source);
			return e;
		}
		be32enc(item + 4, l->db * (BS / 8) + pos / 8);
		be16enc(best + 2 * db, be16dec(source + 50));
		be16enc(best + 2 * l->db, be16dec(b->page + 50));
		l->extra[l->used++] = (struct da_buffer){source, disk, 0x5800, BS};
		return 0;
	}
	/* Preserve the name if no supported donor exists. */
	return EOPNOTSUPP;
}

/* Reclaim a tail page when all its names fit in one earlier page.
 * Dropping only the final data page
 * avoids introducing holes into the existing dense Leaf1 editor.
 * This transaction changes no names or link counts. */
static bool
leaf1_compact_one(struct volume *fs, struct node *n)
{
	unsigned pages = n->size / BS;
	if (fs->failed || fs->replay || n->data[5] != EXTENTS ||
	    !empty_attribute_fork(n->data) || pages < 2 ||
	    pages > 128 || n->size % BS ||
	    be64dec(n->data + 64) != pages + 1)
		return false;
	uint8_t *root = NULL, *src = NULL, *dst = NULL;
	uint64_t rd, sd, dd;
	bool changed = false;
	unsigned db = pages - 1;
	if (large_page(fs, n, DA_ROOT, &rd, &root) ||
	    be16dec(root + 8) != DA_LEAF1 || !valid_crc(root, BS, 12) ||
	    be64dec(root + 16) != rd * 8 ||
	    memcmp(root + 32, fs->uuid, 16) ||
	    be64dec(root + 48) != n->ino ||
	    be32dec(root + BS - 4) != pages)
		goto out;
	unsigned nr = be16dec(root + 56), stale = be16dec(root + 58);
	uint8_t *best = root + BS - 4 - 2 * pages;
	if (!nr || stale > nr || 64 + 8 * nr > BS - 4 - 2 * pages)
		goto out;
	for (unsigned j = 0; j < pages; j++)
		if (be16dec(best + 2 * j) > BS - 64)
			goto out;
	if (large_page(fs, n, db, &sd, &src) ||
	    !da_valid_data(fs, n, sd, src) || da_rescan(src) ||
	    be16dec(src + 50) != be16dec(best + 2 * db))
		goto out;
	unsigned live = 0, need = 0;
	for (unsigned j = 64; j < BS;) {
		uint8_t *r = src + j;
		if (be16dec(r) == 0xffff) {
			j += be16dec(r + 2);
			continue;
		}
		if (!da_movable(r, NULL))
			goto out;
		struct componentname cn = {.cn_nameptr = (char *)r + 9,
		    .cn_namelen = r[8]};
		if (!leaf1_address(root, db, j, &cn))
			goto out;
		unsigned bytes = roundup2(12 + r[8], 8);
		live++;
		need += bytes;
		j += bytes;
	}
	if (!live)
		goto out;
	unsigned refs = 0;
	for (unsigned j = 0; j < nr; j++) {
		unsigned addr = be32dec(root + 68 + 8 * j);
		if (addr && addr / (BS / 8) >= db) {
			if (addr / (BS / 8) != db || ++refs > live)
				goto out;
		}
	}
	if (refs != live)
		goto out;
	unsigned target = 0;
	while (target < db && be16dec(best + 2 * target) < need)
		target++;
	if (target == db || large_page(fs, n, target, &dd, &dst) ||
	    !da_valid_data(fs, n, dd, dst) || da_rescan(dst) ||
	    be16dec(dst + 50) != be16dec(best + 2 * target))
		goto out;
	/* All buffers remain private until the layout commit. Rebuild only
	 * addresses of live names in the tail; their hashes and inodes stay
	 * unchanged, even for equal hashes. */
	for (unsigned j = 64; j < BS;) {
		uint8_t *r = src + j;
		if (be16dec(r) == 0xffff) {
			j += be16dec(r + 2);
			continue;
		}
		struct componentname cn = {.cn_nameptr = (char *)r + 9,
		    .cn_namelen = r[8]};
		uint8_t *item = leaf1_address(root, db, j, &cn);
		unsigned pos;
		if (!item || da_place(dst, &cn, be64dec(r), r[9 + r[8]], &pos))
			goto out;
		be32enc(item + 4, target * (BS / 8) + pos / 8);
		j += roundup2(12 + r[8], 8);
	}
	be16enc(best + 2 * target, be16dec(dst + 50));
	memmove(best + 2, best, 2 * (pages - 1));
	memset(best, 0, 2);
	be32enc(root + BS - 4, pages - 1);
	struct da_reservation *a = g_malloc(sizeof(*a), M_WAITOK | M_ZERO);
	a->change = (struct changes){.reserve = a->page, .shrink = true,
	    .punch = true, .logical = db, .newsize = BS};
	uint8_t *ip = NULL;
	uint64_t unused;
	int e = layout_prepare(fs, n, &a->change, 0, &ip, &unused);
	if (!e) {
		be64enc(ip + 56, (uint64_t)db * BS);
		memcpy(reserve_page(a, rd, 0x6800)->p, root, BS);
		memcpy(reserve_page(a, dd, 0x5800)->p, dst, BS);
	}
	changed = reserve_finish(fs, n, a, ip, e) == 0;
out:
	if (root)
		g_free(root);
	if (src)
		g_free(src);
	if (dst)
		g_free(dst);
	return changed;
}

/* The caller holds inode_lock and the directory's vnode lock. Any
 * unsupported optional reclamation leaves the existing namespace intact. */
static void
compact_leaf1_tail(struct volume *fs, struct node *n)
{
	for (unsigned pass = 0; pass < 128; pass++)
		if (!leaf1_compact_one(fs, n))
			break;
}
