/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * V4 data forks. Keep physical offsets linear while editing. Root pointers
 * and sibling links use XFS encoded AG-relative addresses, even if the
 * last AG is short. Root keys and pointers occupy separate arrays.
 */
#define V4_BMAP_HDR 24
#define V4_BMAP_CAP ((BS - V4_BMAP_HDR) / 16)
#define V4_ROOT_CAP ((512 - V4_CORE - 4) / 16)
#define V4_MAX_RECS (V4_BMAP_CAP * V4_MAX_LEAVES)

struct v4_tree {
	struct v4_branch *branch;
	unsigned count;
	uint64_t disk[V4_MAX_LEAVES];
	uint64_t ptr[V4_MAX_LEAVES];
};

static uint64_t
v4_fsb(struct volume *fs, uint64_t disk)
{
	return encoded_fsb(fs, disk);
}

static int
v4_unpack(struct volume *fs, const uint8_t *r, struct v4_extent *v)
{
	uint64_t a = be64dec(r), b = be64dec(r + 8);
	uint64_t encoded = ((a & 511) << 43) | (b >> 21);
	v->unwritten = a >> 63;
	v->off = (a & INT64_MAX) >> 9;
	v->len = b & 0x1fffff;
	if (physical(fs, encoded, &v->disk) || !v4_range(fs, v->disk, v->len))
		return EIO;
	return 0;
}

static int
v4_read_tree_staged(struct volume *fs, struct v4_tx *tx, struct node *n, struct v4_tree *tree,
	     struct v4_extent *v)
{
	const uint8_t *root = n->data + V4_CORE;
	if (n->data[5] == EXTENTS) {
		if (n->count > n->forklen / 16)
			return EIO;
		for (unsigned j = 0; j < n->count; j++)
			if (v4_unpack(fs, root + 16 * j, &v[j]))
				return EIO;
		return 0;
	}
	if (n->data[5] != BTREE || n->forklen < 20 || be16dec(root) != 1)
		return EOPNOTSUPP;
	unsigned cap = (n->forklen - 4) / 16, nr = be16dec(root + 2);
	if (!nr || nr > cap || cap > V4_ROOT_CAP)
		return EIO;
	if (nr > V4_MAX_LEAVES)
		return EOPNOTSUPP;
	tree->count = nr;
	for (unsigned i = 0; i < nr; i++) {
		tree->ptr[i] = be64dec(root + 4 + 8 * (cap + i));
		if (physical(fs, tree->ptr[i], &tree->disk[i]) ||
		    !v4_range(fs, tree->disk[i], 1))
			return EIO;
		for (unsigned j = 0; j < i; j++)
			if (tree->disk[i] == tree->disk[j])
				return EIO;
	}
	unsigned used = 0;
	for (unsigned i = 0; i < nr; i++) {
		uint8_t *leaf;
		int e = tx ? v4_read_staged(tx, tree->disk[i], 0x2000, &leaf) :
		    read_block(fs, tree->disk[i], &leaf);
		if (e)
			return e;
		unsigned records = be16dec(leaf + 6);
		uint64_t left = i ? tree->ptr[i - 1] : UINT64_MAX;
		uint64_t right = i + 1 < nr ? tree->ptr[i + 1] : UINT64_MAX;
		if (be32dec(leaf) != 0x424d4150 || be16dec(leaf + 4) || !records ||
		    records > V4_BMAP_CAP || used + records > n->count ||
		    be64dec(leaf + 8) != left || be64dec(leaf + 16) != right) {
			g_free(leaf);
			return EIO;
		}
		for (unsigned j = 0; j < records && !e; j++)
			e = v4_unpack(fs, leaf + V4_BMAP_HDR + 16 * j, &v[used + j]);
		g_free(leaf);
		if (e || be64dec(root + 4 + i * 8) != v[used].off)
			return EIO;
		used += records;
	}
	return used == n->count ? 0 : EIO;
}

static int
v4_by_disk(const void *x, const void *y)
{
	const struct v4_extent *a = x, *b = y;
	return (a->disk > b->disk) - (a->disk < b->disk);
}

