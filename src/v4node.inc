/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * V4 DIR2 hash tree mutations. The fixed root stays at DA_ROOT; external
 * nodes and LeafN pages can reside anywhere in the directory index space.
 * Internal keys are the highest hash in the child (including stale leaf
 * records). Sibling pointers are logical directory block numbers.
 */
#define V4_NODE 0xfebe
#define V4_LEAFN 0xd2ff
#define V4_FREE 0x58443246
#define V4_FREE_DB (DA_ROOT * 2U)
#define V4_DA_CAP ((BS - 16) / 8)
#define V4_FREE_CAP ((BS - 16) / 2)
#define V4_DA_DEPTH 8
#define V4_FREE_HOLE UINT16_MAX

struct v4_da_path {
	uint8_t *page;
	unsigned logical_block, slot;
};

/* Validate a summary's covered interval and counters. Missing data pages
 * are represented by 0xffff, not a byte count. A sparse summary itself
 * covers only holes. Read-only summary probes are dropped from the log. */
static int
v4_summary_check(struct v4_directory *directory, const uint8_t *summary,
    unsigned summary_index)
{
	unsigned first_data_block = summary_index * V4_FREE_CAP;
	unsigned valid = be32dec(summary + 8), used = be32dec(summary + 12);
	if (be32dec(summary) != V4_FREE || be32dec(summary + 4) != first_data_block ||
	    first_data_block >= directory->pages || valid > V4_FREE_CAP ||
	    valid > directory->pages - first_data_block || used > valid)
		return EIO;
	unsigned mapped = 0;
	for (unsigned slot = 0; slot < valid; slot++) {
		unsigned best = be16dec(summary + 16 + 2 * slot);
		if (best == V4_FREE_HOLE)
			continue;
		if (best > BS - 16 || best % 8)
			return EIO;
		mapped++;
	}
	return mapped == used ? 0 : EIO;
}

static int
v4_node_data(struct v4_tx *tx, struct v4_directory *directory,
    struct componentname *cn, uint64_t ino, unsigned *address)
{
	struct volume *fs = tx->fs;
	unsigned need = v4_entry_size(fs, cn->cn_namelen);
	unsigned chosen = directory->pages, first_hole = directory->pages;
	uint8_t *summary = NULL;
	unsigned summary_count = howmany(directory->pages, V4_FREE_CAP);
	int error;
	/* Prefer an existing data page with sufficient bytes, then reuse a
	 * hole, then append. Only the chosen summary enters the transaction. */
	for (unsigned index = 0; index < summary_count; index++) {
		unsigned first = index * V4_FREE_CAP;
		unsigned end = MIN(directory->pages - first, V4_FREE_CAP);
		if (!v4_dir_mapped(directory, V4_FREE_DB + index)) {
			if (first_hole == directory->pages)
				first_hole = first;
			continue;
		}
		unsigned saved_count = tx->count;
		if ((error = v4_dir_page(tx, directory, V4_FREE_DB + index, 0x6000,
		    false, &summary)) || (error = v4_summary_check(directory, summary, index)))
			return error;
		unsigned valid = be32dec(summary + 8);
		for (unsigned slot = 0; slot < end; slot++) {
			unsigned best = slot < valid ? be16dec(summary + 16 + 2 * slot) : V4_FREE_HOLE;
			if (best == V4_FREE_HOLE) {
				if (first_hole == directory->pages)
					first_hole = first + slot;
			} else if (best >= need) {
				chosen = first + slot;
				break;
			}
		}
		if (chosen < directory->pages)
			break;
		v4_sp_drop_read(tx, saved_count);
		summary = NULL;
	}
	bool allocate = chosen == directory->pages;
	if (allocate)
		chosen = first_hole;
	if (chosen >= DA_ROOT)
		return ENOSPC;
	unsigned summary_index = chosen / V4_FREE_CAP;
	unsigned summary_slot = chosen % V4_FREE_CAP;
	if (allocate == v4_dir_mapped(directory, chosen))
		return EIO;
	if (!summary) {
		bool new_summary = !v4_dir_mapped(directory, V4_FREE_DB + summary_index);
		if ((error = v4_dir_page(tx, directory, V4_FREE_DB + summary_index,
		    0x6000, new_summary, &summary)))
			return error;
		if (new_summary) {
			be32enc(summary, V4_FREE);
			be32enc(summary + 4, summary_index * V4_FREE_CAP);
			directory->summaries++;
		} else if ((error = v4_summary_check(directory, summary, summary_index)))
			return error;
	}
	unsigned valid = be32dec(summary + 8), used = be32dec(summary + 12);
	uint8_t *best = summary + 16 + 2 * summary_slot;
	if (allocate) {
		if (summary_slot < valid && be16dec(best) != V4_FREE_HOLE)
			return EIO;
		for (unsigned slot = valid; slot < summary_slot; slot++)
			be16enc(summary + 16 + 2 * slot, V4_FREE_HOLE);
		be32enc(summary + 8, MAX(valid, summary_slot + 1));
		be32enc(summary + 12, used + 1);
	}
	uint8_t *page;
	if ((error = v4_dir_page(tx, directory, chosen, 0x5800, allocate, &page)))
		return error;
	if (allocate) {
		be32enc(page, V4_DATA);
		v4_unused(page, 16, BS - 16);
		directory->pages = MAX(directory->pages, chosen + 1);
		directory->data_blocks++;
	}
	if (be32dec(page) != V4_DATA)
		return EIO;
	unsigned tail, live, offset;
	if ((error = v4_scan_dir(fs, page, BS, &tail, &live, NULL)))
		return error;
	if (!allocate && be16dec(page + 6) != be16dec(best))
		return EIO;
	if ((error = v4_place(fs, page, BS, cn, ino, directory->entry_type, &offset)))
		return error;
	be16enc(best, be16dec(page + 6));
	*address = (uint64_t)chosen * (BS / 8) + offset / 8;
	return 0;
}

