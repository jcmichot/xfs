/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * V4 DIR2 hash-index retirement. A DA path is indexed by node level,
 * with the leaf at zero and the fixed logical root at top. Adjacent
 * pages are found through the saved parent path; sibling links alone
 * are not sufficient evidence that a page belongs to this tree.
 * All index, BMAP, allocator and inode changes remain in the namespace
 * transaction, including a root whose buffer type changes on shrink.
 */
static int
v4_da_child(struct v4_tx *tx, struct v4_directory *directory,
    struct v4_da_path *parent, unsigned level, unsigned slot,
    struct v4_da_path *child)
{
	unsigned count = be16dec(parent->page + 12);
	if (!level || slot >= count)
		return EIO;
	unsigned logical = be32dec(parent->page + 20 + 8 * slot);
	uint8_t *page;
	int error = v4_indexed_page(tx, directory, logical,
	    level > 1 ? 0x7800 : 0x7000, &page);
	if (error)
		return error;
	if ((error = v4_da_validate(directory, page, level - 1, logical)) ||
	    v4_da_high(page) != be32dec(parent->page + 16 + 8 * slot))
		return error ? error : EIO;
	parent->slot = slot;
	*child = (struct v4_da_path){page, logical, 0};
	return 0;
}

/* Find the immediate neighbor at this level, possibly under another
 * parent. Ascend to the first ancestor with an adjacent child and
 * descend its opposite edge. Check both sibling links at the target. */
static int
v4_da_peer_path(struct v4_tx *tx, struct v4_directory *directory,
    const struct v4_da_path *path, unsigned level, unsigned top, bool right,
    struct v4_da_path *peer, bool *found)
{
	*found = false;
	memcpy(peer, path, (top + 1) * sizeof(*peer));
	unsigned linked = be32dec(path[level].page + (right ? 0 : 4));
	for (unsigned ancestor = level + 1; ancestor <= top; ancestor++) {
		const struct v4_da_path *parent = &path[ancestor];
		unsigned count = be16dec(parent->page + 12), slot = parent->slot;
		if (slot >= count || be32dec(parent->page + 20 + 8 * slot) !=
		    path[ancestor - 1].logical_block)
			return EIO;
		if (right ? slot + 1 >= count : slot == 0)
			continue;
		unsigned selected = right ? slot + 1 : slot - 1;
		for (unsigned depth = ancestor; depth > level; depth--) {
			int error = v4_da_child(tx, directory, &peer[depth], depth,
			    selected, &peer[depth - 1]);
			if (error)
				return error;
			if (depth - 1 > level)
				selected = right ? 0 : be16dec(peer[depth - 1].page + 12) - 1;
		}
		if (!linked || peer[level].logical_block != linked ||
		    be32dec(peer[level].page + (right ? 4 : 0)) != path[level].logical_block)
			return EIO;
		*found = true;
		return 0;
	}
	return linked ? EIO : 0;
}

/* Leaf stale counters are redundant; check them before compaction.
 * Internal entries are always live child references. */
static int
v4_da_live(const uint8_t *page, unsigned level, unsigned *live)
{
	unsigned count = be16dec(page + 12);
	if (count > V4_DA_CAP || (!level && be16dec(page + 14) > count))
		return EIO;
	*live = count;
	if (level)
		return 0;
	for (unsigned slot = 0; slot < count; slot++)
		if (!be32dec(page + 20 + 8 * slot))
			(*live)--;
	return count - *live == be16dec(page + 14) ? 0 : EIO;
}

static unsigned
v4_da_copy_live(uint8_t *entries, const uint8_t *page, unsigned level)
{
	unsigned copied = 0;
	for (unsigned slot = 0; slot < be16dec(page + 12); slot++) {
		const uint8_t *entry = page + 16 + 8 * slot;
		if (level || be32dec(entry + 4))
			memcpy(entries + 8 * copied++, entry, 8);
	}
	return copied;
}

/* Propagate a changed high key without searching by hash (equal
 * hashes may exist in several siblings). The path identifies the
 * exact child slot; only a last-child change affects its parent. */
