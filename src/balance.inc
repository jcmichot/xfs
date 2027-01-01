/* SPDX-License-Identifier: BSD-2-Clause
 * Path-based BMAP updates. Level zero is the data leaf. Parent updates
 * propagate only when a child is inserted or removed. All pages are
 * private until the allocation transaction has committed.
 */
/* The attribute fork reduces the inline root capacity. */
static unsigned root_space(const uint8_t *ip)
{
	return ip[82] ? 8U * ip[82] : 512 - CORE;
}
#define BK(p, i) ((p) + 72 + 8 * (i))
#define BP(p, i) BK(p, BM_LIMIT + (i))

static int node_reserve(struct changes *c, struct ranges *r, uint8_t *ip,
			unsigned level, uint8_t **out, uint64_t *disk)
{
	struct interval *tail = &r->item[r->count - 1];
	unsigned nr = be16dec(c->rmap + 6);
	if (nr >= c->rm_capacity || tail->length < 2 || !be64dec(c->ag + 144))
		return ENOSPC;
	uint8_t *rec = c->rmap + 56 + 24 * nr;
	*disk = c->base + tail->start;
	be32enc(rec, tail->start++);
	tail->length--;
	be32enc(rec + 4, 1);
	be64enc(rec + 8, be64dec(ip + 152));
	be64enc(rec + 16, BM_OWNER);
	/* Linux requires consecutive metadata blocks of one inode to
	 * share a single reverse mapping, without a logical offset. */
	if (nr && be64dec(rec - 16) == be64dec(ip + 152) &&
	    be64dec(rec - 8) == BM_OWNER &&
	    be32dec(rec - 24) + be32dec(rec - 20) == be32dec(rec)) {
		be32enc(rec - 20, be32dec(rec - 20) + 1);
		memset(rec, 0, 24);
	} else
		be16enc(c->rmap + 6, nr + 1);
	be64enc(c->ag + 144, be64dec(c->ag + 144) - 1);
	be64enc(ip + 64, be64dec(ip + 64) + 1);
	uint8_t *p = *out = g_malloc(BS, M_WAITOK);
	memset(p, 0, BS);
	be32enc(p, 0x424d4133);
	be16enc(p + 4, level);
	memset(p + 8, 255, 16);
	be64enc(p + 24, *disk * 8);
	memcpy(p + 40, c->bm + 40, 16);
	be64enc(p + 56, be64dec(ip + 152));
	return 0;
}

static int node_return(struct changes *c, struct ranges *r, uint8_t *ip,
		       uint64_t disk)
{
	if (disk < c->base || disk - c->base >= be32dec(c->ag + 84) ||
	    !be64dec(ip + 64))
		return EOPNOTSUPP;
	int e = EIO;
	/* Interior removal leaves two disjoint runs with identical owners. */
	unsigned block = disk - c->base;
	for (unsigned i = 0; i < be16dec(c->rmap + 6); i++) {
		uint8_t *rec = c->rmap + 56 + i * 24;
		unsigned first = be32dec(rec), len = be32dec(rec + 4);
		if (be64dec(rec + 8) != be64dec(ip + 152) ||
		    be64dec(rec + 16) != BM_OWNER || block < first ||
		    block - first >= len)
			continue;
		if (len == 1)
			e = drop_owner(c, r, disk, 1, be64dec(ip + 152),
				       BM_OWNER);
		else {
			bool middle =
			    block != first && block - first != len - 1;
			unsigned nr = be16dec(c->rmap + 6);
			if (middle && nr >= c->rm_capacity)
				return ENOSPC;
			e = return_range(r, block, 1);
			if (e)
				return e;
			if (middle) {
				memmove(rec + 24, rec, 24 * (nr - i));
				be32enc(rec + 4, block - first);
				be32enc(rec + 24, block + 1);
				be32enc(rec + 28, len - (block - first) - 1);
				be16enc(c->rmap + 6, nr + 1);
			} else {
				if (block == first)
					be32enc(rec, first + 1);
				be32enc(rec + 4, len - 1);
			}
		}
		break;
	}
	if (!e) {
		be64enc(c->ag + 144, be64dec(c->ag + 144) + 1);
		be64enc(ip + 64, be64dec(ip + 64) - 1);
	}
	return e;
}

/* Update the back link in the next sibling in the same commit.
 * Use a private page and verify its original forward relationship. */