/* Select an unmapped logical index page. Linux can leave holes in the
 * index region after joining nodes; do not assume child order is physical. */
static int
v4_da_new(struct v4_tx *tx, struct v4_directory *directory, unsigned level,
    unsigned *logical_block, uint8_t **page)
{
	unsigned candidate = DA_ROOT + 1;
	for (;;) {
		uint64_t disk;
		unsigned run;
		int error = v4_dir_mapping(directory, candidate, &disk, &run);
		if (error)
			return error;
		if (!disk)
			break;
		if (!run || run >= V4_FREE_DB - candidate)
			return ENOSPC;
		candidate += run;
	}
	int error = v4_dir_page(tx, directory, candidate, level ? 0x7800 : 0x7000,
	    true, page);
	if (error)
		return error;
	*logical_block = candidate;
	be16enc(*page + 8, level ? V4_NODE : V4_LEAFN);
	be16enc(*page + 14, level);
	directory->indices++;
	return 0;
}

static int
v4_da_validate(struct v4_directory *directory, const uint8_t *page,
    unsigned level, unsigned logical_block)
{
	unsigned count = be16dec(page + 12);
	if (!count || count > V4_DA_CAP ||
	    be16dec(page + 8) != (level ? V4_NODE : V4_LEAFN) ||
	    (level ? be16dec(page + 14) != level : be16dec(page + 14) > count) ||
	    (logical_block == DA_ROOT && be64dec(page)))
		return EIO;
	for (unsigned slot = 0; slot < count; slot++) {
		const uint8_t *entry = page + 16 + 8 * slot;
		if (slot && be32dec(entry) < be32dec(entry - 8))
			return EIO;
		unsigned pointer = be32dec(entry + 4);
		if (level) {
			if (pointer <= DA_ROOT || pointer >= V4_FREE_DB ||
			    pointer == logical_block ||
			    (!directory->incremental && !v4_dir_mapped(directory, pointer)))
				return EIO;
		} else if (pointer && pointer / (BS / 8) >= directory->pages)
			return EIO;
	}
	return 0;
}

static void
v4_da_store(uint8_t *page, const uint8_t *entries, unsigned count, unsigned level)
{
	be16enc(page + 12, count);
	be16enc(page + 14, level);
	memset(page + 16, 0, BS - 16);
	memcpy(page + 16, entries, count * 8);
}

static uint32_t
v4_da_high(const uint8_t *page)
{
	return be32dec(page + 16 + 8 * (be16dec(page + 12) - 1));
}

/* A split below the root keeps the selected logical block as the left
 * part and links in a new right page. Verify the old neighbor before
 * changing its back link. All pages remain staged until COMMIT. */
