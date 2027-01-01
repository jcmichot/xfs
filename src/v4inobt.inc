/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * V4 INOBT. Each leaf record covers 64 inodes. Internal keys and short
 * AG-relative pointers occupy separate arrays, including in the root.
 * The 32-bit AG inode namespace bounds the height for 4 KiB blocks.
 */
#define V4_IB_MAGIC 0x49414254
#define V4_IB_HEIGHT 5
#define V4_IB_LEAF ((BS - 16) / 16)
#define V4_IB_NODE ((BS - 16) / 8)
#define V4_IB_PTR (16 + 4 * V4_IB_NODE)

struct v4_ib_path {
	uint8_t *page;
	unsigned block, slot;
};

static int
v4_ib_read(struct v4_tx *tx, unsigned ag, unsigned block, unsigned level,
	   uint8_t **out)
{
	struct volume *fs = tx->fs;
	uint64_t disk = (uint64_t)ag * fs->agsize + block;
	if (block < 3 || block >= fs->agsize || disk >= fs->blocks)
		return EIO;
	int e = v4_get(tx, disk * 8, 0x2000, out);
	if (e)
		return e;
	uint8_t *p = *out;
	unsigned count = be16dec(p + 6);
	if (be32dec(p) != V4_IB_MAGIC || be16dec(p + 4) != level ||
	    count > (level ? V4_IB_NODE : V4_IB_LEAF) || (level && !count))
		return EIO;
	uint64_t end = 0;
	for (unsigned j = 0; j < count; j++) {
		uint8_t *r = p + 16 + j * (level ? 4 : 16);
		uint64_t key = be32dec(r);
		if (key < end)
			return EIO;
		end = key + (level ? 1 : 64);
		if (level) {
			unsigned child = be32dec(p + V4_IB_PTR + j * 4);
			if (child < 3 || child == block || child >= fs->agsize)
				return EIO;
		} else {
			uint64_t base = disk - block;
			unsigned first = key >> fs->inoplog;
			if ((key & ((1U << fs->inoplog) - 1)) ||
			    first >= fs->agsize || end > (1ULL << 32) ||
			    !v4_range(fs, base + first, 64U >> fs->inoplog) ||
			    be32dec(r + 4) != __builtin_popcountll(be64dec(r + 8)))
				return EIO;
		}
	}
	return 0;
}

/* A selected leaf cannot account for more free inodes than the AGI.
 * If it is the last leaf and preceding leaves were full, require equality. */
static int
v4_ib_available(const uint8_t *p, unsigned total, bool last)
{
	unsigned available = 0;
	for (unsigned j = 0; j < be16dec(p + 6); j++)
		available += be32dec(p + 20 + j * 16);
	return available > total || (last && available != total) ? EIO : 0;
}

/* Follow the left spine and then scan siblings. Retain only the modified
 * leaf in the transaction, even if all free bits are in the last leaf. */
static int
v4_ib_free_record(struct v4_tx *tx, unsigned ag, uint8_t *agi, uint8_t **pick)
{
	unsigned block = be32dec(agi + 20), height = be32dec(agi + 24);
	unsigned prev = UINT32_MAX, left = be32dec(agi + 16) / 64;
	uint64_t limit = 0;
	unsigned expected = 0;
	for (unsigned level = height - 1;;) {
		uint8_t *p;
		unsigned before = tx->count;
		int e = v4_ib_read(tx, ag, block, level, &p);
		if (e)
			return e;
		unsigned nr = be16dec(p + 6);
		if (tx->count == before || !nr || be32dec(p + 8) != prev ||
		    (level + 1 == height && be32dec(p + 12) != UINT32_MAX))
			return EIO;
		if (expected && be32dec(p + 16) != expected)
			return EIO;
		if (level) {
			expected = be32dec(p + 16);
			block = be32dec(p + V4_IB_PTR);
			level--;
		} else {
			if (nr > left || be32dec(p + 16) < limit)
				return EIO;
			left -= nr;
			expected = 0;
			if ((left == 0) != (be32dec(p + 12) == UINT32_MAX) ||
			    v4_ib_available(p, be32dec(agi + 28), left == 0))
				return EIO;
			for (unsigned j = 0; j < nr; j++) {
				uint8_t *r = p + 16 + j * 16;
				if (be64dec(r + 8)) {
					*pick = r;
					return 0;
				}
			}
			limit = (uint64_t)be32dec(p + nr * 16) + 64;
			prev = block;
			block = be32dec(p + 12);
			if (!left || block == UINT32_MAX)
				return EIO;
		}
		g_free(tx->item[--tx->count].data);
	}
}

