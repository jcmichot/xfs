/* SPDX-License-Identifier: BSD-2-Clause
 * Gather two adjacent pages into an ordered array of 16-byte entries.
 * Internal pages use separate key and pointer arrays on disk. A full
 * internal insertion carries its final key/pointer outside the page. */
/* A right neighbour across a parent boundary has a new minimum.
 * Locate the first ancestor with a successor and stage the left spine
 * of that subtree. Validate horizontal links against the original path. */
static int bm_successor(struct volume *fs, struct changes *c, uint8_t *ip,
			unsigned level, uint64_t *child, unsigned *pivot)
{
	unsigned height = be16dec(ip + CORE);
	uint64_t child_pointer = 0, key = 0;
	for (unsigned l = level + 1; l <= height; l++) {
		bool root = l == height;
		uint8_t *p = root ? ip + CORE : c->path[l].page;
		unsigned index = c->slot[l] + 1;
		if (index >= be16dec(p + (root ? 2 : 6)))
			continue;
		unsigned cap = root ? (root_space(ip) - 4) / 16 : BM_LIMIT;
		uint8_t *keys = p + (root ? 4 : 72);
		child_pointer = be64dec(keys + 8 * (cap + index));
		key = be64dec(keys + 8 * index);
		*pivot = l;
		break;
	}
	if (!child_pointer)
		return EIO;
	for (unsigned l = *pivot - 1; l > level; l--) {
		struct bm_frame *f = &c->path[10 + l], *old = &c->path[l];
		uint64_t disk;
		if (f->page || physical(fs, child_pointer, &disk) || !disk ||
		    be64dec(old->page + 16) != child_pointer ||
		    owner_check(fs, disk, 1, be64dec(ip + 152), BM_OWNER))
			return EIO;
		int e = read_block(fs, disk, &f->page);
		if (e)
			return e;
		uint8_t *p = f->page;
		f->disk = disk;
		if (be32dec(p) != 0x424d4133 || be16dec(p + 4) != l ||
		    !be16dec(p + 6) || be16dec(p + 6) > BM_LIMIT ||
		    be64dec(p + 8) != encoded_fsb(fs, old->disk) ||
		    be64dec(p + 24) != disk * 8 ||
		    memcmp(p + 40, old->page + 40, 24) ||
		    !valid_crc(p, BS, 64) || be64dec(BK(p, 0)) != key)
			return EIO;
		child_pointer = be64dec(BP(p, 0));
	}
	*child = child_pointer;
	return 0;
}