static int
v4_da_sync_high(struct v4_da_path *path, unsigned level, unsigned top)
{
	for (; level < top; level++) {
		uint8_t *child = path[level].page;
		uint8_t *parent = path[level + 1].page;
		unsigned slot = path[level + 1].slot, count = be16dec(parent + 12);
		if (!be16dec(child + 12) || slot >= count ||
		    be32dec(parent + 20 + 8 * slot) != path[level].logical_block)
			return EIO;
		be32enc(parent + 16 + 8 * slot, v4_da_high(child));
		if (slot + 1 != count)
			break;
	}
	return 0;
}

static int
v4_da_retype(struct v4_tx *tx, uint8_t *page, unsigned type)
{
	for (unsigned slot = 0; slot < tx->count; slot++) {
		if (tx->item[slot].data == page) {
			if (tx->item[slot].bytes != BS)
				return EIO;
			tx->item[slot].type = type;
			return 0;
		}
	}
	return EIO;
}

/* Absorb the selected page into a verified sibling and then remove its
 * exact parent reference. Prefer not to fill the receiving page above
 * 75%, to leave insertion room. A completely empty page can always be
 * removed, even next to a full sibling. If the optional read-only probe
 * reaches the transaction budget, leave the original stale records. */
static int
v4_da_join_level(struct v4_tx *tx, struct v4_directory *directory,
    uint8_t *inode, struct v4_da_path *path, unsigned level, unsigned top,
    bool *joined)
{
	*joined = false;
	uint8_t *current = path[level].page;
	unsigned live;
	int error = v4_da_live(current, level, &live);
	if (error || live > V4_DA_CAP / 2)
		return error;
	/* Leave room for the BMAP and allocator retirement, not merely DA. */
	if (live && tx->count > V4_MAX_ITEMS - 14)
		return 0;
	unsigned before = tx->count;
	struct v4_da_path left[V4_DA_DEPTH + 1], right[V4_DA_DEPTH + 1];
	bool have_left, have_right;
	if ((error = v4_da_peer_path(tx, directory, path, level, top, false,
	    left, &have_left)) || (error = v4_da_peer_path(tx, directory, path,
	    level, top, true, right, &have_right))) {
		v4_sp_drop_read(tx, before);
		return error == EOPNOTSUPP && live ? 0 : error;
	}
	unsigned left_live = 0, right_live = 0;
	if ((have_left && (error = v4_da_live(left[level].page, level, &left_live))) ||
	    (have_right && (error = v4_da_live(right[level].page, level, &right_live))))
		return error;
	unsigned limit = live ? V4_DA_CAP * 3 / 4 : V4_DA_CAP;
	bool use_left = have_left && left_live + live <= limit;
	bool use_right = have_right && right_live + live <= limit;
	if (!use_left && !use_right) {
		v4_sp_drop_read(tx, before);
		return 0;
	}
	if (use_left && use_right && right_live < left_live)
		use_left = false;
	struct v4_da_path *keep = use_left ? left : right;
	uint8_t *kept = keep[level].page;
	unsigned expected = live + (use_left ? left_live : right_live);
	uint8_t *entries = g_malloc(V4_DA_CAP * 8, M_WAITOK);
	unsigned copied = v4_da_copy_live(entries, use_left ? kept : current, level);
	copied += v4_da_copy_live(entries + copied * 8,
	    use_left ? current : kept, level);
	if (copied != expected || copied > V4_DA_CAP ||
	    (copied && !level && be32dec(entries + 4) == 0)) {
		g_free(entries);
		return EIO;
	}
	/* Old volumes may contain an all-stale sibling. Keep its nonempty
	 * stale representation when neither page has a live entry. */
	if (copied)
		v4_da_store(kept, entries, copied, level);
	g_free(entries);
	if (use_left) {
		be32enc(kept, be32dec(current));
		if (have_right)
			be32enc(right[level].page + 4, keep[level].logical_block);
	} else {
		be32enc(kept + 4, be32dec(current + 4));
		if (have_left)
			be32enc(left[level].page, keep[level].logical_block);
	}
	if ((error = v4_da_sync_high(keep, level, top)))
		return error;
	uint8_t *parent = path[level + 1].page;
	unsigned slot = path[level + 1].slot, count = be16dec(parent + 12);
	if (slot >= count || be32dec(parent + 20 + 8 * slot) != path[level].logical_block)
		return EIO;
	memmove(parent + 16 + 8 * slot, parent + 24 + 8 * slot,
	    8 * (count - slot - 1));
	memset(parent + 16 + 8 * (count - 1), 0, 8);
	be16enc(parent + 12, --count);
	if (count && (error = v4_da_sync_high(path, level + 1, top)))
		return error;
	if ((error = v4_punch_directory_page(tx, directory, inode,
	    path[level].logical_block, level ? 0x7800 : 0x7000, directory->pages)))
		return error;
	*joined = true;
	return 0;
}