/*
 * Find a previously selected AG-relative inode chunk by its logical key.
 * No disk pointer or bitmap is cached. Rewalk the current tree, validate
 * child low keys and range bounds, and retain only the selected leaf.
 * A missing or full chunk is a normal cache miss, not ENOSPC. The caller
 * can always fall back to the full sibling scan.
 */
static int
v4_ib_hint_record(struct v4_tx *tx, unsigned allocation_group, uint8_t *agi,
    uint32_t chunk_start_inode, uint8_t **record)
{
	unsigned height = be32dec(agi + 24), block = be32dec(agi + 20);
	uint32_t expected_low_key = 0;
	uint64_t upper_key = 1ULL << 32;
	if (!height || height > V4_IB_HEIGHT)
		return EOPNOTSUPP;
	if (chunk_start_inode % 64)
		return ENOENT;
	for (unsigned depth = height; depth > 0; depth--) {
		unsigned level = depth - 1, saved_count = tx->count;
		uint8_t *page;
		int error = v4_ib_read(tx, allocation_group, block, level, &page);
		if (error)
			return error;
		unsigned records = be16dec(page + 6);
		unsigned stride = level ? 4 : 16;
		if (!records ||
		    (depth == height && be64dec(page + 8) != UINT64_MAX) ||
		    (depth < height && be32dec(page + 16) != expected_low_key) ||
		    (uint64_t)be32dec(page + 16 + (records - 1) * stride) +
		        (level ? 1 : 64) > upper_key)
			return EIO;
		/* Binary search for the last key not greater than the hint. */
		unsigned low = 0, high = records;
		while (low < high) {
			unsigned middle = low + (high - low) / 2;
			if (be32dec(page + 16 + middle * stride) <= chunk_start_inode)
				low = middle + 1;
			else
				high = middle;
		}
		if (level && low) {
			unsigned slot = low - 1;
			expected_low_key = be32dec(page + 16 + slot * 4);
			if (slot + 1 < records)
				upper_key = be32dec(page + 16 + (slot + 1) * 4);
			block = be32dec(page + V4_IB_PTR + slot * 4);
		} else if (!level) {
			if ((height == 1 && records * 64 != be32dec(agi + 16)) ||
			    v4_ib_available(page, be32dec(agi + 28), height == 1))
				return EIO;
			/* Prefer the hinted chunk, then another free chunk in the
			 * same validated leaf. */
			if (low) {
				uint8_t *candidate = page + 16 + (low - 1) * 16;
				if (be64dec(candidate + 8)) {
					*record = candidate;
					return 0;
				}
			}
			for (unsigned slot = 0; slot < records; slot++) {
				uint8_t *candidate = page + 16 + slot * 16;
				if (be64dec(candidate + 8)) {
					*record = candidate;
					return 0;
				}
			}
		}
		if (tx->count > saved_count)
			g_free(tx->item[--tx->count].data);
		if (!level || !low)
			return ENOENT;
	}
	return ENOENT;
}

/* Tree blocks must stay in their own AG. The space allocator accounts
 * for each block in the same transaction as the inode chunk. */
static int
v4_ib_new(struct v4_tx *tx, unsigned ag, unsigned level, unsigned *block,
	  uint8_t **page)
{
	uint64_t disk;
	int e = v4_space(tx, ag, 1, &disk, false);
	if (e)
		return e;
	unsigned before = tx->count;
	if ((e = v4_get(tx, disk * 8, 0x2000, page)))
		return e;
	if (before == tx->count)
		return EIO;
	*block = disk % tx->fs->agsize;
	memset(*page, 0, BS);
	be32enc(*page, V4_IB_MAGIC);
	be16enc(*page + 4, level);
	be64enc(*page + 8, UINT64_MAX);
	return 0;
}

/* Use a packed scratch array while splitting, then restore the XFS
 * on-disk key/pointer spacing on each side. */
static void
v4_ib_store(uint8_t *p, unsigned level, const uint8_t *items, unsigned count)
{
	memset(p + 16, 0, BS - 16);
	be16enc(p + 6, count);
	if (!level) {
		memcpy(p + 16, items, count * 16);
		return;
	}
	for (unsigned j = 0; j < count; j++) {
		memcpy(p + 16 + j * 4, items + 8 * j, 4);
		memcpy(p + V4_IB_PTR + j * 4, items + 8 * j + 4, 4);
	}
}

