/* SPDX-License-Identifier: BSD-2-Clause
 * Stage a regular-file AG's reverse mappings in physical order. The
 * selected root stays at its AGF block. The first two children are adjacent so
 * collapse can return them together. All later child blocks are independent.
 */
#define RM_PTR (56 + ((BS - 56) / 44) * 40)
#include "rmapag.inc"
#include "rmpath.inc"
static int rm_stage(struct volume *fs, struct changes *c, uint8_t *agf)
{
	uint8_t *root = c->rmap;
	unsigned height = be32dec(agf + 36);
	if (height >= 2 && !c->convert && !c->cow && !c->flatten_rmap)
		return rm_descend(fs, c, height);
	if (height == 1) {
		if (!leaf_ok(fs, root, c->base + rmap_root_block(c), 0x524d4233) ||
		    be16dec(root + 6) > RMAP_MAX)
			return EIO;
	} else if (height != 2 ||
		   (be32dec(agf + 80) < 3 ||
		    be32dec(agf + 80) > RM_FANOUT + 1) ||
		   be32dec(root) != 0x524d4233 || be16dec(root + 4) != 1 ||
		   be16dec(root + 6) + 1U != be32dec(agf + 80) ||
		   be64dec(root + 8) != UINT64_MAX ||
		   be64dec(root + 16) != (c->base + rmap_root_block(c)) * 8 ||
		   memcmp(root + 32, fs->uuid, 16) ||
		   be32dec(root + 48) != c->base / fs->agsize ||
		   !valid_crc(root, BS, 52))
		return EOPNOTSUPP;
	c->children = height == 1 ? 0 : be16dec(root + 6);
	c->rm = g_malloc(RM_FANOUT * sizeof(*c->rm), M_WAITOK | M_ZERO);
	unsigned capacity = MIN(RM_FANOUT, c->children + 2);
	uint8_t *flat = g_malloc(capacity * BS, M_WAITOK);
	memcpy(flat, root, BS);
	g_free(root);
	c->rmap = flat;
	c->rm_capacity = capacity * RMAP_MAX;
	if (height == 1)
		return 0;
	unsigned first = be32dec(flat + RM_PTR);
	if (!rmap_child_block(c, first, be32dec(agf + 12)) ||
	    (!c->flatten_rmap && (first >= be32dec(agf + 12) - 1 ||
	    be32dec(flat + RM_PTR + 4) != first + 1)))
		return EOPNOTSUPP;
	c->pair = c->base + first;
	/* Save every pointer before the flattened records cover the root. */
	for (unsigned i = 0; i < c->children; i++) {
		unsigned b = be32dec(flat + RM_PTR + 4 * i);
		if (!rmap_child_block(c, b, be32dec(agf + 12)))
			return EIO;
		for (unsigned j = 0; j < i; j++)
			if (c->rm[j].disk == c->base + b)
				return EIO;
		c->rm[i].disk = c->base + b;
	}
	unsigned total = 0, physical_end = 0;
	for (unsigned i = 0; i < c->children; i++) {
		uint64_t disk = c->rm[i].disk;
		uint8_t *p;
		int e = read_block(fs, disk, &p);
		if (e)
			return e;
		c->rm[i].page = p;
		unsigned nr = be16dec(p + 6);
		if (!nr || nr > RMAP_MAX || be32dec(p) != 0x524d4233 ||
		    be16dec(p + 4) ||
		    be32dec(p + 8) !=
			(i ? c->rm[i - 1].disk - c->base : UINT32_MAX) ||
		    be32dec(p + 12) != (i + 1 < c->children
					    ? c->rm[i + 1].disk - c->base
					    : UINT32_MAX) ||
		    be64dec(p + 16) != disk * 8 ||
		    memcmp(p + 32, fs->uuid, 16) ||
		    be32dec(p + 48) != c->base / fs->agsize ||
		    !valid_crc(p, BS, 52))
			return EIO;
		if (c->flatten_rmap) {
			for (unsigned j = 0; j < nr; j++) {
				const uint8_t *record = p + 56 + 24 * j;
				unsigned start = be32dec(record), length = be32dec(record + 4);
				if (!length || start < physical_end || start >= fs->agsize ||
				    length > fs->agsize - start)
					return EOPNOTSUPP;
				physical_end = start + length;
			}
		}
		memcpy(flat + 56 + total * 24, p + 56, nr * 24);
		total += nr;
	}
	be16enc(flat + 6, total);
	return 0;
}

/* Return a checked owner range. Only AG metadata may be cut out of a
 * larger owner run here; retain the exact-match contract for inode data. */
