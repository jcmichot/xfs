/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Legacy short allocation btrees. A BNO key is ordered by start block,
 * a CNT key by (length,start). Both store the complete eight-byte key.
 * Changes to both indexes, AGFL, AGF and superblock are staged together.
 */
#define V4_SP_HEIGHT 5
#define V4_SP_LEAF ((BS - 16) / 8)
#define V4_SP_NODE ((BS - 16) / 12)
#define V4_SP_PTR (16 + 8 * V4_SP_NODE)
#define V4_SP_NULL UINT32_MAX
#define V4_SP_FL 128

struct v4_sp_rec {
	unsigned start, len, child;
};
struct v4_sp_tree {
	struct v4_tx *tx;
	uint8_t *agf;
	uint64_t base;
	unsigned ag;
	bool cnt;
};
struct v4_sp_path {
	uint8_t *page;
	unsigned block, slot;
};

static unsigned
v4_sp_cap(unsigned level)
{
	return level ? V4_SP_NODE : V4_SP_LEAF;
}

static struct v4_sp_rec
v4_sp_at(const uint8_t *p, unsigned pos)
{
	struct v4_sp_rec r = {be32dec(p + 16 + 8 * pos), be32dec(p + 20 + 8 * pos),
			      0};
	if (be16dec(p + 4))
		r.child = be32dec(p + V4_SP_PTR + 4 * pos);
	return r;
}

static int
v4_sp_cmp(const struct v4_sp_tree *t, struct v4_sp_rec a, struct v4_sp_rec b)
{
	if (t->cnt && a.len != b.len)
		return a.len < b.len ? -1 : 1;
	return a.start == b.start ? 0 : a.start < b.start ? -1 : 1;
}

static bool
v4_sp_same(struct v4_sp_rec a, struct v4_sp_rec b)
{
	return a.start == b.start && a.len == b.len;
}

static void
v4_sp_put(uint8_t *p, unsigned slot, struct v4_sp_rec r)
{
	be32enc(p + 16 + 8 * slot, r.start);
	be32enc(p + 20 + 8 * slot, r.len);
	if (be16dec(p + 4))
		be32enc(p + V4_SP_PTR + 4 * slot, r.child);
}

static unsigned
v4_sp_unpack(const uint8_t *p, struct v4_sp_rec *r)
{
	unsigned nr = be16dec(p + 6);
	for (unsigned j = 0; j < nr; j++)
		r[j] = v4_sp_at(p, j);
	return nr;
}

static void
v4_sp_store(uint8_t *p, const struct v4_sp_rec *r, unsigned nr)
{
	be16enc(p + 6, nr);
	memset(p + 16, 0, BS - 16);
	for (unsigned j = 0; j < nr; j++)
		v4_sp_put(p, j, r[j]);
}

static int
v4_sp_read(struct v4_sp_tree *t, unsigned block, unsigned level, uint8_t **out)
{
	struct volume *fs = t->tx->fs;
	unsigned limit = be32dec(t->agf + 12);
	if (!block || block >= limit || level >= V4_SP_HEIGHT)
		return EIO;
	int e = v4_get(t->tx, (t->base + block) * 8, 0x2000, out);
	if (e)
		return e;
	uint8_t *p = *out;
	unsigned nr = be16dec(p + 6);
	if (be32dec(p) != (t->cnt ? 0x41425443 : 0x41425442) ||
	    be16dec(p + 4) != level || nr > v4_sp_cap(level) || (!nr && level))
		return EIO;
	for (unsigned j = 0; j < nr; j++) {
		struct v4_sp_rec r = v4_sp_at(p, j);
		if (!v4_range(fs, t->base + r.start, r.len) || r.start >= limit ||
		    r.len > limit - r.start ||
		    (level && (!r.child || r.child >= limit || r.child == block)))
			return EIO;
		if (j) {
			struct v4_sp_rec prev = v4_sp_at(p, j - 1);
			if (v4_sp_cmp(t, prev, r) >= 0 ||
			    (!t->cnt && !level && prev.start + prev.len >= r.start))
				return EIO;
		}
	}
	return 0;
}