static int
v4_da_split(struct v4_tx *tx, struct v4_directory *directory,
    struct v4_da_path *selected, unsigned level, const uint8_t *entries,
    unsigned count, unsigned *right_block, uint32_t *right_high)
{
	uint8_t *left = selected->page, *right;
	unsigned next = be32dec(left);
	int error = v4_da_new(tx, directory, level, right_block, &right);
	if (error)
		return error;
	if (next) {
		uint8_t *neighbor;
		if (next <= DA_ROOT || next >= V4_FREE_DB || next == selected->logical_block ||
		    next == *right_block)
			return EIO;
		if ((error = v4_dir_page(tx, directory, next, level ? 0x7800 : 0x7000,
		    false, &neighbor)) || (error = v4_da_validate(directory, neighbor, level, next)))
			return error;
		if (be32dec(neighbor + 4) != selected->logical_block ||
		    be32dec(neighbor + 16) < be32dec(entries + 8 * (count - 1)))
			return EIO;
		be32enc(neighbor + 4, *right_block);
	}
	unsigned half = count / 2;
	be32enc(right + 4, selected->logical_block);
	be32enc(right, next);
	be32enc(left, *right_block);
	v4_da_store(left, entries, half, level);
	v4_da_store(right, entries + 8 * half, count - half, level);
	*right_high = v4_da_high(right);
	return 0;
}

/* Root growth needs two external pages: the root's logical address is
 * fixed, unlike its children. The new child level is the old root level. */
static int
v4_da_promote_root(struct v4_tx *tx, struct v4_directory *directory,
    uint8_t *root, unsigned level, const uint8_t *entries, unsigned count)
{
	if (level == V4_DA_DEPTH)
		return EOPNOTSUPP;
	unsigned left_block, right_block;
	uint8_t *left, *right;
	int error;
	if ((error = v4_da_new(tx, directory, level, &left_block, &left)) ||
	    (error = v4_da_new(tx, directory, level, &right_block, &right)))
		return error;
	unsigned half = count / 2;
	be32enc(left, right_block);
	be32enc(right + 4, left_block);
	v4_da_store(left, entries, half, level);
	v4_da_store(right, entries + 8 * half, count - half, level);
	uint8_t keys[16];
	be32enc(keys, v4_da_high(left));
	be32enc(keys + 4, left_block);
	be32enc(keys + 8, v4_da_high(right));
	be32enc(keys + 12, right_block);
	v4_da_store(root, keys, 2, level + 1);
	be16enc(root + 8, V4_NODE);
	for (unsigned slot = 0; slot < tx->count; slot++)
		if (tx->item[slot].data == root)
			tx->item[slot].type = 0x7800;
	return 0;
}