static int backlink(struct volume *fs, struct changes *c, unsigned level,
		    uint64_t next_pointer, uint64_t old_block, uint64_t replacement_block,
		    uint64_t ino)
{
	if (next_pointer == UINT64_MAX)
		return 0;
	struct bm_frame *f = &c->path[10 + level];
	uint64_t next_block;
	if (f->page || physical(fs, next_pointer, &next_block) || !next_block ||
	    owner_check(fs, next_block, 1, ino, BM_OWNER))
		return EIO;
	int e = read_block(fs, next_block, &f->page);
	if (e)
		return e;
	uint8_t *p = f->page;
	if (be32dec(p) != 0x424d4133 || be16dec(p + 4) != level ||
	    be64dec(p + 8) != encoded_fsb(fs, old_block) ||
	    be64dec(p + 24) != next_block * 8 ||
	    memcmp(p + 40, fs->uuid, 16) || be64dec(p + 56) != ino ||
	    !valid_crc(p, BS, 64))
		return EIO;
	be64enc(p + 8, encoded_fsb(fs, replacement_block));
	f->disk = next_block;
	f->dirty = true;
	return 0;
}

/* A boundary merge retains the left child under its original parent.
 * Check both sibling chains before modifying either tree. */
static int previous_child(struct volume *fs, struct bm_frame *parent,
			  unsigned level, uint64_t ino, uint64_t *child)
{
	uint64_t disk;
	if (physical(fs, be64dec(parent->page + 8), &disk) || !disk ||
	    owner_check(fs, disk, 1, ino, BM_OWNER))
		return EIO;
	uint8_t *p;
	int e = read_block(fs, disk, &p);
	if (e)
		return e;
	unsigned nr = be16dec(p + 6);
	if (!nr || nr > BM_LIMIT || be32dec(p) != 0x424d4133 ||
	    be16dec(p + 4) != level + 1 || be64dec(p + 16) != encoded_fsb(fs, parent->disk) ||
	    be64dec(p + 24) != disk * 8 ||
	    memcmp(p + 40, parent->page + 40, 24) || !valid_crc(p, BS, 64))
		e = EIO;
	else
		*child = be64dec(BP(p, nr - 1));
	g_free(p);
	return e;
}

/* Propagate the new lower bound until reaching a non-leftmost slot. */
static void set_minimum(struct changes *c, uint8_t *ip, unsigned level,
			uint64_t key)
{
	unsigned height = be16dec(ip + CORE);
	for (; level <= height; level++) {
		unsigned slot = c->slot[level];
		if (level == height) {
			be64enc(ip + CORE + 4 + 8 * slot, key);
			c->root_dirty = true;
		} else {
			be64enc(BK(c->path[level].page, slot), key);
			c->path[level].dirty = true;
		}
		if (slot)
			break;
	}
}

#include "redistribute.inc"
/* Insert a separator after the last child. A compact full inode root
 * moves into one long-format block and gains one level. */
