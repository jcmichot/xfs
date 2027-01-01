/* SPDX-License-Identifier: BSD-2-Clause
 * A node transfer between the AG freelist and an AG tree preserves
 * XFS_RMAP_OWN_AG and sb_fdblocks. No second RMAP edit is required.
 * Filesystems admitted here use 512-byte AG headers. */
#define RF_SLOTS ((512 - 36) / 4)
static int rm_transfer(struct volume *fs, struct changes *c, uint8_t *agf,
		       unsigned *block, bool take)
{
	uint8_t *fl = agf + 1024;
	unsigned first = be32dec(agf + 40), last = be32dec(agf + 44),
		 n = be32dec(agf + 48);
	unsigned trees = be32dec(agf + 60), rm = be32dec(agf + 80);
	if (first >= RF_SLOTS || last >= RF_SLOTS || n > RF_SLOTS ||
	    (first + n) % RF_SLOTS != (last + 1) % RF_SLOTS)
		return EIO;
	if (!c->fl_dirty) {
		if (be32dec(fl) != 0x5841464c ||
		    be32dec(fl + 4) != c->base / fs->agsize ||
		    memcmp(fl + 8, fs->uuid, 16) || !valid_crc(fl, 512, 32))
			return EIO;
	}
	if ((take && !n) || (!take && n == RF_SLOTS))
		return ENOSPC;
	if (take)
		*block = be32dec(fl + 36 + 4 * first);
	if (!rmap_child_block(c, *block, be32dec(agf + 12)) ||
	    owner_check(fs, c->base + *block, 1, (uint64_t)-5, 0))
		return EIO;
	for (unsigned i = take ? 1 : 0; i < n; i++)
		if (be32dec(fl + 36 + 4 * ((first + i) % RF_SLOTS)) == *block)
			return EIO;
	if (take) {
		for (unsigned j = 0; j < c->children; j++)
			if (c->rm[j].disk == c->base + *block)
				return EIO;
		be32enc(fl + 36 + 4 * first, UINT32_MAX);
		be32enc(agf + 40, (first + 1) % RF_SLOTS);
	} else {
		if (!trees || rm < 2)
			return EIO;
		last = (last + 1) % RF_SLOTS;
		be32enc(fl + 36 + 4 * last, *block);
		be32enc(agf + 44, last);
	}
	be32enc(agf + 48, take ? n - 1 : n + 1);
	be32enc(agf + 60, take ? trees + 1 : trees - 1);
	be32enc(agf + 80, take ? rm + 1 : rm - 1);
	c->fl_dirty = true;
	return 0;
}

/* Compact the two fixed arrays only in scratch space. */
static void rm_unpack(uint8_t *dst, const uint8_t *p)
{
	unsigned n = be16dec(p + 6);
	if (!be16dec(p + 4)) {
		memcpy(dst, p + 56, 24 * n);
		return;
	}
	for (unsigned i = 0; i < n; i++) {
		memcpy(dst + 44 * i, p + 56 + 40 * i, 40);
		memcpy(dst + 44 * i + 40, p + RM_PTR + 4 * i, 4);
	}
}

static void rm_pack(struct rm_child *f, unsigned level, const uint8_t *src,
		    unsigned n)
{
	uint8_t *p = f->page;
	memset(p + 56, 0, BS - 56);
	be16enc(p + 4, level);
	be16enc(p + 6, n);
	if (level) {
		for (unsigned i = 0; i < n; i++) {
			memcpy(p + 56 + i * 40, src + i * 44, 40);
			memcpy(p + RM_PTR + 4 * i, src + i * 44 + 40, 4);
		}
	} else
		memcpy(p + 56, src, n * 24);
	f->dirty = true;
}

static void rm_entry(struct changes *c, uint8_t *dst, struct rm_child *f)
{
	rm_bounds(dst, f->page);
	be32enc(dst + 40, f->disk - c->base);
}

static int rm_read_side(struct volume *fs, struct changes *c, unsigned b,
			unsigned level, struct rm_child **out)
{
	if (!rmap_child_block(c, b, MIN((uint64_t)fs->agsize, fs->blocks - c->base)) ||
	    c->children >= 4 * c->rm_height + 4)
		return EIO;
	for (unsigned i = 0; i < c->children; i++)
		if (c->rm[i].disk == c->base + b)
			return EIO;
	struct rm_child *f = &c->rm[c->children++];
	f->disk = c->base + b;
	int e = read_block(fs, f->disk, &f->page);
	if (e)
		return e;
	uint8_t *p = f->page;
	if (be32dec(p) != 0x524d4233 || be16dec(p + 4) != level ||
	    !be16dec(p + 6) ||
	    be16dec(p + 6) > (level ? RM_FANOUT : RMAP_MAX) ||
	    be64dec(p + 16) != f->disk * 8 || memcmp(p + 32, fs->uuid, 16) ||
	    be32dec(p + 48) != c->base / fs->agsize || !valid_crc(p, BS, 52))
		return EIO;
	*out = f;
	return 0;
}

