/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Arbitrary-position V4 BMAP deletion, used when a directory page is
 * unmapped from a tree that cannot be rebuilt within the journal budget.
 * A neighboring page is discovered through the actual parent path, not
 * merely trusted because a sibling pointer names it.
 */

static unsigned
v4_bmap_parent_header(const struct v4_branch *branch, unsigned level)
{
	return level + 1 == branch->depth ? 4 : V4_BMAP_HDR;
}

static uint64_t
v4_bmap_parent_key(const struct v4_branch *branch, unsigned level, unsigned slot)
{
	const struct v4_bmap_parent *parent = &branch->parents[level];
	return be64dec(parent->page + v4_bmap_parent_header(branch, level) + 8 * slot);
}

static uint64_t
v4_bmap_parent_pointer(const struct v4_branch *branch, unsigned level, unsigned slot)
{
	const struct v4_bmap_parent *parent = &branch->parents[level];
	return be64dec(parent->page + v4_bmap_parent_header(branch, level) +
	    8 * (parent->capacity + slot));
}

/* Find the adjacent page at 'level'. Copy the common upper path, select
 * the adjacent child at the nearest branching ancestor, then descend
 * its left or right edge. Every lower separator and both sibling links
 * must agree. Returned path includes the peer's actual parent slots. */
static int
v4_bmap_peer(struct v4_tx *tx, const struct v4_branch *branch, unsigned level,
    uint64_t current_pointer, const uint8_t *current_page, bool right,
    struct v4_branch *peer, uint64_t *peer_pointer, uint8_t **peer_page)
{
	*peer_page = NULL;
	*peer_pointer = UINT64_MAX;
	*peer = *branch;
	uint64_t linked = be64dec(current_page + (right ? 16 : 8));
	for (unsigned ancestor = level; ancestor < branch->depth; ancestor++) {
		const struct v4_bmap_parent *parent = &branch->parents[ancestor];
		unsigned slot = parent->child_slot;
		unsigned count = be16dec(parent->page +
		    (v4_bmap_parent_header(branch, ancestor) == 4 ? 2 : 6));
		if (!count || count > parent->capacity || slot >= count)
			return EIO;
		if (right ? slot + 1 == count : !slot)
			continue;
		slot = right ? slot + 1 : slot - 1;
		peer->parents[ancestor].child_slot = slot;
		peer->parents[ancestor].count = count;
		uint64_t key = v4_bmap_parent_key(branch, ancestor, slot);
		uint64_t upper = slot + 1 < count ?
		    v4_bmap_parent_key(branch, ancestor, slot + 1) : parent->upper_bound;
		uint64_t pointer = v4_bmap_parent_pointer(branch, ancestor, slot);
		for (unsigned peer_level = ancestor;; peer_level--) {
			uint8_t *page;
			int error = v4_trim_page(tx, pointer, peer_level, key, upper, &page);
			if (error || pointer == current_pointer)
				return error ? error : EIO;
			if (peer_level == level) {
				if (pointer != linked ||
				    be64dec(page + (right ? 8 : 16)) != current_pointer)
					return EIO;
				*peer_pointer = pointer;
				*peer_page = page;
				return 0;
			}
			unsigned records = be16dec(page + 6);
			unsigned child_slot = right ? 0 : records - 1;
			peer->parents[peer_level - 1] = (struct v4_bmap_parent){
			    page, V4_BMAP_CAP, records, child_slot, pointer, upper};
			key = be64dec(page + V4_BMAP_HDR + 8 * child_slot);
			if (child_slot + 1 < records)
				upper = be64dec(page + V4_BMAP_HDR + 8 * (child_slot + 1));
			pointer = be64dec(page + V4_BMAP_HDR +
			    8 * (V4_BMAP_CAP + child_slot));
		}
	}
	return linked == UINT64_MAX ? 0 : EIO;
}

static uint64_t
v4_bmap_record_key(const uint8_t *record, unsigned level)
{
	uint64_t key = be64dec(record);
	return level ? key : (key & INT64_MAX) >> 9;
}

/* Remove a child reference and propagate a changed first key. If its
 * external parent becomes empty, the next iteration retires that page.
 * Inode roots are contracted only after the external tree is stable. */
static int
v4_bmap_remove_child(struct v4_branch *branch, unsigned level,
    uint64_t pointer)
{
	struct v4_bmap_parent *parent = &branch->parents[level];
	unsigned header = v4_bmap_parent_header(branch, level);
	uint8_t *keys = parent->page + header;
	uint8_t *pointers = keys + 8 * parent->capacity;
	unsigned count = be16dec(parent->page + (header == 4 ? 2 : 6));
	unsigned slot = parent->child_slot;
	if (!count || count > parent->capacity || slot >= count ||
	    be64dec(pointers + 8 * slot) != pointer)
		return EIO;
	memmove(keys + 8 * slot, keys + 8 * (slot + 1), 8 * (count - slot - 1));
	memmove(pointers + 8 * slot, pointers + 8 * (slot + 1),
	    8 * (count - slot - 1));
	memset(keys + 8 * (count - 1), 0, 8);
	memset(pointers + 8 * (count - 1), 0, 8);
	be16enc(parent->page + (header == 4 ? 2 : 6), --count);
	parent->count = count;
	if (!slot && count && level + 1 < branch->depth)
		v4_trim_set_low_key(branch, level + 1, be64dec(keys));
	return 0;
}

/* Balance bottom-up. Prefer the actual left peer; at the left edge
 * merge into the right peer. Always remove the selected page, so the
 * next iteration has the original parent path even across parents. */