static int push_key(struct volume *fs, struct changes *c, struct ranges *r,
		    uint8_t *ip, unsigned level, uint64_t key, uint64_t ptr)
{
	bool root = level == be16dec(ip + CORE);
	struct bm_frame *f = &c->path[level];
	uint8_t *p = root ? ip + CORE : f->page;
	unsigned cap = root ? (root_space(ip) - 4) / 16 : BM_LIMIT;
	uint8_t *keys = p + (root ? 4 : 72), *ptrs = keys + 8 * cap;
	unsigned nr = be16dec(p + (root ? 2 : 6));
	unsigned at = c->slot[level] + 1;
	if (!nr || nr > cap || at > nr || key <= be64dec(keys + 8 * (at - 1)) ||
	    (at < nr && key >= be64dec(keys + 8 * at)))
		return EIO;
	if (root)
		c->root_dirty = true;
	else
		f->dirty = true;
	/* Carry the displaced entry forward, leaving the last pair
	 * in registers for both normal insertion and overflow. */
	for (unsigned i = at; i < nr; i++) {
		uint64_t oldkey = be64dec(keys + 8 * i),
			 oldptr = be64dec(ptrs + 8 * i);
		be64enc(keys + 8 * i, key);
		be64enc(ptrs + 8 * i, ptr);
		key = oldkey;
		ptr = oldptr;
	}
	if (nr < cap) {
		be64enc(keys + nr * 8, key);
		be64enc(ptrs + nr * 8, ptr);
		be16enc(p + (root ? 2 : 6), nr + 1);
		return 0;
	}
	if (!root) {
		bool moved = false;
		int error = bm_spread(fs, c, ip, level, true, key, ptr, &moved);
		if (error || moved)
			return error;
	}
	if (level >= 9)
		return EFBIG;
	int e = node_reserve(c, r, ip, level, &f->peer, &f->peer_disk);
	if (e)
		return e;
	uint8_t *q = f->peer;
	unsigned left = root ? 0 : (nr + 1) / 2;
	unsigned moved = nr - left;
	memcpy(BK(q, 0), keys + left * 8, moved * 8);
	memcpy(BP(q, 0), ptrs + left * 8, moved * 8);
	be64enc(BK(q, moved), key);
	be64enc(BP(q, moved), ptr);
	be16enc(q + 6, moved + 1);
	if (root) {
		memset(ip + CORE, 0, root_space(ip));
		be16enc(ip + CORE, level + 1);
		be16enc(ip + CORE + 2, 1);
		be64enc(ip + CORE + 4, be64dec(BK(q, 0)));
		be64enc(ip + CORE + 4 + 8 * ((root_space(ip) - 4) / 16),
			encoded_fsb(fs, f->peer_disk));
		return 0;
	}
	be16enc(p + 6, left);
	be64enc(q + 16, be64dec(p + 16));
	if ((e = backlink(fs, c, level, be64dec(q + 16), f->disk, f->peer_disk,
			  be64dec(ip + 152))))
		return e;
	be64enc(p + 16, encoded_fsb(fs, f->peer_disk));
	be64enc(q + 8, encoded_fsb(fs, f->disk));
	return push_key(fs, c, r, ip, level + 1, be64dec(BK(q, 0)),
			encoded_fsb(fs, f->peer_disk));
}

static int split_leaf(struct volume *fs, struct changes *c, struct ranges *r,
		      uint8_t *ip)
{
	bool moved = false;
	int error = bm_spread(fs, c, ip, 0, true, 0, 0, &moved);
	if (error || moved)
		return error;
	unsigned left = (BM_LIMIT + 1) / 2;
	int e = node_reserve(c, r, ip, 0, &c->right, &c->right_disk);
	if (e)
		return e;
	memcpy(c->right + 72, c->bm + 72 + 16 * left,
	       16 * (BM_LIMIT + 1 - left));
	be16enc(c->right + 6, BM_LIMIT + 1 - left);
	be16enc(c->bm + 6, left);
	be64enc(c->right + 16, be64dec(c->bm + 16));
	if ((e = backlink(fs, c, 0, be64dec(c->right + 16), c->bm_disk,
			  c->right_disk, be64dec(ip + 152))))
		return e;
	be64enc(c->bm + 16, encoded_fsb(fs, c->right_disk));
	be64enc(c->right + 8, encoded_fsb(fs, c->bm_disk));
	return push_key(fs, c, r, ip, 1, be64dec(c->right + 72) >> 9,
			encoded_fsb(fs, c->right_disk));
}