/* V4 has no metadata UUID, CRC or owner fields. Reject self-overlap,
 * inconsistent counts and data ranges aliasing this inode or its BMAP. */
static int
v4_decode_staged(struct volume *fs, struct v4_tx *tx, struct node *n, struct v4_tree *tree,
	  struct v4_extent *v)
{
	uint64_t inode, end = 0;
	int e = v4_read_tree_staged(fs, tx, n, tree, v);
	if (e)
		return e;
	if (physical(fs, n->ino >> fs->inoplog, &inode))
		return EIO;
	uint64_t blocks = tree->count;
	for (unsigned i = 0; i < n->count; i++) {
		if (v[i].off < end)
			return EIO;
		end = v[i].off + v[i].len;
		if ((be16dec(n->data + 2) & S_IFMT) == S_IFDIR) {
			/* Directory index and free-summary blocks intentionally
			 * use high logical addresses outside the data size. */
			uint64_t data_pages = howmany(n->size, BS);
			if (v[i].unwritten ||
			    (end > data_pages && (v[i].off < DA_ROOT ||
			    end > 3ULL * DA_ROOT)))
				return EOPNOTSUPP;
		} else if (end > howmany(n->size, BS) && !v[i].unwritten)
			return EOPNOTSUPP;
		if (inode >= v[i].disk && inode - v[i].disk < v[i].len)
			return EIO;
		for (unsigned j = 0; j < tree->count; j++)
			if (tree->disk[j] == inode ||
			    (tree->disk[j] >= v[i].disk &&
			     tree->disk[j] - v[i].disk < v[i].len))
				return EIO;
		blocks += v[i].len;
	}
	if (blocks != be64dec(n->data + 64))
		return EIO;
	if (n->count < 2)
		return 0;
	size_t bytes = n->count * sizeof(*v);
	struct v4_extent *sorted = malloc(bytes, M_XRO, M_WAITOK);
	memcpy(sorted, v, bytes);
	qsort(sorted, n->count, sizeof(*v), v4_by_disk);
	for (unsigned i = 1; i < n->count; i++)
		if (sorted[i].disk < sorted[i - 1].disk + sorted[i - 1].len) {
			e = EIO;
			break;
		}
	free(sorted, M_XRO);
	return e;
}

static int
v4_decode(struct volume *fs, struct node *n, struct v4_tree *tree,
    struct v4_extent *extents)
{
	return v4_decode_staged(fs, NULL, n, tree, extents);
}

/* Convert only the range being written. The caller zeroes both partial
 * edge blocks instead of reading preallocation contents from the disk. */
static void
v4_initialize(struct v4_extent *v, unsigned *nr, unsigned i, uint64_t first,
	      unsigned len)
{
	struct v4_extent old = v[i];
	unsigned before = first - old.off;
	unsigned after = old.len - before - len;
	unsigned extra = (before != 0) + (after != 0);
	memmove(v + i + extra + 1, v + i + 1, (*nr - i - 1) * sizeof(*v));
	*nr += extra;
	if (before)
		v[i++].len = before;
	v[i++] = (struct v4_extent){first, old.disk + before, len, false};
	if (after)
		v[i] = (struct v4_extent){first + len, old.disk + before + len, after,
					  true};
}

static int
v4_pack(struct volume *fs, uint8_t *r, struct v4_extent *v)
{
	uint64_t encoded = v4_fsb(fs, v->disk);
	if (encoded >> 52)
		return EOVERFLOW;
	be64enc(r, ((uint64_t)v->unwritten << 63) | (v->off << 9) | (encoded >> 43));
	be64enc(r + 8, (encoded << 21) | v->len);
	return 0;
}

/*
 * Large trees stay on disk. Descend to one leaf, carrying down the next
 * separator as an exclusive bound. Every visited node belongs to this
 * transaction. Parent pointers remain valid until v4_discard().
 */
#define V4_BMAP_MAX_DEPTH 9

/* Each entry describes the parent of the selected child at this level.
 * Index zero is the leaf's immediate parent; depth - 1 is the inode root.
 * The pointer of an external parent is an encoded XFS filesystem block.
 */