static int drop_owner(struct changes *c, struct ranges *ranges, uint64_t disk,
		      unsigned len, uint64_t owner, uint64_t flags)
{
	unsigned nr = be16dec(c->rmap + 6);
	if (owner == RM_AG_OWNER && !flags) {
		struct rm_ag_cut cut;
		if (disk < c->base || disk - c->base > UINT32_MAX)
			return EIO;
		unsigned start = disk - c->base;
		int error = rm_ag_plan_cut(c->rmap + 56, nr,
		    c->rm_capacity, start, len, &cut);
		if (error)
			return error;
		if ((error = return_range(ranges, start, len)))
			return error;
		nr = rm_ag_apply_cut(c->rmap + 56, nr, &cut, start, len);
		be16enc(c->rmap + 6, nr);
		return 0;
	}
	for (unsigned i = 0; i < nr; i++) {
		uint8_t *p = c->rmap + 56 + 24 * i;
		if (c->base + be32dec(p) != disk || be32dec(p + 4) != len ||
		    be64dec(p + 8) != owner || be64dec(p + 16) != flags)
			continue;
		int e = return_range(ranges, be32dec(p), len);
		if (e)
			return e;
		memmove(p, p + 24, (nr - i - 1) * 24);
		memset(c->rmap + 56 + (nr - 1) * 24, 0, 24);
		be16enc(c->rmap + 6, nr - 1);
		return 0;
	}
	return EIO;
}

static void rm_key(uint8_t *key, const uint8_t *r, bool high)
{
	unsigned delta = high ? be32dec(r + 4) - 1 : 0;
	uint64_t owner = be64dec(r + 8), off = be64dec(r + 16);
	be32enc(key, be32dec(r) + delta);
	be64enc(key + 4, owner);
	if (!(owner >> 63) && !(off & (1ULL << 62)))
		off += delta;
	be64enc(key + 12, off & ~(1ULL << 61));
}