static int
v4_bmap_balance_delete(struct v4_tx *tx, struct v4_branch *branch,
    struct v4_trim_retired *retired)
{
	uint8_t *records = g_malloc(2 * V4_BMAP_CAP * 16, M_WAITOK);
	uint8_t *page = branch->leaf;
	uint64_t pointer = branch->leaf_pointer;
	int error = 0;
	for (unsigned level = 0; level < branch->depth; level++) {
		unsigned count = be16dec(page + 6);
		if (count > V4_BMAP_CAP) {
			error = EIO;
			break;
		}
		if (count >= V4_BMAP_CAP / 2)
			break;
		struct v4_branch peer;
		uint64_t peer_pointer;
		uint8_t *peer_page;
		bool right = false;
		error = v4_bmap_peer(tx, branch, level, pointer, page, right,
		    &peer, &peer_pointer, &peer_page);
		if (!error && !peer_page) {
			right = true;
			error = v4_bmap_peer(tx, branch, level, pointer, page, right,
			    &peer, &peer_pointer, &peer_page);
		}
		if (error)
			break;
		if (!peer_page) {
			/* Sole external child: root contraction handles it. */
			if (!count)
				error = EIO;
			break;
		}
		unsigned peer_count = be16dec(peer_page + 6);
		uint8_t *left = right ? page : peer_page;
		uint8_t *right_page = right ? peer_page : page;
		unsigned left_count = right ? count : peer_count;
		unsigned right_count = right ? peer_count : count;
		v4_trim_unpack(records, left, level);
		v4_trim_unpack(records + 16 * left_count, right_page, level);
		unsigned combined = left_count + right_count;
		if (!combined || combined > 2 * V4_BMAP_CAP ||
		    (left_count && right_count &&
		    v4_bmap_record_key(records + 16 * (left_count - 1), level) >=
		    v4_bmap_record_key(records + 16 * left_count, level))) {
			error = EIO;
			break;
		}
		if (combined > V4_BMAP_CAP) {
			unsigned retained_left = combined / 2;
			v4_trim_store(left, level, records, retained_left);
			v4_trim_store(right_page, level, records + 16 * retained_left,
			    combined - retained_left);
			uint64_t key = v4_bmap_record_key(records + 16 * retained_left, level);
			v4_trim_set_low_key(right ? &peer : branch, level, key);
			break;
		}
		/* If a right neighbor exists beyond the retiring page, verify
		 * its actual path and relink it before forgetting this page. */
		if (!right) {
			struct v4_branch following;
			uint64_t following_pointer;
			uint8_t *following_page;
			error = v4_bmap_peer(tx, branch, level, pointer, page, true,
			    &following, &following_pointer, &following_page);
			if (error)
				break;
			if (following_page)
				be64enc(following_page + 8, peer_pointer);
			be64enc(peer_page + 16, following_pointer);
		} else {
			/* No left peer was found; the retained right page becomes
			 * the first page at this level. Update its separator
			 * before removing the old child's slot. */
			be64enc(peer_page + 8, UINT64_MAX);
			v4_trim_set_low_key(&peer, level, v4_bmap_record_key(records, level));
		}
		v4_trim_store(peer_page, level, records, combined);
		if ((error = v4_trim_retire(retired, pointer)) ||
		    (error = v4_bmap_remove_child(branch, level, pointer)))
			break;
		page = branch->parents[level].page;
		pointer = branch->parents[level].pointer;
	}
	g_free(records);
	return error;
}

/* Edit a single external leaf after a one-block cut, allowing a split
 * for an interior extent and merge/redistribution for removed records.
 * The inode's data and metadata block accounting changes exactly once. */
static int
v4_directory_branch_cut(struct v4_tx *tx, struct node *inode,
    uint8_t *inode_bytes, struct v4_branch *branch, struct v4_extent *extents,
    unsigned count, uint64_t size)
{
	if (count && extents[0].off != branch->first_key) {
		if (extents[0].off < branch->first_key ||
		    extents[0].off >= branch->upper_bound)
			return EIO;
		v4_trim_set_low_key(branch, 0, extents[0].off);
		branch->first_key = extents[0].off;
	}
	if (count > V4_BMAP_CAP)
		return v4_branch_write(tx, inode, inode_bytes, branch, extents, count,
		    branch->old_data_blocks - 1, size);
	unsigned total_records = be32dec(inode_bytes + 76) -
	    branch->old_record_count + count;
	if (!total_records || !branch->old_data_blocks)
		return EIO;
	be16enc(branch->leaf + 6, count);
	memset(branch->leaf + V4_BMAP_HDR, 0, BS - V4_BMAP_HDR);
	int error;
	for (unsigned slot = 0; slot < count; slot++)
		if ((error = v4_pack(tx->fs, branch->leaf + V4_BMAP_HDR + 16 * slot,
		    extents + slot)))
			return error;
	struct v4_trim_retired retired = {0};
	if ((error = v4_bmap_balance_delete(tx, branch, &retired)) ||
	    (error = v4_trim_root(tx, inode, inode_bytes, total_records, &retired)))
		return error;
	uint64_t old_blocks = be64dec(inode_bytes + 64);
	if (old_blocks < 1 + retired.count)
		return EIO;
	if ((error = v4_trim_release_pages(tx, &retired)))
		return error;
	be32enc(inode_bytes + 76, total_records);
	be64enc(inode_bytes + 64, old_blocks - 1 - retired.count);
	be64enc(inode_bytes + 56, size);
	return v4_stamp(inode_bytes, false);
}