struct v4_bmap_parent {
	uint8_t *page;
	unsigned capacity, count, child_slot;
	uint64_t pointer, upper_bound;
};

struct v4_branch {
	struct v4_bmap_parent parents[V4_BMAP_MAX_DEPTH];
	unsigned depth, old_record_count;
	uint8_t *leaf;
	uint64_t first_key, upper_bound, leaf_pointer, old_data_blocks;
};

static int
v4_branch_read(struct v4_tx *tx, struct node *inode, uint8_t *inode_bytes,
	       struct v4_branch *branch, uint64_t logical_block,
	       struct v4_extent *extents)
{
	struct volume *fs = tx->fs;
	uint8_t *page = inode_bytes + V4_CORE;
	unsigned depth = be16dec(page), header_size = 4;
	if (!depth || depth > V4_BMAP_MAX_DEPTH || inode->forklen < 20)
		return EOPNOTSUPP;
	branch->depth = depth;
	unsigned capacity = (inode->forklen - 4) / 16;
	uint64_t visited[V4_BMAP_MAX_DEPTH + 1], page_pointer = UINT64_MAX;
	if (physical(fs, inode->ino >> fs->inoplog, &visited[0]))
		return EIO;
	branch->upper_bound = UINT64_MAX;
	branch->first_key = be64dec(page + 4);
	for (unsigned level = depth; level; level--) {
		unsigned count = be16dec(page + (header_size == 4 ? 2 : 6));
		if (!count || count > capacity)
			return EIO;
		uint8_t *keys = page + header_size;
		unsigned child_slot = 0;
		for (unsigned index = 0; index < count; index++) {
			uint64_t key = be64dec(keys + 8 * index);
			if (key >= branch->upper_bound || key >> 54 ||
			    (!index ? key != branch->first_key :
			     key <= be64dec(keys + 8 * (index - 1))))
				return EIO;
			if (key <= logical_block)
				child_slot = index;
		}
		/* A write before the very first extent descends the left spine.
		 * The new first separator will be propagated after insertion. */
		branch->parents[level - 1] = (struct v4_bmap_parent){
		    page, capacity, count, child_slot, page_pointer, branch->upper_bound
		};
		branch->first_key = be64dec(keys + 8 * child_slot);
		if (child_slot + 1 < count)
			branch->upper_bound = be64dec(keys + 8 * (child_slot + 1));
		page_pointer = be64dec(keys + 8 * (capacity + child_slot));
		uint64_t disk_block;
		if (physical(fs, page_pointer, &disk_block) || !v4_range(fs, disk_block, 1))
			return EIO;
		unsigned next = depth - level + 1;
		for (unsigned index = 0; index < next; index++)
			if (visited[index] == disk_block)
				return EIO;
		visited[next] = disk_block;
		int error = v4_get(tx, disk_block * 8, 0x2000, &page);
		if (error)
			return error;
		if (be32dec(page) != 0x424d4150 || be16dec(page + 4) != level - 1 ||
		    ((be64dec(page + 16) == UINT64_MAX) != (branch->upper_bound == UINT64_MAX)))
			return EIO;
		header_size = V4_BMAP_HDR;
		capacity = V4_BMAP_CAP;
	}
	branch->leaf_pointer = page_pointer;
	branch->leaf = page;
	branch->old_record_count = be16dec(page + 6);
	if (!branch->old_record_count || branch->old_record_count > capacity ||
	    branch->old_record_count > be32dec(inode_bytes + 76))
		return EIO;
	uint64_t end = branch->first_key;
	for (unsigned index = 0; index < branch->old_record_count; index++) {
		struct v4_extent *extent = &extents[index];
		if (v4_unpack(fs, page + header_size + index * 16, extent) ||
		    (index ? extent->off < end : extent->off != end))
			return EIO;
		end = extent->off + extent->len;
		if (end > branch->upper_bound)
			return EIO;
		uint64_t data_end = howmany(be64dec(inode_bytes + 56), BS);
		/* Directory BMAP forks also map the high logical DA and free
		 * summary regions. Unlike regular files, these written extents
		 * intentionally reside beyond di_size. */
		if ((be16dec(inode_bytes + 2) & S_IFMT) == S_IFDIR) {
			if (extent->unwritten || (end > data_end &&
			    (extent->off < DA_ROOT || end > 3ULL * DA_ROOT)))
				return EOPNOTSUPP;
		} else if (end > data_end && !extent->unwritten)
			return EOPNOTSUPP;
		for (unsigned ancestor = 0; ancestor <= depth; ancestor++)
			if (visited[ancestor] >= extent->disk &&
			    visited[ancestor] - extent->disk < extent->len)
				return EIO;
		for (unsigned earlier = 0; earlier < index; earlier++)
			if (extent->disk < extents[earlier].disk + extents[earlier].len &&
			    extents[earlier].disk < extent->disk + extent->len)
				return EIO;
		branch->old_data_blocks += extent->len;
	}
	return branch->old_data_blocks <= be64dec(inode_bytes + 64) ? 0 : EIO;
}