static int bm_spread(struct volume *fs, struct changes *c, uint8_t *ip,
		     unsigned level, bool insert, uint64_t lastkey,
		     uint64_t lastptr, bool *done)
{
	unsigned height = be16dec(ip + CORE);
	bool root = level + 1 == height;
	struct bm_frame *parent = &c->path[level + 1],
			*side = &c->path[10 + level];
	uint8_t *base = root ? ip + CORE : parent->page;
	uint8_t *keys = base + (root ? 4 : 72);
	unsigned cap = root ? (root_space(ip) - 4) / 16 : BM_LIMIT;
	uint8_t *ptrs = keys + 8 * cap;
	unsigned nr = be16dec(base + (root ? 2 : 6)), slot = c->slot[level + 1];
	uint8_t *p = level ? c->path[level].page : c->bm;
	uint64_t disk = level ? c->path[level].disk : c->bm_disk;
	unsigned n = be16dec(p + 6) + insert;
	if (!nr || nr > cap || slot >= nr || be64dec(ptrs + 8 * slot) != encoded_fsb(fs, disk) ||
	    side->page)
		return EIO;
	for (unsigned dir = 0; dir < 2; dir++) {
		bool forward = dir != 0;
		bool across = !forward && !slot;
		uint64_t sibling_pointer, sibling;
		unsigned pivot = 0;
		if (forward && slot + 1 >= nr) {
			if (root || be64dec(parent->page + 16) == UINT64_MAX)
				continue;
			int e =
			    bm_successor(fs, c, ip, level, &sibling_pointer, &pivot);
			if (e)
				return e;
		} else if (across) {
			if (root || be64dec(parent->page + 8) == UINT64_MAX)
				continue;
			int e = previous_child(fs, parent, level,
					       be64dec(ip + 152), &sibling_pointer);
			if (e)
				return e;
		} else
			sibling_pointer =
			    be64dec(ptrs + 8 * (forward ? slot + 1 : slot - 1));
		if (physical(fs, sibling_pointer, &sibling) || !sibling ||
		    be64dec(p + (forward ? 16 : 8)) != sibling_pointer ||
		    owner_check(fs, sibling, 1, be64dec(ip + 152), BM_OWNER))
			return EIO;
		uint8_t *q;
		int e = read_block(fs, sibling, &q);
		if (e)
			return e;
		unsigned m = be16dec(q + 6);
		if (!m || m > BM_LIMIT || be32dec(q) != 0x424d4133 ||
		    be16dec(q + 4) != level ||
		    be64dec(q + (forward ? 8 : 16)) != encoded_fsb(fs, disk) ||
		    be64dec(q + 24) != sibling * 8 ||
		    memcmp(q + 40, p + 40, 24) || !valid_crc(q, BS, 64)) {
			g_free(q);
			return EIO;
		}
		unsigned total = n + m;
		if (total > 2 * BM_LIMIT || total < BM_LIMIT - 1 ||
		    (!insert && m <= n)) {
			g_free(q);
			continue;
		}
		uint8_t *entries = g_malloc(total * 16, M_WAITOK);
		uint8_t *left = forward ? p : q, *right = forward ? q : p;
		unsigned old = forward ? n : m, cut = total / 2;
		for (unsigned i = 0; i < total; i++) {
			uint8_t *src = i < old ? left : right,
				*rec = entries + 16 * i;
			unsigned j = i < old ? i : i - old;
			if (!level)
				memcpy(rec, BK(src, 2 * j), 16);
			else if (j == BM_LIMIT) {
				be64enc(rec, lastkey);
				be64enc(rec + 8, lastptr);
			} else {
				memcpy(rec, BK(src, j), 8);
				memcpy(rec + 8, BP(src, j), 8);
			}
			if (i && be64dec(rec) <= be64dec(rec - 16)) {
				g_free(entries);
				g_free(q);
				return EIO;
			}
		}
		for (unsigned i = 0; i < total; i++) {
			uint8_t *dst = i < cut ? left : right,
				*rec = entries + 16 * i;
			unsigned j = i < cut ? i : i - cut;
			if (!level)
				memcpy(BK(dst, 2 * j), rec, 16);
			else {
				memcpy(BK(dst, j), rec, 8);
				memcpy(BP(dst, j), rec + 8, 8);
			}
		}
		g_free(entries);
		be16enc(left + 6, cut);
		be16enc(right + 6, total - cut);
		side->page = q;
		side->disk = sibling;
		side->dirty = true;
		if (level)
			c->path[level].dirty = true;
		uint64_t separator = be64dec(right + 72) >> (level ? 0 : 9);
		if (pivot) {
			for (unsigned l = level + 1; l < pivot; l++) {
				struct bm_frame *f = &c->path[10 + l];
				be64enc(BK(f->page, 0), separator);
				f->dirty = true;
			}
			unsigned at = c->slot[pivot] + 1;
			if (pivot == height) {
				be64enc(ip + CORE + 4 + 8 * at, separator);
				c->root_dirty = true;
			} else {
				be64enc(BK(c->path[pivot].page, at), separator);
				c->path[pivot].dirty = true;
			}
		} else if (forward) {
			be64enc(keys + 8 * (slot + 1), separator);
			if (root)
				c->root_dirty = true;
			else
				parent->dirty = true;
		} else
			set_minimum(c, ip, level + 1, separator);
		*done = true;
		return 0;
	}
	return 0;
}