static int join_edge(struct volume *fs, struct changes *c, struct ranges *r,
		     uint8_t *ip, unsigned level)
{
	struct bm_frame *f = &c->path[level], *parent = &c->path[level + 1];
	bool root = level + 1 == be16dec(ip + CORE);
	uint8_t *p = level ? f->page : c->bm;
	uint64_t disk = level ? f->disk : c->bm_disk;
	uint8_t *keys = root ? ip + CORE + 4 : BK(parent->page, 0);
	uint8_t *ptrs = root ? ip + CORE + 4 + 8 * ((root_space(ip) - 4) / 16)
			     : BP(parent->page, 0);
	uint8_t *count = root ? ip + CORE + 2 : parent->page + 6;
	unsigned nr = be16dec(count), n = be16dec(p + 6);
	unsigned at = c->slot[level + 1];
	if (!nr || !n || at >= nr || be64dec(ptrs + 8 * at) != encoded_fsb(fs, disk))
		return EIO;
	if (nr == 1) {
		if (root && level && n <= (root_space(ip) - 4) / 16) {
			int e = node_return(c, r, ip, disk);
			if (e)
				return e;
			memset(ip + CORE, 0, root_space(ip));
			be16enc(ip + CORE, level);
			be16enc(count, n);
			memcpy(keys, BK(p, 0), n * 8);
			memcpy(ptrs, BP(p, 0), n * 8);
			f->dirty = false;
			c->root_dirty = true;
			return 0;
		}
		return root || n >= BM_LIMIT / 2 ? 0 : EOPNOTSUPP;
	}
	bool across = !at && !root && be64dec(parent->page + 8) != UINT64_MAX;
	bool forward = !at && !across;
	uint64_t sibling_pointer, sibling;
retry_sibling:
	if (across) {
		int error = previous_child(fs, parent, level, be64dec(ip + 152),
					   &sibling_pointer);
		if (error)
			return error;
	} else
		sibling_pointer = be64dec(ptrs + 8 * (forward ? 1 : at - 1));
	if (physical(fs, sibling_pointer, &sibling) || !sibling ||
	    be64dec(p + (forward ? 16 : 8)) != sibling_pointer ||
	    owner_check(fs, sibling, 1, be64dec(ip + 152), BM_OWNER))
		return EIO;
	uint8_t *tmp;
	int e = read_block(fs, sibling, &tmp);
	if (e)
		return e;
	unsigned m = be16dec(tmp + 6);
	if (!m || m > BM_LIMIT || be32dec(tmp) != 0x424d4133 ||
	    be16dec(tmp + 4) != level ||
	    be64dec(tmp + (forward ? 8 : 16)) != encoded_fsb(fs, disk) ||
	    be64dec(tmp + 24) != sibling * 8 || memcmp(tmp + 40, p + 40, 24) ||
	    !valid_crc(tmp, BS, 64)) {
		g_free(tmp);
		return EIO;
	}
	if (m + n > BM_LIMIT) {
		g_free(tmp);
		if (n < BM_LIMIT / 2) {
			bool moved = false;
			int error =
			    bm_spread(fs, c, ip, level, false, 0, 0, &moved);
			if (error || moved)
				return error;
		}
		if (across) {
			across = false;
			forward = true;
			goto retry_sibling;
		}
		return n < BM_LIMIT / 2 ? EOPNOTSUPP : 0;
	}
	uint64_t left = forward ? disk : sibling,
		 right = forward ? sibling : disk;
	uint8_t *q = forward ? p : tmp, *discard = forward ? tmp : p;
	unsigned base = be16dec(q + 6), take = be16dec(discard + 6);
	uint64_t next = be64dec(discard + 16);
	if ((e = node_return(c, r, ip, right)) ||
	    (e = backlink(fs, c, level, next, right, left,
			  be64dec(ip + 152)))) {
		g_free(tmp);
		return e;
	}
	if (level) {
		memcpy(BK(q, base), BK(discard, 0), 8 * take);
		memcpy(BP(q, base), BP(discard, 0), 8 * take);
		f->page = q;
		f->disk = left;
		f->dirty = true;
	} else {
		memcpy(q + 72 + 16 * base, discard + 72, 16 * take);
		c->bm = q;
		c->bm_disk = left;
	}
	g_free(discard);
	be64enc(q + 16, next);
	if (forward)
		at++;
	memmove(keys + 8 * at, keys + 8 * (at + 1), 8 * (nr - at - 1));
	memmove(ptrs + 8 * at, ptrs + 8 * (at + 1), 8 * (nr - at - 1));
	be16enc(q + 6, m + n);
	be16enc(count, nr - 1);
	memset(keys + 8 * (nr - 1), 0, 8);
	memset(ptrs + 8 * (nr - 1), 0, 8);
	if (root) {
		c->root_dirty = true;
		return 0;
	}
	parent->dirty = true;
	if (across)
		set_minimum(c, ip, level + 2, be64dec(keys));
	return join_edge(fs, c, r, ip, level + 1);
}

/*
 * Trim the rightmost leaf. If a request crosses an entire leaf, retain
 * its first record until a merge/redistribution has made it reachable
 * in the preceding leaf. The caller repeats the transaction until the
 * requested EOF is reached. Every committed intermediate EOF is valid.
 */