/* Look up a mapping after an earlier directory edit in the same
 * transaction. Follow the staged root and staged external pages;
 * release read-only pages that were not already in the transaction. */
static int
v4_map_staged(struct v4_tx *tx, struct node *inode, uint64_t logical,
    uint64_t *disk, unsigned *run)
{
	if (inode->data[5] != BTREE || !tx->directory_mappings_changed)
		return map_run(tx->fs, inode, logical, disk, run);
	struct v4_branch branch = {0};
	struct v4_extent *extents = g_malloc(V4_BMAP_CAP * sizeof(*extents), M_WAITOK);
	unsigned before = tx->count;
	int error = v4_branch_read(tx, inode, inode->data, &branch, logical, extents);
	*disk = 0;
	*run = 1;
	if (!error) {
		for (unsigned slot = 0; slot < branch.old_record_count; slot++) {
			const struct v4_extent *extent = &extents[slot];
			if (logical < extent->off)
				break;
			if (logical - extent->off >= extent->len)
				continue;
			if (!extent->unwritten) {
				*disk = extent->disk + logical - extent->off;
				*run = extent->len - (logical - extent->off);
			}
			break;
		}
	}
	while (tx->count > before)
		v4_sp_drop_read(tx, before);
	g_free(extents);
	return error;
}

/* An internal BMAP entry has its low logical key in one array and the
 * encoded AG-relative child pointer in a separate array. The arrays have
 * fixed capacities on disk; use a packed scratch array during a split. */
struct v4_bmap_entry {
	uint64_t key, pointer;
};

static void
v4_bmap_store_node(uint8_t *page, unsigned header_size, unsigned capacity,
		   const struct v4_bmap_entry *entries, unsigned count)
{
	uint8_t *keys = page + header_size;
	uint8_t *pointers = keys + 8 * capacity;
	memset(keys, 0, 16 * capacity);
	be16enc(page + (header_size == 4 ? 2 : 6), count);
	for (unsigned index = 0; index < count; index++) {
		be64enc(keys + 8 * index, entries[index].key);
		be64enc(pointers + 8 * index, entries[index].pointer);
	}
}

/* Allocate an initialized external BMAP page. The caller must link it
 * and account for its block in the same journal transaction. */
static int
v4_bmap_new_page(struct v4_tx *tx, struct node *inode, unsigned level,
		 uint64_t *pointer, uint8_t **page)
{
	struct volume *fs = tx->fs;
	unsigned home_ag = inode->ino >> (fs->aglog + fs->inoplog);
	uint64_t disk_block;
	int error = v4_alloc(tx, home_ag, 1, &disk_block);
	if (error)
		return error;
	*pointer = v4_fsb(fs, disk_block);
	if ((error = v4_get(tx, disk_block * 8, 0x2000, page)))
		return error;
	memset(*page, 0, BS);
	be32enc(*page, 0x424d4150);
	be16enc(*page + 4, level);
	be64enc(*page + 8, UINT64_MAX);
	be64enc(*page + 16, UINT64_MAX);
	return 0;
}

