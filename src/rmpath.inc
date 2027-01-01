/* SPDX-License-Identifier: BSD-2-Clause
 * Long RMAP trees. Keep one page per level instead of flattening an AG.
 * Index zero is the selected leaf. New right siblings follow the path.
 */
static void rm_key(uint8_t *, const uint8_t *, bool);

static void rm_bounds(uint8_t *dst, const uint8_t *p)
{
	unsigned n = be16dec(p + 6);
	if (be16dec(p + 4)) {
		memcpy(dst, p + 56, 20);
		memcpy(dst + 20, p + 76 + 40 * (n - 1), 20);
	} else {
		rm_key(dst, p + 56, false);
		rm_key(dst + 20, p + 56 + 24 * (n - 1), true);
	}
}

static int rm_descend(struct volume *fs, struct changes *c, unsigned height)
{
	if (height > 16 || c->cow || c->convert)
		return EOPNOTSUPP;
	unsigned target = c->rm_target ? c->rm_target : UINT32_MAX;
	if (c->shrink && c->bm && c->leaf_count) {
		for (unsigned i = 0; i < c->leaf_count; i++) {
			uint8_t *r = c->bm + 72 + 16 * i;
			if (c->punch && be64dec(r) >> 9 != c->logical)
				continue;
			uint64_t disk;
			if (extent_physical(fs, r, &disk))
				return EIO;
			if (disk >= c->base && disk - c->base < fs->agsize)
				target = disk - c->base;
		}
	}
	c->rm = g_malloc((4 * height + 4) * sizeof(*c->rm), M_WAITOK | M_ZERO);
	c->children = c->rm_height = height;
	c->pair = c->base + rmap_root_block(c);
	c->rm[height - 1].page = c->rmap;
	c->rmap = NULL;
	unsigned b = rmap_root_block(c);
	for (unsigned l = height; l-- > 0;) {
		struct rm_child *f = &c->rm[l];
		f->disk = c->base + b;
		if (!f->page) {
			int e = read_block(fs, f->disk, &f->page);
			if (e)
				return e;
		}
		uint8_t *p = f->page;
		unsigned n = be16dec(p + 6);
		if (!n || n > (l ? RM_FANOUT : RMAP_MAX) ||
		    be32dec(p) != 0x524d4233 || be16dec(p + 4) != l ||
		    be64dec(p + 16) != f->disk * 8 ||
		    memcmp(p + 32, fs->uuid, 16) ||
		    be32dec(p + 48) != c->base / fs->agsize ||
		    !valid_crc(p, BS, 52) ||
		    (l == height - 1 && be64dec(p + 8) != UINT64_MAX))
			return EIO;
		if (l + 1 < height) {
			struct rm_child *up = f + 1;
			uint8_t bounds[40];
			rm_bounds(bounds, p);
			if (memcmp(bounds, up->page + 56 + 40 * up->slot, 40))
				return EOPNOTSUPP;
		}
		if (!l) {
			unsigned end = 0;
			for (unsigned j = 0; j < n; j++) {
				uint8_t *r = p + 56 + 24 * j;
				unsigned start = be32dec(r),
					 len = be32dec(r + 4);
				if (start < end || start >= fs->agsize ||
				    !len || len > fs->agsize - start)
					return EOPNOTSUPP;
				end = start + len;
			}
			c->rmap = g_malloc(2 * BS, M_WAITOK | M_ZERO);
			memcpy(c->rmap, p, BS);
			c->rm_capacity = 2 * RMAP_MAX;
			return 0;
		}
		unsigned last = 0;
		for (unsigned j = 0; j < n; j++) {
			uint8_t *k = p + 56 + 40 * j;
			unsigned lo = be32dec(k), hi = be32dec(k + 20);
			if (lo > hi || hi >= fs->agsize || (j && lo <= last))
				return EOPNOTSUPP;
			if (lo <= target)
				f->slot = j;
			last = hi;
		}
		b = be32dec(p + RM_PTR + 4 * f->slot);
		if (!rmap_child_block(c, b, MIN((uint64_t)fs->agsize, fs->blocks - c->base)))
			return EIO;
	}
	return EIO;
}

static struct rm_child *rm_new(struct changes *c, const uint8_t *model,
			       unsigned b)
{
	struct rm_child *f = &c->rm[c->children++];
	f->page = g_malloc(BS, M_WAITOK | M_ZERO);
	f->disk = c->base + b;
	memcpy(f->page, model, 56);
	be64enc(f->page + 16, f->disk * 8);
	f->dirty = true;
	c->changed++;
	return f;
}

#include "rmbranch.inc"
/* Split the last leaf and as many full ancestors as needed. Reserve
 * the complete contiguous metadata run before encoding its owner. */