static int
v4_node_insert(struct v4_tx *tx, struct v4_directory *directory, uint8_t *root,
    struct componentname *cn, uint64_t ino)
{
	unsigned magic = be16dec(root + 8);
	unsigned top = magic == V4_LEAFN ? 0 : be16dec(root + 14);
	if ((magic != V4_LEAFN && (magic != V4_NODE || !top)) ||
	    top > V4_DA_DEPTH)
		return EOPNOTSUPP;
	if (!top && v4_da_validate(directory, root, 0, DA_ROOT))
		return EIO;
	struct v4_da_path path[V4_DA_DEPTH + 1];
	path[top] = (struct v4_da_path){root, DA_ROOT, 0};
	uint32_t hash = name_hash(cn), previous_high = 0;
	int error;
	for (unsigned level = top; level > 0; level--) {
		struct v4_da_path *parent = &path[level];
		uint8_t *page = parent->page;
		if ((error = v4_da_validate(directory, page, level, parent->logical_block)))
			return error;
		unsigned count = be16dec(page + 12), slot = 0;
		while (slot + 1 < count && be32dec(page + 16 + 8 * slot) < hash)
			slot++;
		if (slot)
			previous_high = be32dec(page + 16 + 8 * (slot - 1));
		parent->slot = slot;
		unsigned child_block = be32dec(page + 20 + 8 * slot);
		uint8_t *child;
		if ((error = v4_dir_page(tx, directory, child_block,
		    level > 1 ? 0x7800 : 0x7000, false, &child)) ||
		    (error = v4_da_validate(directory, child, level - 1, child_block)))
			return error;
		if (v4_da_high(child) != be32dec(page + 16 + 8 * slot) ||
		    be32dec(child + 16) < previous_high ||
		    (slot && be32dec(child + 4) != be32dec(page + 20 + 8 * (slot - 1))) ||
		    (slot + 1 < count && be32dec(child) != be32dec(page + 20 + 8 * (slot + 1))))
			return EIO;
		path[level - 1] = (struct v4_da_path){child, child_block, 0};
	}
	uint8_t *leaf = path[0].page;
	unsigned count = be16dec(leaf + 12), used = 0, address;
	uint8_t *entries = g_malloc((V4_DA_CAP + 1) * 8, M_WAITOK);
	for (unsigned slot = 0; slot < count; slot++) {
		uint8_t *entry = leaf + 16 + 8 * slot;
		if (be32dec(entry + 4))
			memcpy(entries + 8 * used++, entry, 8);
	}
	if (count - used != be16dec(leaf + 14)) {
		error = EIO;
		goto done;
	}
	if ((error = v4_node_data(tx, directory, cn, ino, &address)))
		goto done;
	be32enc(entries + 8 * used, hash);
	be32enc(entries + 8 * used + 4, address);
	qsort(entries, ++used, 8, v4_hashcmp);
	unsigned right_block = 0;
	uint32_t right_high = 0;
	if (used > V4_DA_CAP) {
		if (!top) {
			error = v4_da_promote_root(tx, directory, root, 0, entries, used);
			goto done;
		}
		error = v4_da_split(tx, directory, &path[0], 0, entries, used,
		    &right_block, &right_high);
		if (error)
			goto done;
	} else
		v4_da_store(leaf, entries, used, 0);
	/* Propagate both changed high keys and newly inserted children up
	 * the entire saved path, splitting each full parent as necessary. */
	for (unsigned level = 1; level <= top; level++) {
		struct v4_da_path *parent = &path[level];
		uint8_t *page = parent->page;
		unsigned slot = parent->slot;
		count = be16dec(page + 12);
		memcpy(entries, page + 16, count * 8);
		be32enc(entries + slot * 8, v4_da_high(path[level - 1].page));
		if (right_block) {
			memmove(entries + 8 * (slot + 2), entries + 8 * (slot + 1),
			    8 * (count - slot - 1));
			be32enc(entries + 8 * (slot + 1), right_high);
			be32enc(entries + 8 * (slot + 1) + 4, right_block);
			count++;
		}
		right_block = 0;
		if (count <= V4_DA_CAP)
			v4_da_store(page, entries, count, level);
		else if (level == top) {
			error = v4_da_promote_root(tx, directory, page, level, entries, count);
			goto done;
		} else if ((error = v4_da_split(tx, directory, parent, level, entries,
		    count, &right_block, &right_high)))
			goto done;
	}
done:
	g_free(entries);
	return error;
}

/* Leaf1 was compacted by the caller. Move the free-space array before
 * reusing its page as a node and splitting the hash table across leaves. */
static int
v4_promote_node(struct v4_tx *tx, struct v4_directory *d, uint8_t *root,
    unsigned used, struct componentname *cn, uint64_t ino)
{
	if (!used || used > V4_DA_CAP || d->indices != 1 || d->pages > V4_FREE_CAP)
		return EIO;
	uint8_t *summary, *leaf;
	int error;
	if ((error = v4_dir_page(tx, d, V4_FREE_DB, 0x6000, true, &summary)) ||
	    (error = v4_dir_page(tx, d, DA_ROOT + 1, 0x7000, true, &leaf)))
		return error;
	be32enc(summary, V4_FREE);
	be32enc(summary + 8, d->pages);
	memcpy(summary + 16, root + BS - 4 - 2 * d->pages, 2 * d->pages);
	unsigned mapped = 0;
	for (unsigned slot = 0; slot < d->pages; slot++)
		if (be16dec(summary + 16 + 2 * slot) != V4_FREE_HOLE)
			mapped++;
	if (!mapped || mapped != d->data_blocks)
		return EIO;
	be32enc(summary + 12, mapped);
	be16enc(leaf + 8, V4_LEAFN);
	be16enc(leaf + 12, used);
	memcpy(leaf + 16, root + 16, 8 * used);
	memset(root, 0, BS);
	be16enc(root + 8, V4_NODE);
	be16enc(root + 12, 1);
	be16enc(root + 14, 1);
	be32enc(root + 16, v4_da_high(leaf));
	be32enc(root + 20, DA_ROOT + 1);
	d->indices = 2;
	d->summaries = 1;
	for (unsigned j = 0; j < tx->count; j++)
		if (tx->item[j].data == root)
			tx->item[j].type = 0x7800;
	return v4_node_insert(tx, d, root, cn, ino);
}