/* Insert a new external page to the right of an existing node. Check
 * the adjacent node's back link and low key before changing either. */
static int
v4_bmap_new_sibling(struct v4_tx *tx, struct node *inode,
		   uint8_t *left_page, uint64_t left_pointer, unsigned level,
		   uint64_t upper_bound, uint64_t *new_pointer, uint8_t **new_page)
{
	struct volume *fs = tx->fs;
	uint64_t old_right = be64dec(left_page + 16);
	uint8_t *neighbor = NULL;
	int error;
	if (old_right != UINT64_MAX) {
		uint64_t neighbor_disk;
		if (old_right == left_pointer ||
		    physical(fs, old_right, &neighbor_disk) ||
		    !v4_range(fs, neighbor_disk, 1))
			return EIO;
		if ((error = v4_get(tx, neighbor_disk * 8, 0x2000, &neighbor)))
			return error;
		if (be32dec(neighbor) != 0x424d4150 ||
		    be16dec(neighbor + 4) != level ||
		    !be16dec(neighbor + 6) ||
		    be16dec(neighbor + 6) > V4_BMAP_CAP ||
		    be64dec(neighbor + 8) != left_pointer)
			return EIO;
		uint64_t neighbor_key = be64dec(neighbor + V4_BMAP_HDR);
		if (!level)
			neighbor_key = (neighbor_key & INT64_MAX) >> 9;
		if (neighbor_key != upper_bound)
			return EIO;
	} else if (upper_bound != UINT64_MAX)
		return EIO;
	if ((error = v4_bmap_new_page(tx, inode, level, new_pointer, new_page)))
		return error;
	if (*new_pointer == old_right || *new_pointer == left_pointer)
		return EIO;
	be64enc(*new_page + 8, left_pointer);
	be64enc(*new_page + 16, old_right);
	be64enc(left_page + 16, *new_pointer);
	if (neighbor)
		be64enc(neighbor + 8, *new_pointer);
	return 0;
}

/* Lower the first separator on the left spine after a write before
 * the old first extent. All other insertions preserve the low key. */
static int
v4_bmap_lower_first(struct v4_branch *branch, uint64_t new_key)
{
	if (new_key == branch->first_key)
		return 0;
	if (new_key > branch->first_key || be64dec(branch->leaf + 8) != UINT64_MAX)
		return EOPNOTSUPP;
	for (unsigned level = 0; level < branch->depth; level++)
		if (branch->parents[level].child_slot)
			return EIO;
	for (unsigned level = 0; level < branch->depth; level++) {
		struct v4_bmap_parent *parent = &branch->parents[level];
		unsigned header_size = level + 1 == branch->depth ? 4 : V4_BMAP_HDR;
		be64enc(parent->page + header_size, new_key);
	}
	return 0;
}

/* Insert the right child after a split. Propagate full internal-node
 * splits recursively. If the inode root fills, move its entries into
 * an external node and increase the root level; the small inode root
 * then has exactly one child, as in the XFS inode-root promotion case.
 * Count every newly allocated metadata block for di_nblocks. */