static unsigned
v4_sp_lower(struct v4_sp_tree *t, const uint8_t *p, struct v4_sp_rec key)
{
	unsigned lo = 0, hi = be16dec(p + 6);
	while (lo < hi) {
		unsigned mid = lo + (hi - lo) / 2;
		if (v4_sp_cmp(t, v4_sp_at(p, mid), key) < 0)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo;
}

static void
v4_sp_drop_read(struct v4_tx *tx, unsigned before)
{
	if (tx->count > before)
		g_free(tx->item[--tx->count].data);
}

/* Find both neighbors around the lower bound. Read-only traversals
 * release temporary pages immediately and do not consume log entries. */
static int
v4_sp_neighbors(struct v4_sp_tree *t, struct v4_sp_rec key, struct v4_sp_rec *prev,
		struct v4_sp_rec *next)
{
	struct v4_tx *tx = t->tx;
	unsigned height = be32dec(t->agf + (t->cnt ? 32 : 28));
	unsigned block = be32dec(t->agf + (t->cnt ? 20 : 16));
	struct v4_sp_rec expected = {0};
	if (!height || height > V4_SP_HEIGHT)
		return EOPNOTSUPP;
	*prev = (struct v4_sp_rec){0};
	*next = (struct v4_sp_rec){0};
	for (unsigned i = height; i > 0; i--) {
		unsigned level = i - 1, before = tx->count;
		uint8_t *p;
		int e = v4_sp_read(t, block, level, &p);
		if (e)
			return e;
		unsigned nr = be16dec(p + 6);
		if ((i == height && be64dec(p + 8) != UINT64_MAX) ||
		    (i < height && (!nr || !v4_sp_same(v4_sp_at(p, 0), expected))))
			return EIO;
		unsigned pos = v4_sp_lower(t, p, key);
		if (level) {
			if (pos == nr ||
			    (pos && v4_sp_cmp(t, v4_sp_at(p, pos), key) > 0))
				pos--;
			expected = v4_sp_at(p, pos);
			block = expected.child;
			v4_sp_drop_read(tx, before);
			continue;
		}
		unsigned left = be32dec(p + 8), right = be32dec(p + 12);
		if (pos)
			*prev = v4_sp_at(p, pos - 1);
		if (pos < nr)
			*next = v4_sp_at(p, pos);
		v4_sp_drop_read(tx, before);
		if (!prev->len && left != V4_SP_NULL) {
			before = tx->count;
			if ((e = v4_sp_read(t, left, 0, &p)))
				return e;
			if (!be16dec(p + 6) || be32dec(p + 12) != block ||
			    left == block)
				return EIO;
			*prev = v4_sp_at(p, be16dec(p + 6) - 1);
			v4_sp_drop_read(tx, before);
		}
		if (!next->len && right != V4_SP_NULL) {
			before = tx->count;
			if ((e = v4_sp_read(t, right, 0, &p)))
				return e;
			if (!be16dec(p + 6) || be32dec(p + 8) != block ||
			    right == block)
				return EIO;
			*next = v4_sp_at(p, 0);
			v4_sp_drop_read(tx, before);
		}
		if ((prev->len && v4_sp_cmp(t, *prev, key) >= 0) ||
		    (next->len && v4_sp_cmp(t, *next, key) < 0))
			return EIO;
		return 0;
	}
	return EIO;
}

/*
 * The legacy AGFL is a sector of 128 AG-relative block numbers. AGF
 * flcount and btreeblks include reserved space already counted in the
 * superblock's fdblocks, while freeblks counts only tree free extents.
 * Root blocks are excluded from btreeblks. Moving a block between the
 * AGFL and an allocation btree changes the latter count, unlike a
 * refill from an ordinary free extent.
 */
enum v4_agfl_transfer {
	V4_AGFL_TO_TREE,
	V4_AGFL_FROM_TREE,
	V4_AGFL_FROM_FREE_SPACE
};

enum v4_agf_offset {
	V4_AGF_LENGTH = 12,
	V4_AGF_BNO_ROOT = 16,
	V4_AGF_CNT_ROOT = 20,
	V4_AGF_BNO_LEVEL = 28,
	V4_AGF_CNT_LEVEL = 32,
	V4_AGF_FLFIRST = 40,
	V4_AGF_FLLAST = 44,
	V4_AGF_FLCOUNT = 48,
	V4_AGF_FREEBLKS = 52,
	V4_AGF_LONGEST = 56,
	V4_AGF_BTREEBLKS = 60
};

static int
v4_sp_fl(struct v4_sp_tree *tree, unsigned *agbno,
	 enum v4_agfl_transfer transfer)
{
	uint8_t *agfl, *agf = tree->agf;
	unsigned first_slot = be32dec(agf + V4_AGF_FLFIRST);
	unsigned last_slot = be32dec(agf + V4_AGF_FLLAST);
	unsigned reserve_count = be32dec(agf + V4_AGF_FLCOUNT);
	unsigned tree_blocks = be32dec(agf + V4_AGF_BTREEBLKS);
	unsigned group_length = be32dec(agf + V4_AGF_LENGTH);
	bool adding = transfer != V4_AGFL_TO_TREE;
	if (first_slot >= V4_SP_FL || last_slot >= V4_SP_FL ||
	    reserve_count > V4_SP_FL ||
	    (first_slot + reserve_count + V4_SP_FL - 1) % V4_SP_FL != last_slot ||
	    tree_blocks > group_length)
		return EIO;
	int error = v4_get(tree->tx, tree->base * 8 + 3, 0x3000, &agfl);
	if (error)
		return error;
	for (unsigned index = 0; index < reserve_count; index++) {
		unsigned block = be32dec(agfl + 4 * ((first_slot + index) % V4_SP_FL));
		if (!block || block >= group_length ||
		    (tree->base + block >= tree->tx->fs->logbase &&
		     tree->base + block < tree->tx->fs->logbase + tree->tx->fs->logblocks) ||
		    block == be32dec(agf + V4_AGF_BNO_ROOT) ||
		    block == be32dec(agf + V4_AGF_CNT_ROOT) ||
		    (adding && block == *agbno))
			return EIO;
		for (unsigned earlier = 0; earlier < index; earlier++)
			if (block == be32dec(agfl + 4 * ((first_slot + earlier) % V4_SP_FL)))
				return EIO;
	}
	if (adding) {
		if (reserve_count == V4_SP_FL ||
		    (transfer == V4_AGFL_FROM_TREE && !tree_blocks) ||
		    !*agbno || *agbno >= group_length ||
		    (transfer == V4_AGFL_FROM_FREE_SPACE &&
		     !v4_range(tree->tx->fs, tree->base + *agbno, 1)))
			return EOPNOTSUPP;
		/* Old roots at blocks 1 and 2 can become ordinary AGFL entries.
		 * They are valid metadata blocks but never user data blocks. */
		last_slot = (last_slot + 1) % V4_SP_FL;
		be32enc(agfl + 4 * last_slot, *agbno);
		reserve_count++;
		if (transfer == V4_AGFL_FROM_TREE)
			tree_blocks--;
	} else {
		if (!reserve_count || tree_blocks == group_length)
			return EOPNOTSUPP;
		*agbno = be32dec(agfl + 4 * first_slot);
		first_slot = (first_slot + 1) % V4_SP_FL;
		reserve_count--;
		tree_blocks++;
	}
	be32enc(agf + V4_AGF_FLFIRST, first_slot);
	be32enc(agf + V4_AGF_FLLAST, last_slot);
	be32enc(agf + V4_AGF_FLCOUNT, reserve_count);
	be32enc(agf + V4_AGF_BTREEBLKS, tree_blocks);
	return 0;
}

static int
v4_sp_new(struct v4_sp_tree *t, unsigned level, unsigned *block, uint8_t **p)
{
	int e = v4_sp_fl(t, block, V4_AGFL_TO_TREE);
	if (e)
		return e;
	if ((e = v4_get(t->tx, (t->base + *block) * 8, 0x2000, p)))
		return e;
	memset(*p, 0, BS);
	be32enc(*p, t->cnt ? 0x41425443 : 0x41425442);
	be16enc(*p + 4, level);
	be64enc(*p + 8, UINT64_MAX);
	return 0;
}

static int
v4_sp_path(struct v4_sp_tree *t, struct v4_sp_rec key, struct v4_sp_path *path,
	   unsigned *depth)
{
	unsigned height = be32dec(t->agf + (t->cnt ? 32 : 28));
	unsigned block = be32dec(t->agf + (t->cnt ? 20 : 16));
	if (!height || height > V4_SP_HEIGHT)
		return EOPNOTSUPP;
	*depth = height;
	struct v4_sp_rec expected = {0};
	for (unsigned i = height; i > 0; i--) {
		unsigned level = i - 1;
		uint8_t *p;
		int e = v4_sp_read(t, block, level, &p);
		if (e)
			return e;
		unsigned nr = be16dec(p + 6);
		if ((i == height && be64dec(p + 8) != UINT64_MAX) ||
		    (i < height && (nr < v4_sp_cap(level) / 2 ||
				    !v4_sp_same(v4_sp_at(p, 0), expected))))
			return EIO;
		unsigned pos = v4_sp_lower(t, p, key);
		if (level &&
		    (pos == nr || (pos && v4_sp_cmp(t, v4_sp_at(p, pos), key) > 0)))
			pos--;
		path[level] = (struct v4_sp_path){p, block, pos};
		if (level) {
			expected = v4_sp_at(p, pos);
			block = expected.child;
		}
	}
	return 0;
}

static void
v4_sp_parent_key(uint8_t *parent, unsigned slot, uint8_t *page, unsigned block)
{
	struct v4_sp_rec key = v4_sp_at(page, 0);
	key.child = block;
	v4_sp_put(parent, slot, key);
}

/* Update the back link of the block following a split or merge. */
static int
v4_sp_backlink(struct v4_sp_tree *t, unsigned level, unsigned next, unsigned old,
	       unsigned replacement)
{
	if (next == V4_SP_NULL)
		return 0;
	uint8_t *p;
	int e = v4_sp_read(t, next, level, &p);
	if (e)
		return e;
	if (be32dec(p + 8) != old || next == old || next == replacement)
		return EIO;
	be32enc(p + 8, replacement);
	return 0;
}

static int
v4_sp_insert(struct v4_sp_tree *t, struct v4_sp_rec key)
{
	struct v4_sp_path path[V4_SP_HEIGHT];
	unsigned height;
	int e = v4_sp_path(t, key, path, &height);
	if (e)
		return e;
	struct v4_sp_rec *r = g_malloc((V4_SP_LEAF + 1) * sizeof(*r), M_WAITOK);
	struct v4_sp_rec add = key;
	bool insert = true;
	for (unsigned level = 0; level < height; level++) {
		struct v4_sp_path *at = &path[level];
		uint8_t *p = at->page;
		unsigned pos = at->slot;
		if (level) {
			v4_sp_parent_key(p, pos, path[level - 1].page,
					 path[level - 1].block);
			pos++;
		}
		if (!insert)
			continue;
		unsigned nr = v4_sp_unpack(p, r);
		if (!level && pos < nr && !v4_sp_cmp(t, r[pos], add)) {
			e = EIO;
			goto done;
		}
		memmove(r + pos + 1, r + pos, (nr - pos) * sizeof(*r));
		r[pos] = add;
		nr++;
		if (nr <= v4_sp_cap(level)) {
			v4_sp_store(p, r, nr);
			insert = false;
			continue;
		}
		unsigned right, next = be32dec(p + 12);
		uint8_t *q;
		if ((e = v4_sp_new(t, level, &right, &q)) ||
		    (e = v4_sp_backlink(t, level, next, at->block, right)))
			goto done;
		be32enc(q + 8, at->block);
		be32enc(q + 12, next);
		be32enc(p + 12, right);
		unsigned half = nr / 2;
		v4_sp_store(p, r, half);
		v4_sp_store(q, r + half, nr - half);
		add = v4_sp_at(q, 0);
		add.child = right;
	}
	if (insert) {
		if (height == V4_SP_HEIGHT) {
			e = EOPNOTSUPP;
			goto done;
		}
		unsigned root;
		uint8_t *p;
		if ((e = v4_sp_new(t, height, &root, &p)))
			goto done;
		struct v4_sp_rec entries[2] = {v4_sp_at(path[height - 1].page, 0),
					       add};
		entries[0].child = path[height - 1].block;
		v4_sp_store(p, entries, 2);
		be32enc(t->agf + (t->cnt ? 20 : 16), root);
		be32enc(t->agf + (t->cnt ? 32 : 28), height + 1);
	}
done:
	g_free(r);
	return e;
}

/* Remove one exact extent, then maintain half-full nodes. Prefer a
 * same-parent sibling, which allows the parent entry to be removed or
 * updated without changing a different branch. The loop can collapse
 * internal levels and eventually replace the root with its only child. */
static int
v4_sp_delete(struct v4_sp_tree *t, struct v4_sp_rec key)
{
	struct v4_sp_path path[V4_SP_HEIGHT];
	unsigned height;
	int e = v4_sp_path(t, key, path, &height);
	if (e)
		return e;
	struct v4_sp_rec *r = g_malloc(2 * V4_SP_LEAF * sizeof(*r), M_WAITOK);
	unsigned slot = path[0].slot;
	uint8_t *page = path[0].page;
	unsigned nr = v4_sp_unpack(page, r);
	if (slot >= nr || !v4_sp_same(r[slot], key)) {
		e = EIO;
		goto done;
	}
	memmove(r + slot, r + slot + 1, (nr - slot - 1) * sizeof(*r));
	v4_sp_store(page, r, --nr);
	for (unsigned level = 0; level < height; level++) {
		struct v4_sp_path *at = &path[level];
		uint8_t *p = at->page;
		unsigned count = be16dec(p + 6);
		if (level + 1 == height) {
			if (level && count == 1) {
				unsigned child = v4_sp_at(p, 0).child;
				uint8_t *q;
				if ((e = v4_sp_read(t, child, level - 1, &q)))
					goto done;
				if (be64dec(q + 8) != UINT64_MAX) {
					e = EIO;
					goto done;
				}
				be32enc(t->agf + (t->cnt ? 20 : 16), child);
				be32enc(t->agf + (t->cnt ? 32 : 28), height - 1);
				unsigned old = at->block;
				e = v4_sp_fl(t, &old, V4_AGFL_FROM_TREE);
			}
			break;
		}
		struct v4_sp_path *up = &path[level + 1];
		uint8_t *parent = up->page;
		unsigned pos = up->slot, children = be16dec(parent + 6);
		if (count >= v4_sp_cap(level) / 2) {
			v4_sp_parent_key(parent, pos, p, at->block);
			continue;
		}
		if (children < 2) {
			e = EIO;
			goto done;
		}
		bool use_right = pos + 1 < children;
		unsigned sibling =
		    v4_sp_at(parent, use_right ? pos + 1 : pos - 1).child;
		uint8_t *q;
		if ((e = v4_sp_read(t, sibling, level, &q)))
			goto done;
		uint8_t *left = use_right ? p : q, *right = use_right ? q : p;
		unsigned lb = use_right ? at->block : sibling,
			 rb = use_right ? sibling : at->block;
		unsigned lslot = use_right ? pos : pos - 1;
		if (lb == rb || be32dec(left + 12) != rb ||
		    be32dec(right + 8) != lb ||
		    be16dec(q + 6) < v4_sp_cap(level) / 2) {
			e = EIO;
			goto done;
		}
		unsigned total = v4_sp_unpack(left, r);
		total += v4_sp_unpack(right, r + total);
		if (total <= v4_sp_cap(level)) {
			unsigned next = be32dec(right + 12);
			if ((e = v4_sp_backlink(t, level, next, rb, lb)))
				goto done;
			v4_sp_store(left, r, total);
			be32enc(left + 12, next);
			unsigned block = rb;
			if ((e = v4_sp_fl(t, &block, V4_AGFL_FROM_TREE)))
				goto done;
			v4_sp_parent_key(parent, lslot, left, lb);
			unsigned pn = v4_sp_unpack(parent, r);
			memmove(r + lslot + 1, r + lslot + 2,
				(pn - lslot - 2) * sizeof(*r));
			v4_sp_store(parent, r, pn - 1);
		} else {
			unsigned half = total / 2;
			v4_sp_store(left, r, half);
			v4_sp_store(right, r + half, total - half);
			v4_sp_parent_key(parent, lslot, left, lb);
			v4_sp_parent_key(parent, lslot + 1, right, rb);
		}
	}
done:
	g_free(r);
	return e;
}

/* Last CNT key determines the longest extent. No maximum-size scan. */
static int
v4_sp_longest(struct v4_sp_tree *t, unsigned *length)
{
	struct v4_sp_rec prev, next, key = {UINT32_MAX, UINT32_MAX, 0};
	int e = v4_sp_neighbors(t, key, &prev, &next);
	if (e)
		return e;
	if (next.len)
		return EIO;
	*length = prev.len;
	return 0;
}

static int
v4_sp_remove_pair(struct v4_sp_tree *b, struct v4_sp_tree *c, struct v4_sp_rec r)
{
	int e = v4_sp_delete(b, r);
	return e ? e : v4_sp_delete(c, r);
}

static int
v4_sp_add_pair(struct v4_sp_tree *b, struct v4_sp_tree *c, struct v4_sp_rec r)
{
	int e = v4_sp_insert(b, r);
	return e ? e : v4_sp_insert(c, r);
}

/*
 * Reduce an extent in place without moving its key to a different leaf.
 * The BNO key keeps the same start. The minimum CNT key can only become
 * smaller, so its slot and every first-child ancestor remain valid.
 * This is the path used to build the AGFL without requiring an AGFL
 * block to insert a replacement extent (a circular dependency).
 */
static int
v4_sp_shrink_min(struct v4_sp_tree *tree, struct v4_sp_rec original,
		 unsigned remaining_length)
{
	struct v4_sp_path path[V4_SP_HEIGHT];
	unsigned depth;
	int error = v4_sp_path(tree, original, path, &depth);
	if (error)
		return error;
	unsigned leaf_slot = path[0].slot;
	uint8_t *leaf = path[0].page;
	if (!remaining_length || remaining_length >= original.len ||
	    leaf_slot >= be16dec(leaf + 6) ||
	    !v4_sp_same(v4_sp_at(leaf, leaf_slot), original) ||
	    (tree->cnt && leaf_slot))
		return EIO;
	if (tree->cnt)
		for (unsigned level = 1; level < depth; level++)
			if (path[level].slot)
				return EIO;
	original.len = remaining_length;
	v4_sp_put(leaf, leaf_slot, original);
	for (unsigned level = 1; level < depth; level++)
		v4_sp_parent_key(path[level].page, path[level].slot,
				 path[level - 1].page, path[level - 1].block);
	return 0;
}

/*
 * Stage new AGFL entries in the same transaction as the allocator.
 * Steal blocks from the end of the minimum-size free extent. If it is
 * consumed entirely, remove its two records (a delete can merge, but
 * never split a tree). Otherwise shrink both keys in place. We account
 * for these blocks as AGFL, not as used btree blocks or file data.
 * Global free blocks include the AGFL, hence the superblock free total
 * is unchanged. The caller retains the updated AGF counters.
 *
 * Aim for twice the maximum one-pair split budget. This is headroom,
 * not a mandatory reservation: preserve an adequate user extent and
 * proceed with the remaining AGFL if the desired reserve is unavailable.
 */
static int
v4_sp_refill(struct v4_sp_tree *by_start, struct v4_sp_tree *by_length,
	     unsigned requested_length, unsigned *free_blocks)
{
	uint8_t *agf = by_start->agf;
	unsigned bno_height = be32dec(agf + V4_AGF_BNO_LEVEL);
	unsigned cnt_height = be32dec(agf + V4_AGF_CNT_LEVEL);
	if (!bno_height || !cnt_height || bno_height > V4_SP_HEIGHT ||
	    cnt_height > V4_SP_HEIGHT)
		return EOPNOTSUPP;
	unsigned reserve_goal = 2 * (bno_height + cnt_height + 2);
	if (be32dec(agf + V4_AGF_FLCOUNT) > V4_SP_FL)
		return EIO;
	while (be32dec(agf + V4_AGF_FLCOUNT) < reserve_goal && *free_blocks > requested_length) {
		struct v4_sp_rec smallest, previous, lower_bound = {0, 0, 0};
		int error = v4_sp_neighbors(by_length, lower_bound, &previous, &smallest);
		if (error)
			return error;
		if (previous.len || !smallest.len || smallest.len > *free_blocks)
			return EIO;
		unsigned reserve_needed = reserve_goal - be32dec(agf + V4_AGF_FLCOUNT);
		unsigned transfer = MIN(reserve_needed, smallest.len);
		transfer = MIN(transfer, *free_blocks - requested_length);
		/* If all extents are adequate, preserve the only candidate
		 * without having to inspect the rest of the tree. */
		if (requested_length && smallest.len >= requested_length)
			transfer = MIN(transfer, smallest.len - requested_length);
		if (!transfer)
			break;
		if (transfer == smallest.len) {
			if ((error = v4_sp_remove_pair(by_start, by_length, smallest)))
				return error;
		} else {
			unsigned remaining = smallest.len - transfer;
			if ((error = v4_sp_shrink_min(by_start, smallest, remaining)) ||
			    (error = v4_sp_shrink_min(by_length, smallest, remaining)))
				return error;
		}
		/* A merge may have returned further blocks; leave enough
		 * ring entries for all blocks just removed from the trees. */
		if (transfer > V4_SP_FL - be32dec(agf + V4_AGF_FLCOUNT))
			return EOPNOTSUPP;
		for (unsigned offset = smallest.len - transfer; offset < smallest.len;
		     offset++) {
			unsigned agbno = smallest.start + offset;
			if ((error = v4_sp_fl(by_start, &agbno, V4_AGFL_FROM_FREE_SPACE)))
				return error;
		}
		*free_blocks -= transfer;
		be32enc(agf + V4_AGF_FREEBLKS, *free_blocks);
	}
	return 0;
}

/*
 * Search the CNT index for the smallest extent that contains an
 * AG-relative aligned run. For alignment-one this is a single lower
 * bound lookup. An aligned inode chunk may fit in an extent shorter
 * than twice the chunk size minus one; do not reject that case.
 *
 * The next search key is strictly greater than the previous key in
 * (length,start) order. The validated AG bounds keep the increment safe.
 */
static int
v4_sp_aligned_candidate(struct v4_sp_tree *by_length, unsigned length,
    unsigned alignment, struct v4_sp_rec *extent, unsigned *aligned_start)
{
	struct v4_sp_rec previous, search_key = {0, length, 0};
	for (;;) {
		int error = v4_sp_neighbors(by_length, search_key, &previous, extent);
		if (error)
			return error;
		if (!extent->len || extent->len < length)
			return ENOSPC;
		uint64_t candidate = roundup2((uint64_t)extent->start, alignment);
		if (candidate - extent->start <= extent->len - length) {
			*aligned_start = candidate;
			return 0;
		}
		search_key = (struct v4_sp_rec){extent->start + 1, extent->len, 0};
	}
}

/* Both operations either complete in the enclosing transaction or leave
 * no published metadata. The caller rolls back a failed attempt before
 * trying another AG. An allocation uses the smallest adequate CNT key. */
static int
v4_space_with_alignment(struct v4_tx *transaction, unsigned allocation_group,
	 unsigned length, unsigned alignment, uint64_t *physical_block,
	 bool returning_space)
{
	struct volume *fs = transaction->fs;
	uint64_t group_base = (uint64_t)allocation_group * fs->agsize;
	uint8_t *agf, *superblock;
	int error = v4_header(transaction, allocation_group, false, &agf);
	if (error)
		return error;
	if (!length || !alignment || !powerof2(alignment) ||
	    (returning_space && alignment != 1))
		return EINVAL;
	if (!returning_space && be32dec(agf + V4_AGF_LONGEST) < length)
		return ENOSPC;
	if ((error = v4_get(transaction, 0, 0x9000, &superblock)))
		return error;
	/* sb_fdblocks includes ordinary free space, AGFL entries and
	 * non-root free-space btree blocks. AGF freeblks counts only the
	 * extents in the BNO and CNT indexes. */
	uint64_t global_free_blocks = be64dec(superblock + 144);
	unsigned free_blocks = be32dec(agf + V4_AGF_FREEBLKS);
	unsigned longest_extent;
	struct v4_sp_tree by_start = {transaction, agf, group_base, allocation_group, false};
	struct v4_sp_tree by_length = {transaction, agf, group_base, allocation_group, true};
	if (be32dec(superblock) != XROOT || global_free_blocks > fs->blocks ||
	    free_blocks > be32dec(agf + V4_AGF_LENGTH))
		return EIO;
	if ((error = v4_sp_longest(&by_length, &longest_extent)))
		return error;
	if (longest_extent != be32dec(agf + V4_AGF_LONGEST))
		return EIO;
	if (!returning_space && (global_free_blocks < length || free_blocks < length))
		return ENOSPC;
	/* If the longest extent is just large enough for an aligned
	 * chunk, do not consume its alignment headroom to refill AGFL.
	 * Existing reserved blocks remain available for the update. */
	uint64_t allocation_headroom = (uint64_t)length + alignment - 1;
	if (longest_extent >= allocation_headroom || alignment == 1) {
		unsigned reserved_length = returning_space ? 0 : (unsigned)allocation_headroom;
		if ((error = v4_sp_refill(&by_start, &by_length, reserved_length,
		    &free_blocks)))
			return error;
	}
	struct v4_sp_rec previous, next, extent = {0};
	if (!returning_space) {
		if (global_free_blocks < length || free_blocks < length)
			return ENOSPC;
		unsigned aligned_start;
		if ((error = v4_sp_aligned_candidate(&by_length, length,
		    alignment, &extent, &aligned_start)))
			return error;
		if ((error = v4_sp_remove_pair(&by_start, &by_length, extent)))
			return error;
		*physical_block = group_base + aligned_start;
		unsigned prefix_length = aligned_start - extent.start;
		unsigned suffix_length = extent.len - prefix_length - length;
		if (prefix_length) {
			struct v4_sp_rec prefix = {extent.start, prefix_length, 0};
			if ((error = v4_sp_add_pair(&by_start, &by_length, prefix)))
				return error;
		}
		if (suffix_length) {
			struct v4_sp_rec suffix = {aligned_start + length, suffix_length, 0};
			if ((error = v4_sp_add_pair(&by_start, &by_length, suffix)))
				return error;
		}
		global_free_blocks -= length;
		free_blocks -= length;
	} else {
		if (!v4_range(fs, *physical_block, length) ||
		    *physical_block / fs->agsize != allocation_group ||
		    global_free_blocks + length > fs->blocks ||
		    length > be32dec(agf + V4_AGF_LENGTH) - free_blocks)
			return EIO;
		extent = (struct v4_sp_rec){*physical_block - group_base, length, 0};
		if ((error = v4_sp_neighbors(&by_start, extent, &previous, &next)))
			return error;
		/* Detect double free or overlap before modifying either tree.
		 * Coalesce physical neighbors; update both indexes together. */
		if ((previous.len && previous.start + previous.len > extent.start) ||
		    (next.len && next.start < extent.start + extent.len))
			return EIO;
		if (previous.len && previous.start + previous.len == extent.start) {
			if ((error = v4_sp_remove_pair(&by_start, &by_length, previous)))
				return error;
			extent.start = previous.start;
			extent.len += previous.len;
		}
		if (next.len && next.start == extent.start + extent.len) {
			if ((error = v4_sp_remove_pair(&by_start, &by_length, next)))
				return error;
			extent.len += next.len;
		}
		if ((error = v4_sp_add_pair(&by_start, &by_length, extent)))
			return error;
		global_free_blocks += length;
		free_blocks += length;
	}
	if ((error = v4_sp_longest(&by_length, &longest_extent)))
		return error;
	be32enc(agf + V4_AGF_FREEBLKS, free_blocks);
	be32enc(agf + V4_AGF_LONGEST, longest_extent);
	be64enc(superblock + 144, global_free_blocks);
	return 0;
}


/* All ordinary data/metadata allocations keep their original first-fit
 * within the smallest CNT extent. Inode chunks require AG alignment. */
static int
v4_space(struct v4_tx *transaction, unsigned allocation_group,
    unsigned length, uint64_t *physical_block, bool returning_space)
{
	return v4_space_with_alignment(transaction, allocation_group, length,
	    1, physical_block, returning_space);
}