static int rm_finish(struct volume *fs, struct changes *c, uint8_t *agf)
{
	uint8_t *root = c->rmap;
	unsigned nr = be16dec(root + 6);
	if (!nr || nr > c->rm_capacity)
		return EIO;
	/* Flattened views include physical adjacency across leaf boundaries.
	 * Do this before testing capacities, not after writing new leaves. */
	nr = rm_ag_coalesce(root + 56, nr);
	be16enc(root + 6, nr);
	if (c->rm_height)
		return rm_propagate(fs, c, agf);
	if (!c->pair && nr <= RMAP_MAX)
		return 0;
	if (c->convert)
		return EOPNOTSUPP;
	struct ranges ranges __attribute__((cleanup(ranges_cleanup))) = {0};
	int e = read_ranges(c, agf, &ranges, fs->agsize);
	if (e)
		return e;
	/* An AG btree allocation transfers free blocks to agf_btreeblks.
	 * Both are counted in sb_fdblocks. */
	while (c->children > 2 && nr <= (c->children - 1) * RMAP_MAX) {
		struct rm_child *last = &c->rm[c->children - 1];
		if (!be32dec(agf + 60))
			return EIO;
		if (c->flatten_rmap) {
			/* Returning an RMAP node to AGFL preserves its AG owner.
			 * The leaf may have been allocated in a different RMAP leaf. */
			unsigned relative_block = last->disk - c->base;
			if ((e = rm_transfer(fs, c, agf, &relative_block, false)))
				return e;
			c->children--;
		} else {
			if ((e = drop_owner(c, &ranges, last->disk, 1,
			    (uint64_t)-5, 0)))
				return e;
			nr = be16dec(root + 6);
			be32enc(agf + 60, be32dec(agf + 60) - 1);
			be32enc(agf + 80, c->children--);
		}
		g_free(last->page);
		last->page = NULL;
		write_ranges(c, agf, &ranges);
		if ((e = read_ranges(c, agf, &ranges, fs->agsize)))
			return e;
	}
	/* A partial removal from the middle of a coalesced AG owner can
	 * add one record. Do not collapse the root if that would overflow
	 * the surviving leaf. */
	bool collapse = c->pair && nr <= RMAP_MAX;
	if (collapse && !c->flatten_rmap && nr == RMAP_MAX) {
		struct rm_ag_cut cut;
		e = rm_ag_plan_cut(root + 56, nr, c->rm_capacity,
		    c->pair - c->base, 2, &cut);
		if (e)
			return e;
		if (cut.prefix_length && cut.suffix_length)
			collapse = false;
	}
	if (!c->pair) {
		struct interval *tail = ranges.item + ranges.count - 1;
		if (tail->length <= 2 || nr >= 2 * RMAP_MAX)
			return ENOSPC;
		c->pair = c->base + tail->start;
		c->children = 2;
		c->rm[0].disk = c->pair;
		c->rm[1].disk = c->pair + 1;
		if ((e = rm_ag_append(root + 56, &nr, c->rm_capacity,
		    tail->start, 2)))
			return e;
		be16enc(root + 6, nr);
		tail->start += 2;
		tail->length -= 2;
		write_ranges(c, agf, &ranges);
		be32enc(agf + 36, 2);
		be32enc(agf + 60, be32dec(agf + 60) + 2);
		be32enc(agf + 80, 3);
	} else if (collapse) {
		if (be32dec(agf + 60) < 2)
			return EIO;
		if (c->flatten_rmap) {
			for (unsigned index = 0; index < 2; index++) {
				unsigned relative_block = c->rm[index].disk - c->base;
				if ((e = rm_transfer(fs, c, agf, &relative_block, false)))
					return e;
			}
		} else {
			e = drop_owner(c, &ranges, c->pair, 2, (uint64_t)-5, 0);
			if (e)
				return e;
			be32enc(agf + 60, be32dec(agf + 60) - 2);
			be32enc(agf + 80, 1);
		}
		write_ranges(c, agf, &ranges);
		be32enc(agf + 36, 1);
		be16enc(root + 4, 0);
		for (unsigned i = 0; i < 2; i++) {
			g_free(c->rm[i].page);
			c->rm[i].page = NULL;
		}
		c->children = 0;
		c->pair = 0;
		return 0;
	}
	while (nr > c->children * RMAP_MAX) {
		struct interval *tail = &ranges.item[ranges.count - 1];
		if (c->children >= RM_FANOUT || tail->length < 2)
			return ENOSPC;
		if ((e = rm_ag_append(root + 56, &nr, c->rm_capacity,
		    tail->start, 1)))
			return e;
		be16enc(root + 6, nr);
		c->rm[c->children++].disk = c->base + tail->start;
		tail->start++;
		tail->length--;
		be32enc(agf + 60, be32dec(agf + 60) + 1);
		be32enc(agf + 80, 1 + c->children);
		write_ranges(c, agf, &ranges);
	}
	unsigned children = c->children, begin = 0;
	/* Preserve unchanged prefixes on append. Keep at least half a
	 * leaf for every remaining child, including a new right sibling. */
	for (unsigned i = 0; i < children; i++) {
		unsigned remaining = children - i - 1;
		unsigned n =
		    MIN(RMAP_MAX, nr - begin - remaining * (RMAP_MAX / 2));
		struct rm_child *child = &c->rm[i];
		unsigned prev = i ? c->rm[i - 1].disk - c->base : UINT32_MAX;
		unsigned next =
		    remaining ? c->rm[i + 1].disk - c->base : UINT32_MAX;
		uint8_t *p = child->page;
		if (p && be16dec(p + 6) == n && be32dec(p + 8) == prev &&
		    be32dec(p + 12) == next &&
		    !memcmp(p + 56, root + 56 + 24 * begin, n * 24)) {
			begin += n;
			continue;
		}
		if (!p)
			p = child->page = g_malloc(BS, M_WAITOK);
		child->dirty = true;
		c->changed++;
		memcpy(p, root, 56);
		memset(p + 56, 0, BS - 56);
		be16enc(p + 4, 0);
		be16enc(p + 6, n);
		be32enc(p + 8, prev);
		be32enc(p + 12, next);
		be64enc(p + 16, child->disk * 8);
		memcpy(p + 56, root + 56 + 24 * begin, 24 * n);
		begin += n;
	}
	/* Only the on-disk root belongs in the metadata cache. */
	c->rmap = g_malloc(BS, M_WAITOK);
	memcpy(c->rmap, root, 56);
	g_free(root);
	root = c->rmap;
	memset(root + 56, 0, BS - 56);
	be32enc(root + 4, 0x10000 + children);
	for (unsigned i = 0; i < children; i++) {
		uint8_t *p = c->rm[i].page;
		rm_key(root + 56 + 40 * i, p + 56, false);
		rm_key(root + 76 + 40 * i, p + 56 + 24 * (be16dec(p + 6) - 1),
		       true);
		be32enc(root + RM_PTR + 4 * i, c->rm[i].disk - c->base);
	}
	return 0;
}