static int
v4_bmap_insert_parent(struct v4_tx *tx, struct node *inode,
		      struct v4_branch *branch, struct v4_bmap_entry added,
		      unsigned *new_blocks)
{
	struct v4_bmap_entry *entries =
	    g_malloc((V4_BMAP_CAP + 1) * sizeof(*entries), M_WAITOK);
	int error = 0;
	for (unsigned index = 0; index < branch->depth; index++) {
		struct v4_bmap_parent *parent = &branch->parents[index];
		bool inode_root = index + 1 == branch->depth;
		unsigned header_size = inode_root ? 4 : V4_BMAP_HDR;
		uint8_t *keys = parent->page + header_size;
		uint8_t *pointers = keys + 8 * parent->capacity;
		for (unsigned slot = 0; slot < parent->count; slot++)
			entries[slot] = (struct v4_bmap_entry){
			    be64dec(keys + 8 * slot), be64dec(pointers + 8 * slot)
			};
		unsigned position = parent->child_slot + 1;
		if (position > parent->count ||
		    added.key <= entries[position - 1].key ||
		    (position < parent->count && added.key >= entries[position].key)) {
			error = EIO;
			break;
		}
		memmove(entries + position + 1, entries + position,
			(parent->count - position) * sizeof(*entries));
		entries[position] = added;
		unsigned count = parent->count + 1;
		if (count <= parent->capacity) {
			v4_bmap_store_node(parent->page, header_size,
					   parent->capacity, entries, count);
			break;
		}
		uint8_t *external_page;
		uint64_t external_pointer;
		unsigned node_level = index + 1;
		if (inode_root) {
			if (branch->depth == V4_BMAP_MAX_DEPTH || count > V4_BMAP_CAP) {
				error = EOPNOTSUPP;
				break;
			}
			error = v4_bmap_new_page(tx, inode, node_level,
						 &external_pointer, &external_page);
			if (error)
				break;
			v4_bmap_store_node(external_page, V4_BMAP_HDR,
					   V4_BMAP_CAP, entries, count);
			struct v4_bmap_entry promoted = {entries[0].key, external_pointer};
			be16enc(parent->page, node_level + 1);
			v4_bmap_store_node(parent->page, 4, parent->capacity, &promoted, 1);
			(*new_blocks)++;
			break;
		}
		error = v4_bmap_new_sibling(tx, inode, parent->page, parent->pointer,
					    node_level, parent->upper_bound,
					    &external_pointer, &external_page);
		if (error)
			break;
		unsigned left_count = count / 2;
		v4_bmap_store_node(parent->page, V4_BMAP_HDR, V4_BMAP_CAP,
				   entries, left_count);
		v4_bmap_store_node(external_page, V4_BMAP_HDR, V4_BMAP_CAP,
				   entries + left_count, count - left_count);
		(*new_blocks)++;
		added = (struct v4_bmap_entry){entries[left_count].key, external_pointer};
	}
	g_free(entries);
	return error;
}

static int
v4_split_leaf(struct v4_tx *tx, struct node *inode, struct v4_branch *branch,
	      uint64_t first_right_key, uint8_t **new_leaf, unsigned *new_blocks)
{
	uint64_t leaf_pointer;
	int error = v4_bmap_new_sibling(tx, inode, branch->leaf, branch->leaf_pointer, 0,
					 branch->upper_bound, &leaf_pointer, new_leaf);
	if (error)
		return error;
	(*new_blocks)++;
	struct v4_bmap_entry entry = {first_right_key, leaf_pointer};
	return v4_bmap_insert_parent(tx, inode, branch, entry, new_blocks);
}

static int
v4_branch_write(struct v4_tx *tx, struct node *inode, uint8_t *inode_bytes,
		struct v4_branch *branch, struct v4_extent *extents,
		unsigned count, uint64_t data_blocks, uint64_t size)
{
	if (!count || extents[count - 1].off + extents[count - 1].len > branch->upper_bound ||
	    (count < branch->old_record_count && count < V4_BMAP_CAP / 2))
		return EOPNOTSUPP;
	uint64_t total_records = (uint64_t)be32dec(inode_bytes + 76) -
	    branch->old_record_count + count;
	if (total_records > INT32_MAX)
		return EFBIG;
	int error = v4_bmap_lower_first(branch, extents[0].off);
	if (error)
		return error;
	uint8_t *parts[2] = {branch->leaf, NULL};
	unsigned first_count = count, metadata_blocks = 0;
	if (count > V4_BMAP_CAP) {
		first_count = count / 2;
		error = v4_split_leaf(tx, inode, branch, extents[first_count].off,
				      &parts[1], &metadata_blocks);
		if (error)
			return error;
	}
	for (unsigned part = 0; part < 2 && parts[part]; part++) {
		unsigned records = part ? count - first_count : first_count;
		be16enc(parts[part] + 6, records);
		uint8_t *record = parts[part] + V4_BMAP_HDR;
		memset(record, 0, BS - V4_BMAP_HDR);
		for (unsigned index = 0; index < records; index++)
			if ((error = v4_pack(tx->fs, record + index * 16, extents++)))
				return error;
	}
	be32enc(inode_bytes + 76, total_records);
	be64enc(inode_bytes + 64, be64dec(inode_bytes + 64) - branch->old_data_blocks +
		data_blocks + metadata_blocks);
	be64enc(inode_bytes + 56, size);
	return v4_stamp(inode_bytes, false);
}