/* The root logical address is fixed. When it has only one child, move
 * the child's contents into the root and retire the original mapping.
 * Repeat if the child was also a one-entry internal node. */
static int
v4_da_shrink_root(struct v4_tx *tx, struct v4_directory *directory,
    uint8_t *inode, uint8_t *root, unsigned *top)
{
	int error;
	while (*top && be16dec(root + 12) == 1) {
		struct v4_da_path parent = {root, DA_ROOT, 0}, child;
		if ((error = v4_da_child(tx, directory, &parent, *top, 0, &child)))
			return error;
		if (be64dec(child.page))
			return EIO;
		unsigned child_type = *top > 1 ? 0x7800 : 0x7000;
		memcpy(root, child.page, BS);
		if ((error = v4_da_retype(tx, root, child_type)) ||
		    (error = v4_punch_directory_page(tx, directory, inode,
		    child.logical_block, child_type, directory->pages)))
			return error;
		(*top)--;
	}
	return be16dec(root + 12) ? 0 : EIO;
}

/* A single LeafN root can become Leaf1 once all remaining live hash
 * entries and the complete bests table fit. XD2F group zero then has
 * no remaining owner. Do not move any directory data addresses. */
static int
v4_da_leaf1_root(struct v4_tx *tx, struct v4_directory *directory,
    uint8_t *inode, uint8_t *root)
{
	unsigned live;
	int error = v4_da_live(root, 0, &live);
	if (error || !live)
		return error ? error : EIO;
	if (directory->pages > V4_FREE_CAP ||
	    16 + 8 * live + 2 * directory->pages + 4 > BS ||
	    tx->count > V4_MAX_ITEMS - 10)
		return 0;
	unsigned before = tx->count;
	uint8_t *summary;
	if ((error = v4_indexed_page(tx, directory, V4_FREE_DB, 0x6000, &summary))) {
		v4_sp_drop_read(tx, before);
		return error == EOPNOTSUPP ? 0 : error;
	}
	if ((error = v4_summary_check(directory, summary, 0)) ||
	    be32dec(summary + 8) != directory->pages)
		return error ? error : EIO;
	uint8_t *entries = g_malloc(live * 8, M_WAITOK);
	unsigned copied = v4_da_copy_live(entries, root, 0);
	if (copied != live) {
		g_free(entries);
		return EIO;
	}
	v4_da_store(root, entries, live, 0);
	g_free(entries);
	be16enc(root + 8, V4_LEAF1);
	memcpy(root + BS - 4 - 2 * directory->pages, summary + 16,
	    2 * directory->pages);
	be32enc(root + BS - 4, directory->pages);
	if ((error = v4_da_retype(tx, root, 0x6800)))
		return error;
	return v4_punch_directory_page(tx, directory, inode, V4_FREE_DB,
	    0x6000, directory->pages);
}

static int
v4_da_after_erase(struct v4_tx *tx, struct v4_directory *directory,
    uint8_t *inode, struct v4_da_path *path, unsigned top)
{
	uint8_t *root = path[top].page;
	int error;
	for (unsigned level = 0; level < top; level++) {
		bool joined;
		if ((error = v4_da_join_level(tx, directory, inode, path, level,
		    top, &joined)))
			return error;
		if (!joined)
			break;
	}
	if ((error = v4_da_shrink_root(tx, directory, inode, root, &top)))
		return error;
	return top ? 0 : v4_da_leaf1_root(tx, directory, inode, root);
}