static int rm_propagate(struct volume *fs, struct changes *c, uint8_t *agf)
{
	if (c->rm_target || c->shrink)
		return rm_branch(fs, c, agf);
	unsigned height = c->rm_height, n = be16dec(c->rmap + 6);
	struct rm_child *leaf = c->rm, *right = NULL;
	uint8_t *records = c->rmap + 56;
	if (n < RMAP_MAX / 2)
		return EOPNOTSUPP;
	unsigned next = 0;
	if (n > RMAP_MAX) {
		if (be32dec(leaf->page + 12) != UINT32_MAX)
			return EOPNOTSUPP;
		unsigned cost = 1;
		for (unsigned l = 1; l < height; l++) {
			if (be16dec(c->rm[l].page + 6) < RM_FANOUT)
				break;
			cost += l + 1 == height ? 2 : 1;
		}
		struct ranges space __attribute__((cleanup(ranges_cleanup))) = {0};
		int e = read_ranges(c, agf, &space, fs->agsize);
		if (e)
			return e;
		struct interval *tail = &space.item[space.count - 1];
		if (tail->length <= cost)
			return ENOSPC;
		next = tail->start;
		/* The preceding owner may already be an AG tree allocation;
		 * coalesce before distributing the split records. */
		if ((e = rm_ag_append(records, &n, c->rm_capacity, next, cost)))
			return e;
		tail->start += cost;
		tail->length -= cost;
		write_ranges(c, agf, &space);
		be32enc(agf + 60, be32dec(agf + 60) + cost);
		be32enc(agf + 80, be32dec(agf + 80) + cost);
		right = rm_new(c, leaf->page, next++);
		unsigned half = n / 2;
		be16enc(right->page + 6, n - half);
		memcpy(right->page + 56, records + 24 * half, 24 * (n - half));
		be32enc(right->page + 8, leaf->disk - c->base);
		be32enc(leaf->page + 12, right->disk - c->base);
		n = half;
	}
	be16enc(leaf->page + 6, n);
	memcpy(leaf->page + 56, records, 24 * n);
	leaf->dirty = true;
	c->changed++;
	/* Store temporary key/pointer pairs together. On disk the two arrays
	 * have fixed independent offsets. */
	uint8_t *tmp = g_malloc((RM_FANOUT + 1) * 44, M_WAITOK);
	for (unsigned l = 1; l < height; l++) {
		struct rm_child *f = &c->rm[l], *lower = f - 1;
		uint8_t *p = f->page;
		unsigned count = be16dec(p + 6);
		for (unsigned j = 0; j < count; j++) {
			memcpy(tmp + 44 * j, p + 56 + 40 * j, 40);
			memcpy(tmp + 44 * j + 40, p + RM_PTR + 4 * j, 4);
		}
		rm_bounds(tmp + 44 * f->slot, lower->page);
		if (right) {
			if (f->slot + 1 != count ||
			    be32dec(p + 12) != UINT32_MAX) {
				g_free(tmp);
				return EIO;
			}
			rm_bounds(tmp + 44 * count, right->page);
			be32enc(tmp + 44 * count + 40, right->disk - c->base);
			count++;
		} else if (!memcmp(tmp + 44 * f->slot, p + 56 + 40 * f->slot,
				   40))
			break;
		if (l + 1 < height) {
			f->dirty = true;
			c->changed++;
		}
		right = NULL;
		struct rm_child *left = f;
		bool promote = count > RM_FANOUT && l + 1 == height;
		if (count > RM_FANOUT) {
			if (promote)
				left = rm_new(c, p, next++);
			right = rm_new(c, p, next++);
			be32enc(left->page + 12, right->disk - c->base);
			be32enc(right->page + 8, left->disk - c->base);
		}
		unsigned split = right ? count / 2 : count;
		be16enc(left->page + 6, split);
		if (right)
			be16enc(right->page + 6, count - split);
		for (unsigned j = 0; j < count; j++) {
			uint8_t *dst = j < split ? left->page : right->page;
			unsigned k = j < split ? j : j - split;
			memcpy(dst + 56 + 40 * k, tmp + 44 * j, 40);
			memcpy(dst + RM_PTR + 4 * k, tmp + 44 * j + 40, 4);
		}
		if (promote) {
			memset(p + 56, 0, BS - 56);
			be16enc(p + 4, height);
			be16enc(p + 6, 2);
			rm_bounds(p + 56, left->page);
			rm_bounds(p + 96, right->page);
			be32enc(p + RM_PTR, left->disk - c->base);
			be32enc(p + RM_PTR + 4, right->disk - c->base);
			be32enc(agf + 36, height + 1);
		}
	}
	g_free(tmp);
	g_free(c->rmap);
	c->rmap = c->rm[height - 1].page;
	c->rm[height - 1].page = NULL;
	return 0;
}