/* Rebalance the leaves in one transaction. Reuse the leftmost pages,
 * release surplus pages and collapse back to inline extents when possible.
 * The inode, allocation indices and new leaf contents share a log record. */
static int
v4_encode(struct v4_tx *tx, struct v4_tree *tree, struct node *n, uint8_t *ip,
	  struct v4_extent *v, unsigned nr, uint64_t size)
{
	struct volume *fs = tx->fs;
	unsigned used = 0;
	uint64_t blocks = 0;
	for (unsigned j = 0; j < nr; j++) {
		blocks += v[j].len;
		struct v4_extent *a = used ? &v[used - 1] : NULL;
		if (a && a->off + a->len == v[j].off &&
		    a->disk + a->len == v[j].disk && a->unwritten == v[j].unwritten &&
		    a->disk / fs->agsize == v[j].disk / fs->agsize &&
		    a->len + v[j].len <= 0x1fffff)
			a->len += v[j].len;
		else
			v[used++] = v[j];
	}
	if (tree->branch)
		return v4_branch_write(tx, n, ip, tree->branch, v, used, blocks,
				       size);
	unsigned leaves = used > n->forklen / 16 ? howmany(used, V4_BMAP_CAP) : 0;
	unsigned cap = n->forklen >= 4 ? (n->forklen - 4) / 16 : 0;
	if (leaves > cap || leaves > V4_MAX_LEAVES)
		return EOPNOTSUPP;
	unsigned home = n->ino >> (fs->aglog + fs->inoplog);
	int e;
	for (unsigned j = tree->count; j < leaves; j++) {
		if ((e = v4_alloc(tx, home, 1, &tree->disk[j])))
			return e;
		tree->ptr[j] = v4_fsb(fs, tree->disk[j]);
	}
	for (unsigned j = leaves; j < tree->count; j++) {
		uint64_t disk = tree->disk[j];
		if ((e = v4_forget_page(tx, disk, 0x2000, false)) ||
		    (e = v4_space(tx, disk / fs->agsize, 1, &disk, true)))
			return e;
	}
	uint8_t *root = ip + V4_CORE;
	memset(root, 0, n->forklen);
	ip[5] = leaves ? BTREE : EXTENTS;
	if (!leaves) {
		for (unsigned i = 0; i < used; i++)
			if ((e = v4_pack(fs, root + 16 * i, &v[i])))
				return e;
	} else {
		be16enc(root, 1);
		be16enc(root + 2, leaves);
		unsigned start = 0;
		for (unsigned i = 0; i < leaves; i++) {
			unsigned count = howmany(used - start, leaves - i);
			uint8_t *leaf;
			e = v4_get(tx, tree->disk[i] * 8, 0x2000, &leaf);
			if (e)
				return e;
			memset(leaf, 0, BS);
			be32enc(leaf, 0x424d4150);
			be16enc(leaf + 6, count);
			be64enc(leaf + 8, i ? tree->ptr[i - 1] : UINT64_MAX);
			be64enc(leaf + 16,
				i + 1 < leaves ? tree->ptr[i + 1] : UINT64_MAX);
			be64enc(root + 4 + 8 * i, v[start].off);
			be64enc(root + 4 + 8 * (cap + i), tree->ptr[i]);
			for (unsigned j = 0; j < count; j++) {
				e = v4_pack(fs, leaf + V4_BMAP_HDR + j * 16,
					    &v[start++]);
				if (e)
					return e;
			}
		}
	}
	be32enc(ip + 76, used);
	be64enc(ip + 64, blocks + leaves);
	be64enc(ip + 56, size);
	return v4_stamp(ip, false);
}
