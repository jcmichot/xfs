/* SPDX-License-Identifier: BSD-2-Clause
 * Merge adjacent siblings under one parent. Move the upper separator
 * with the rightmost entry. A final stale slot keeps the old high key
 * when the highest live entry has already been removed. */
static int join_read(struct volume *fs, struct node *n, unsigned db,
		     unsigned level, struct da_buffer *z)
{
	if (db <= DA_ROOT || db >= FREE_DB)
		return EIO;
	int e = large_page(fs, n, db, &z->disk, &z->p);
	if (e)
		return e;
	z->type = level ? 0x7800 : 0x7000;
	z->bytes = BS;
	uint8_t *p = z->p;
	unsigned nr = be16dec(p + 56);
	if (!nr || nr > MAX_CHILD || !valid_crc(p, BS, 12) ||
	    be64dec(p + 16) != z->disk * 8 || memcmp(p + 32, fs->uuid, 16) ||
	    be64dec(p + 48) != n->ino ||
	    be16dec(p + 8) != (level ? DA_NODE : DA_LEAFN) ||
	    (level ? be16dec(p + 58) != level : be16dec(p + 58) > nr))
		return EIO;
	return 0;
}
static bool join_pair(struct volume *fs, struct node *n, struct da_route *path,
		      unsigned level)
{
	struct da_buffer *up = &path->node[level + 1], left = {0}, right = {0},
			 peer = {0};
	unsigned count = be16dec(up->p + 56), slot = path->slot[level + 1];
	bool collapse = level && level + 1 == path->top && count == 2;
	if (count < 2 || (!collapse && count <= 2))
		return false;
	if (slot + 1 == count)
		slot--;
	uint8_t *at = up->p + 64 + slot * 8;
	unsigned lo = be32dec(at + 4), hi = be32dec(at + 12);
	bool ok = false;
	if (lo == hi || join_read(fs, n, lo, level, &left) ||
	    join_read(fs, n, hi, level, &right))
		goto done;
	uint8_t *a = left.p, *b = right.p;
	unsigned na = be16dec(a + 56), nb = be16dec(b + 56), next = be32dec(b);
	if (be32dec(a) != hi || be32dec(b + 4) != lo ||
	    be32dec(at) != be32dec(a + 56 + 8 * na) ||
	    be32dec(at + 8) != be32dec(b + 56 + 8 * nb) ||
	    be32dec(at) > be32dec(b + 64))
		goto done;
	if (collapse && (next || be32dec(a + 4)))
		goto done;
	unsigned used = 0;
	for (unsigned side = 0; side < 2; side++) {
		uint8_t *p = side ? b : a;
		unsigned nr = side ? nb : na;
		for (unsigned j = 0; j < nr; j++) {
			uint8_t *item = p + 64 + 8 * j;
			if (!level && !be32dec(item + 4) &&
			    !(side && j + 1 == nr))
				continue;
			if (used == MAX_CHILD)
				goto done;
			memmove(a + 64 + 8 * used++, item, 8);
		}
	}
	if (!used)
		goto done;
	memset(a + 64 + 8 * used, 0, BS - 64 - 8 * used);
	half_page(a, level, used);
	be32enc(a, next);
	if (next) {
		if (next == lo || next == hi ||
		    join_read(fs, n, next, level, &peer) ||
		    be32dec(peer.p + 4) != hi)
			goto done;
		be32enc(peer.p + 4, lo);
	}
	struct da_reservation *r = g_malloc(sizeof(*r), M_WAITOK | M_ZERO);
	r->change = (struct changes){.reserve = r->page,
				     .shrink = true,
				     .punch = true,
				     .logical = hi,
				     .second = collapse ? lo : 0,
				     .newsize = BS};
	uint8_t *ip = NULL;
	uint64_t unused;
	int e = layout_prepare(fs, n, &r->change, 0, &ip, &unused);
	if (!e) {
		if (collapse) {
			/* Keep the fixed root address and copy only its new
			 * contents. */
			memcpy(up->p + 56, a + 56, BS - 56);
		} else {
			be32enc(at, be32dec(at + 8));
			memmove(at + 8, at + 16, 8 * (count - slot - 2));
			memset(up->p + 56 + 8 * count, 0, 8);
			be16enc(up->p + 56, count - 1);
			reserve_copy(r, &left);
			if (next)
				reserve_copy(r, &peer);
		}
		reserve_copy(r, up);
	}
	ok = reserve_finish(fs, n, r, ip, e) == 0;
done:
	if (left.p)
		g_free(left.p);
	if (right.p)
		g_free(right.p);
	if (peer.p)
		g_free(peer.p);
	return ok;
}

/* Re-descend after every commit. A parent merge can enable another
 * lower merge, or make both remaining children fit in the root. */
static void join_directory(struct volume *fs, struct node *n, uint32_t hash)
{
	for (unsigned pass = 0; pass < 16 && !fs->failed; pass++) {
		uint8_t *root;
		uint64_t disk;
		if (large_page(fs, n, DA_ROOT, &disk, &root))
			return;
		struct da_route path = {0};
		bool changed = false;
		if (valid_crc(root, BS, 12) && be64dec(root + 16) == disk * 8 &&
		    !memcmp(root + 32, fs->uuid, 16) &&
		    be64dec(root + 48) == n->ino &&
		    !route_find(fs, n, root, disk, hash, &path) &&
		    !path.extend) {
			for (unsigned k = 0; k < path.top && !fs->failed; k++) {
				if (join_pair(fs, n, &path, k)) {
					changed = true;
					break;
				}
			}
		}
		route_drop(&path);
		g_free(root);
		if (!changed)
			break;
	}
}