static int rm_relink(struct volume *fs, struct changes *c, unsigned level,
		     unsigned next, unsigned old, unsigned replacement)
{
	if (next == UINT32_MAX)
		return 0;
	struct rm_child *f;
	int e = rm_read_side(fs, c, next, level, &f);
	if (e)
		return e;
	if (be32dec(f->page + 8) != old)
		return EIO;
	be32enc(f->page + 8, replacement);
	f->dirty = true;
	return 0;
}

/* At a parent boundary, retain the neighbour and remove the path
 * child. The ordinary upward pass can then rebalance the shortened
 * parent. Update the surviving branch before reading the grandparent. */
static int rm_cross(struct volume *fs, struct changes *c, uint8_t *agf,
		    unsigned l, uint8_t *buf, unsigned n, bool *merged,
		    struct rm_child **staged)
{
	struct rm_child *f = &c->rm[l], *up = f + 1, *gp = up + 1, *side, *peer;
	unsigned slot = up->slot, g = gp->slot, cap = l ? RM_FANOUT : RMAP_MAX,
		 w = l ? 44 : 24;
	bool before = slot == 0;
	*merged = false;
	if (before ? !g
		   : (slot + 1 != be16dec(up->page + 6) ||
		      g + 1 >= be16dec(gp->page + 6)))
		return 0;
	unsigned index = before ? g - 1 : g + 1;
	unsigned b = be32dec(gp->page + RM_PTR + 4 * index);
	int e = rm_read_side(fs, c, b, l + 1, &side);
	if (e)
		return e;
	uint8_t bounds[40];
	rm_bounds(bounds, side->page);
	if (memcmp(bounds, gp->page + 56 + 40 * index, 40) ||
	    be32dec(up->page + (before ? 8 : 12)) != b ||
	    be32dec(side->page + (before ? 12 : 8)) != up->disk - c->base)
		return EIO;
	*staged = side;
	unsigned i = before ? be16dec(side->page + 6) - 1 : 0;
	b = be32dec(side->page + RM_PTR + 4 * i);
	if ((e = rm_read_side(fs, c, b, l, &peer)))
		return e;
	rm_bounds(bounds, peer->page);
	unsigned old = f->disk - c->base;
	if (memcmp(bounds, side->page + 56 + 40 * i, 40) ||
	    be32dec(f->page + (before ? 8 : 12)) != b ||
	    be32dec(peer->page + (before ? 12 : 8)) != old)
		return EIO;
	unsigned m = be16dec(peer->page + 6);
	/* A metadata owner may straddle the two neighbouring leaves.
	 * Account for the boundary merge before deciding if they fit. */
	bool boundary = !l && n && (before ?
	    rm_ag_mergeable(peer->page + 56 + 24 * (m - 1), buf) :
	    rm_ag_mergeable(buf + 24 * (n - 1), peer->page + 56));
	if (n + m - boundary > cap)
		return 0;
	if (before) {
		memmove(buf + w * m, buf, w * n);
		rm_unpack(buf, peer->page);
	} else
		rm_unpack(buf + w * n, peer->page);
	unsigned next = be32dec(f->page + (before ? 12 : 8));
	if (next == UINT32_MAX)
		return EIO;
	struct rm_child *link;
	if ((e = rm_read_side(fs, c, next, l, &link)))
		return e;
	if (be32dec(link->page + (before ? 8 : 12)) != old)
		return EIO;
	if ((e = rm_transfer(fs, c, agf, &old, false)))
		return e;
	be32enc(link->page + (before ? 8 : 12), b);
	link->dirty = true;
	be32enc(peer->page + (before ? 12 : 8), next);
	unsigned combined = n + m;
	if (!l)
		combined = rm_ag_coalesce(buf, combined);
	rm_pack(peer, l, buf, combined);
	rm_bounds(side->page + 56 + 40 * i, peer->page);
	rm_bounds(gp->page + 56 + 40 * index, side->page);
	side->dirty = gp->dirty = true;
	f->dirty = false;
	*merged = true;
	return 0;
}

/* Propagate a contiguous replacement of one or two child entries.
 * Each level keeps its own insertion position and sibling links. */