static int
v4_ib_insert(struct v4_tx *tx, unsigned ag, uint8_t *agi, unsigned start,
	     uint8_t **record)
{
	struct v4_ib_path path[V4_IB_HEIGHT];
	unsigned height = be32dec(agi + 24), block = be32dec(agi + 20);
	uint64_t ceiling = 1ULL << 32;
	unsigned expected = 0;
	int e;
	for (unsigned i = height; i > 0; i--) {
		unsigned level = i - 1;
		uint8_t *p;
		if ((e = v4_ib_read(tx, ag, block, level, &p)))
			return e;
		unsigned nr = be16dec(p + 6), slot = 0;
		if (!level && v4_ib_available(p, 0, true))
			return EIO;
		if (i == height) {
			if (be64dec(p + 8) != UINT64_MAX ||
			    (!level && nr * 64 != be32dec(agi + 16)))
				return EIO;
		} else if (!nr || be32dec(p + 16) != expected)
			return EIO;
		if (level) {
			while (slot + 1 < nr &&
			       be32dec(p + 16 + (slot + 1) * 4) <= start)
				slot++;
			expected = be32dec(p + 16 + slot * 4);
			if (slot + 1 < nr)
				ceiling = be32dec(p + 16 + (slot + 1) * 4);
		} else {
			while (slot < nr && be32dec(p + 16 + slot * 16) < start)
				slot++;
			if (slot < nr)
				ceiling = be32dec(p + 16 + slot * 16);
			if ((slot && (uint64_t)be32dec(p + slot * 16) + 64 > start) ||
			    (uint64_t)start + 64 > ceiling)
				return EIO;
		}
		path[level] = (struct v4_ib_path){p, block, slot};
		if (level)
			block = be32dec(p + V4_IB_PTR + slot * 4);
	}

	/* A split inserts the right sibling after the original child. Even
	 * without a split a smaller first key may propagate to the root. */
	uint8_t *items = g_malloc(BS + 16, M_WAITOK);
	unsigned key = start, child = 0;
	e = 0;
	for (unsigned level = 0; level < height; level++) {
		struct v4_ib_path *at = &path[level];
		uint8_t *p = at->page;
		unsigned nr = be16dec(p + 6), pos = at->slot, stride = level ? 8 : 16;
		if (level) {
			be32enc(p + 16 + pos * 4, be32dec(path[level - 1].page + 16));
			if (!child)
				continue;
			pos++;
			for (unsigned j = 0; j < nr; j++) {
				memcpy(items + 8 * j, p + 16 + j * 4, 4);
				memcpy(items + 8 * j + 4, p + V4_IB_PTR + j * 4, 4);
			}
		} else
			memcpy(items, p + 16, nr * 16);
		uint8_t *r = items + pos * stride;
		memmove(r + stride, r, (nr - pos) * stride);
		be32enc(r, key);
		be32enc(r + 4, level ? child : 64);
		if (!level)
			be64enc(r + 8, UINT64_MAX);
		nr++;
		child = 0;
		if (nr <= (level ? V4_IB_NODE : V4_IB_LEAF)) {
			v4_ib_store(p, level, items, nr);
			if (!level)
				*record = p + 16 + pos * 16;
			continue;
		}
		uint8_t *right;
		if ((e = v4_ib_new(tx, ag, level, &child, &right)))
			goto out;
		unsigned next = be32dec(p + 12);
		if (next != UINT32_MAX) {
			uint8_t *neighbor;
			if ((e = v4_ib_read(tx, ag, next, level, &neighbor)))
				goto out;
			if (be32dec(neighbor + 8) != at->block || neighbor == p) {
				e = EIO;
				goto out;
			}
			be32enc(neighbor + 8, child);
		}
		be32enc(right + 8, at->block);
		be32enc(right + 12, next);
		be32enc(p + 12, child);
		unsigned half = nr / 2;
		v4_ib_store(p, level, items, half);
		v4_ib_store(right, level, items + stride * half, nr - half);
		if (!level)
			*record = pos < half ? p + 16 + pos * 16
					     : right + 16 + (pos - half) * 16;
		key = be32dec(right + 16);
	}
	if (child) {
		uint8_t *root;
		if (height == V4_IB_HEIGHT) {
			e = EOPNOTSUPP;
			goto out;
		}
		if ((e = v4_ib_new(tx, ag, height, &block, &root)))
			goto out;
		be16enc(root + 6, 2);
		be32enc(root + 16, be32dec(path[height - 1].page + 16));
		be32enc(root + 20, key);
		be32enc(root + V4_IB_PTR, path[height - 1].block);
		be32enc(root + V4_IB_PTR + 4, child);
		be32enc(agi + 20, block);
		be32enc(agi + 24, height + 1);
	}
out:
	g_free(items);
	return e;
}