static int
edge_trim(struct volume *fs, struct changes *c, struct ranges *ranges,
    uint8_t *inode)
{
	unsigned original_count = c->leaf_count, remaining = original_count;
	uint64_t keep_blocks = howmany(c->newsize, BS);
	const uint8_t *first_record = c->bm + 72;
	uint64_t first_offset = be64dec(first_record) >> 9;
	uint64_t first_length = be64dec(first_record + 8) & 0x1fffff;
	if (keep_blocks <= first_offset) {
		/* Do not leave an empty external leaf. Its predecessor can
		 * absorb the retained entry when join_edge runs below. */
		if (be64dec(c->bm + 8) == UINT64_MAX)
			return EOPNOTSUPP;
		keep_blocks = first_offset + first_length;
		c->newsize = keep_blocks * BS;
	}
	while (remaining) {
		uint8_t *extent = c->bm + 72 + 16 * (remaining - 1);
		uint64_t logical_block = be64dec(extent) >> 9;
		unsigned block_count = be64dec(extent + 8) & 0x1fffff;
		uint64_t disk_block;
		if (extent_physical(fs, extent, &disk_block))
			return EIO;
		unsigned retained = keep_blocks <= logical_block ? 0 :
		    MIN(keep_blocks - logical_block, block_count);
		if (retained == block_count)
			break;
		if (disk_block < c->base || disk_block - c->base >= fs->agsize ||
		    be64dec(inode + 64) < block_count)
			return EOPNOTSUPP;
		int error;
		if (!retained) {
			error = drop_owner(c, ranges, disk_block, block_count,
			    be64dec(inode + 152), logical_block);
			if (error)
				return error;
			memset(extent, 0, 16);
			remaining--;
		} else {
			/* Shorten the initialized tail mapping and its exact
			 * reverse-map record together, retaining the prefix. */
			unsigned count = be16dec(c->rmap + 6), index = 0;
			for (; index < count; index++) {
				uint8_t *owner = c->rmap + 56 + 24 * index;
				if (c->base + be32dec(owner) != disk_block ||
				    be32dec(owner + 4) != block_count ||
				    be64dec(owner + 8) != be64dec(inode + 152) ||
				    be64dec(owner + 16) != logical_block)
					continue;
				error = return_range(ranges, disk_block - c->base + retained,
				    block_count - retained);
				if (error)
					return error;
				be32enc(owner + 4, retained);
				extent_store(fs, extent, disk_block, retained);
				break;
			}
			if (index == count)
				return EIO;
		}
		unsigned released = block_count - retained;
		be64enc(c->ag + 144, be64dec(c->ag + 144) + released);
		be64enc(inode + 64, be64dec(inode + 64) - released);
		if (retained)
			break;
	}
	if (!remaining)
		return EOPNOTSUPP;
	be16enc(c->bm + 6, remaining);
	be64enc(inode + 24, be64dec(inode + 24) -
	    (original_count - remaining));
	be64enc(inode + 56, c->newsize);
	if (remaining == original_count)
		return 0;
	return join_edge(fs, c, ranges, inode, 0);
}

/* A new minimum affects ancestors until the first nonzero slot. */
static void update_minimum(struct changes *c, uint8_t *ip)
{
	set_minimum(c, ip, 1, be64dec(c->bm + 72) >> 9);
}

/* Release an exact initialized record without changing EOF. */
static int punch_record(struct volume *fs, struct changes *c,
			struct ranges *ranges, uint8_t *ip)
{
	unsigned nr = c->leaf_count;
	if (nr < 2)
		return EOPNOTSUPP;
	for (unsigned i = 0; i < nr; i++) {
		uint8_t *ex = c->bm + 72 + i * 16;
		if (be64dec(ex) != ((uint64_t)c->logical << 9))
			continue;
		uint64_t value = be64dec(ex + 8), disk;
		if (extent_physical(fs, ex, &disk))
			return EIO;
		unsigned len = value & 0x1fffff;
		if (!len || len * (uint64_t)BS != c->newsize ||
		    disk < c->base || disk - c->base >= fs->agsize ||
		    len > be64dec(ip + 64) ||
		    owner_check(fs, disk, len, be64dec(ip + 152), c->logical))
			return EOPNOTSUPP;
		int e = drop_owner(c, ranges, disk, len, be64dec(ip + 152),
				   c->logical);
		if (e)
			return e;
		be64enc(c->ag + 144, be64dec(c->ag + 144) + len);
		be64enc(ip + 64, be64dec(ip + 64) - len);
		be64enc(ip + 24, be64dec(ip + 24) - 1);
		memmove(ex, ex + 16, (nr - i - 1) * 16);
		memset(c->bm + 72 + 16 * (nr - 1), 0, 16);
		be16enc(c->bm + 6, nr - 1);
		if (!i)
			update_minimum(c, ip);
		return join_edge(fs, c, ranges, ip, 0);
	}
	return EOPNOTSUPP;
}