static int rm_edit(struct volume *fs, struct changes *c, uint8_t *agf,
		   uint8_t *buf)
{
	struct rm_child *staged = NULL;
	unsigned height = c->rm_height;
	unsigned n = be16dec(c->rmap + 6);
	if (!n || n > RMAP_MAX + 1)
		return EOPNOTSUPP;
	memcpy(buf, c->rmap + 56, n * 24);
	for (unsigned l = 0; l < height; l++) {
		struct rm_child *f = &c->rm[l], *up = f + 1, *left = f,
				*right = NULL;
		unsigned cap = l ? RM_FANOUT : RMAP_MAX, w = l ? 44 : 24;
		bool root = l + 1 == height;
		unsigned start = root ? 0 : up->slot, remove = 1;
		int e;
		if (root && n == 1) {
			/* The surviving child is already staged by the level
			 * below. */
			unsigned b = be32dec(buf + 40);
			struct rm_child *only = NULL;
			for (unsigned j = 0; j < c->children; j++)
				if (c->rm[j].disk == c->base + b)
					only = &c->rm[j];
			if (!only || be64dec(only->page + 8) != UINT64_MAX ||
			    be16dec(only->page + 4) != l - 1)
				return EIO;
			if ((e = rm_transfer(fs, c, agf, &b, false)))
				return e;
			memcpy(f->page + 4, only->page + 4, 12);
			memcpy(f->page + 56, only->page + 56, BS - 56);
			only->dirty = false;
			be32enc(agf + 36, height - 1);
			return 0;
		}
		if (n > cap) {
			unsigned b;
			if (root) {
				if (height >= 16)
					return EFBIG;
				if ((e = rm_transfer(fs, c, agf, &b, true)))
					return e;
				left = rm_new(c, f->page, b);
			}
			if ((e = rm_transfer(fs, c, agf, &b, true)))
				return e;
			right = rm_new(c, f->page, b);
			unsigned next = be32dec(f->page + 12);
			if ((e = rm_relink(fs, c, l, next, f->disk - c->base,
					   b)))
				return e;
			be32enc(left->page + 12, b);
			be32enc(right->page + 8, left->disk - c->base);
			be32enc(right->page + 12, next);
			unsigned cut = n / 2;
			rm_pack(left, l, buf, cut);
			rm_pack(right, l, buf + w * cut, n - cut);
			if (root) {
				rm_entry(c, buf, left);
				rm_entry(c, buf + 44, right);
				rm_pack(f, l + 1, buf, 2);
				be32enc(agf + 36, height + 1);
				return 0;
			}
		} else if (!root &&
			   (n < cap / 2 || (l && n == cap / 2 && c->shrink))) {
			unsigned count = be16dec(up->page + 6);
			if (count < 2)
				return EOPNOTSUPP;
			if (l + 2 < height && !staged) {
				bool merged;
				if ((e = rm_cross(fs, c, agf, l, buf, n,
						  &merged, &staged)))
					return e;
				if (merged) {
					rm_unpack(buf, up->page);
					memmove(buf + 44 * start,
						buf + 44 * (start + 1),
						44 * (count - start - 1));
					n = count - 1;
					continue;
				}
			}
			bool before = start + 1 == count;
			unsigned peer = before ? start - 1 : start + 1;
			unsigned b = be32dec(up->page + RM_PTR + 4 * peer);
			struct rm_child *other;
			if (staged && staged->disk == c->base + b)
				other = staged;
			else if ((e = rm_read_side(fs, c, b, l, &other)))
				return e;
			uint8_t bounds[40];
			rm_bounds(bounds, other->page);
			if (memcmp(bounds, up->page + 56 + 40 * peer, 40))
				return EIO;
			unsigned m = be16dec(other->page + 6);
			if (before) {
				left = other;
				right = f;
				start--;
				memmove(buf + w * m, buf, w * n);
				rm_unpack(buf, other->page);
			} else {
				right = other;
				rm_unpack(buf + w * n, other->page);
			}
			unsigned lb = left->disk - c->base,
				 rb = right->disk - c->base;
			if (be32dec(left->page + 12) != rb ||
			    be32dec(right->page + 8) != lb)
				return EIO;
			n += m;
			if (!l)
				n = rm_ag_coalesce(buf, n);
			remove = 2;
			if (n <= cap) {
				unsigned next = be32dec(right->page + 12);
				if ((e = rm_relink(fs, c, l, next, rb, lb)) ||
				    (e = rm_transfer(fs, c, agf, &rb, false)))
					return e;
				be32enc(left->page + 12, next);
				right->dirty = false;
				right = NULL;
				rm_pack(left, l, buf, n);
			} else {
				unsigned cut = n / 2;
				rm_pack(left, l, buf, cut);
				rm_pack(right, l, buf + w * cut, n - cut);
			}
		} else {
			rm_pack(f, l, buf, n);
			if (root)
				return 0;
		}
		unsigned count = be16dec(up->page + 6), add = right ? 2 : 1;
		if (start + remove > count)
			return EIO;
		rm_unpack(buf, up->page);
		uint8_t *at = buf + 44 * start, entry[44];
		rm_entry(c, entry, left);
		if (add == 1 && remove == 1 && !memcmp(at, entry, 44))
			return 0;
		memmove(at + 44 * add, at + 44 * remove,
			44 * (count - start - remove));
		memcpy(at, entry, 44);
		if (right)
			rm_entry(c, at + 44, right);
		n = count - remove + add;
	}
	return EIO;
}

static int rm_branch(struct volume *fs, struct changes *c, uint8_t *agf)
{
	uint8_t *buf = g_malloc(2 * BS, M_WAITOK);
	int e = rm_edit(fs, c, agf, buf);
	g_free(buf);
	if (e)
		return e;
	struct rm_child *root = &c->rm[c->rm_height - 1];
	g_free(c->rmap);
	c->rmap = root->page;
	root->page = NULL;
	root->dirty = false;
	c->changed = 0;
	for (unsigned i = 0; i < c->children; i++)
		c->changed += c->rm[i].dirty;
	return 0;
}
