/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Legacy DIR2 removal and rename. Keep logical data addresses stable:
 * delete a hash entry by making it stale, coalesce the surrounding
 * data space, and update the free-space summary in the same journal
 * transaction. Empty nonzero data blocks are punched from the fork
 * in that same transaction.
 */

/* Remove from a shortform fork. The last large inode may disappear;
 * in that case repack every inode field back to its 32-bit encoding. */
static int
v4_shortform_erase(struct volume *fs, struct node *parent, uint8_t *inode,
    struct componentname *name, uint64_t expected_inode, unsigned entry_type)
{
	const uint8_t *old = inode + V4_CORE;
	unsigned size = be64dec(inode + 56);
	unsigned width = old[1] ? 8 : 4;
	if (size < 2 + width || size > parent->forklen || !old[0])
		return EIO;
	unsigned source = 2, destination = 2, matches = 0, large_count = 0;
	unsigned previous_offset = 48;
	uint8_t *replacement = g_malloc(parent->forklen, M_WAITOK | M_ZERO);
	int error = EIO;
	/* First pass validates every entry and counts large inode fields. */
	for (unsigned i = 0; i <= old[0]; i++) {
		unsigned entry = source, length = 0;
		if (i) {
			if (source + 3 > size || !old[source] ||
			    be16dec(old + source + 1) < previous_offset)
				goto out;
			length = 3 + old[source] + fs->ftype;
			previous_offset = be16dec(old + source + 1) +
			    v4_entry_size(fs, old[source]);
			if (previous_offset > BS || length > size - source)
				goto out;
			source += length;
		}
		if (width > size - source)
			goto out;
		uint64_t number = width == 8 ? be64dec(old + source) :
		    be32dec(old + source);
		if (!number)
			goto out;
		if (i && old[entry] == name->cn_namelen &&
		    !memcmp(old + entry + 3, name->cn_nameptr, name->cn_namelen)) {
			if (number != expected_inode ||
			    (fs->ftype && old[source - 1] != entry_type) || matches++)
				goto out;
		} else
			large_count += number > UINT32_MAX;
		source += width;
	}
	if (source != size || matches != 1 ||
	    large_count + (expected_inode > UINT32_MAX) != old[1])
		goto out;
	unsigned new_width = large_count ? 8 : 4;
	source = 2;
	replacement[0] = old[0] - 1;
	replacement[1] = large_count;
	for (unsigned i = 0; i <= old[0]; i++) {
		unsigned entry = source, length = i ? 3 + old[source] + fs->ftype : 0;
		source += length;
		uint64_t number = width == 8 ? be64dec(old + source) :
		    be32dec(old + source);
		source += width;
		if (i && old[entry] == name->cn_namelen &&
		    !memcmp(old + entry + 3, name->cn_nameptr, name->cn_namelen))
			continue;
		memcpy(replacement + destination, old + entry, length);
		destination += length;
		if (new_width == 8)
			be64enc(replacement + destination, number);
		else
			be32enc(replacement + destination, number);
		destination += new_width;
	}
	memcpy(inode + V4_CORE, replacement, parent->forklen);
	be64enc(inode + 56, destination);
	error = 0;
out:
	g_free(replacement);
	return error;
}

static bool
v4_record_matches(struct volume *fs, const uint8_t *record, unsigned available,
    struct componentname *name, uint64_t inode_number, unsigned entry_type)
{
	return available >= 16 && be16dec(record) != 0xffff &&
	    be64dec(record) == inode_number && record[8] == name->cn_namelen &&
	    v4_entry_size(fs, record[8]) <= available &&
	    !memcmp(record + 9, name->cn_nameptr, record[8]) &&
	    (!fs->ftype || record[9 + record[8]] == entry_type);
}

/* Caller checked the hash address and record identity. Validate the
 * entire data page before merging free ranges; reject an interior
 * address which is not an actual entry boundary. */
static int
v4_data_erase(struct volume *fs, uint8_t *page, unsigned end, unsigned offset)
{
	unsigned tail, live;
	int error = v4_scan_dir(fs, page, end, &tail, &live, NULL);
	if (error)
		return error;
	unsigned position = 16, previous = 0;
	while (position < offset) {
		previous = position;
		position += be16dec(page + position) == 0xffff ?
		    be16dec(page + position + 2) :
		    v4_entry_size(fs, page[position + 8]);
	}
	if (position != offset || position >= end ||
	    be16dec(page + position) == 0xffff)
		return EIO;
	unsigned length = v4_entry_size(fs, page[position + 8]);
	if (position + length < end &&
	    be16dec(page + position + length) == 0xffff)
		length += be16dec(page + position + length + 2);
	if (previous && be16dec(page + previous) == 0xffff) {
		length += position - previous;
		position = previous;
	}
	v4_unused(page, position, length);
	return v4_scan_dir(fs, page, end, &tail, &live, NULL);
}

static int
v4_block_erase(struct volume *fs, uint8_t *page, struct componentname *name,
    uint64_t inode_number, unsigned entry_type)
{
	unsigned count = be32dec(page + BS - 8), stale = be32dec(page + BS - 4);
	if (be32dec(page) != V4_BLOCK || count > (BS - 24) / 8 || stale >= count)
		return EIO;
	unsigned end = BS - 8 - count * 8, tail, live, offset = 0;
	int error = v4_scan_dir(fs, page, end, &tail, &live, NULL);
	if (error || live != count - stale)
		return EIO;
	uint32_t hash = name_hash(name);
	uint8_t *matched = NULL;
	for (unsigned i = 0; i < count; i++) {
		uint8_t *index = page + end + i * 8;
		unsigned address = be32dec(index + 4);
		if (be32dec(index) != hash || !address)
			continue;
		if (address >= end / 8 || address < 2)
			return EIO;
		unsigned candidate = address * 8;
		if (v4_record_matches(fs, page + candidate, end - candidate,
		    name, inode_number, entry_type)) {
			if (matched)
				return EIO;
			matched = index;
			offset = candidate;
		}
	}
	if (!matched)
		return ENOENT;
	if ((error = v4_data_erase(fs, page, end, offset)))
		return error;
	be32enc(matched + 4, 0);
	be32enc(page + BS - 4, stale + 1);
	return 0;
}

/* Return a staged directory page using the existing immutable BMAP.
 * When rename edits the same parent twice, v4_get returns the first
 * edit's staged bytes rather than reading a stale home block. */
static int
v4_indexed_page(struct v4_tx *tx, struct v4_directory *directory,
    unsigned logical, unsigned type, uint8_t **page)
{
	return v4_dir_page(tx, directory, logical, type, false, page);
}

#include "v4dirpunch.inc"
#include "v4dajoin.inc"

/* Locate a candidate hash entry on a Leaf1 or LeafN page. Hash
 * collisions are resolved against the actual inode number and name. */
static int
v4_indexed_erase_leaf(struct v4_tx *tx, struct v4_directory *directory,
    uint8_t *inode_bytes, uint8_t *leaf, bool node, struct componentname *name,
    uint64_t inode_number, unsigned entry_type)
{
	struct volume *fs = tx->fs;
	unsigned count = be16dec(leaf + 12), stale = be16dec(leaf + 14);
	if (!count || count > V4_DA_CAP || stale > count)
		return EIO;
	if (!node && (be32dec(leaf + BS - 4) != directory->pages ||
	    directory->pages > (BS - 20) / 2 ||
	    16 + 8 * count + 2 * directory->pages + 4 > BS))
		return EIO;
	uint32_t hash = name_hash(name);
	for (unsigned i = 0; i < count; i++) {
		uint8_t *index = leaf + 16 + 8 * i;
		unsigned address = be32dec(index + 4);
		if (!address || be32dec(index) != hash)
			continue;
		unsigned data_block = address / (BS / 8);
		unsigned offset = address % (BS / 8) * 8;
		if (data_block >= directory->pages || offset < 16 || offset > BS - 16)
			return EIO;
		uint8_t *page, *summary = NULL, *best;
		unsigned before = tx->count;
		int error = v4_indexed_page(tx, directory, data_block, 0x5800, &page);
		if (error)
			return error;
		if (be32dec(page) != V4_DATA)
			return EIO;
		if (!v4_record_matches(fs, page + offset, BS - offset,
		    name, inode_number, entry_type)) {
			v4_sp_drop_read(tx, before);
			continue;
		}
		if (node) {
			unsigned group = data_block / V4_FREE_CAP;
			if ((error = v4_indexed_page(tx, directory, V4_FREE_DB + group,
			    0x6000, &summary)) ||
			    (error = v4_summary_check(directory, summary, group)))
				return error;
			unsigned slot = data_block % V4_FREE_CAP;
			if (slot >= be32dec(summary + 8))
				return EIO;
			best = summary + 16 + slot * 2;
		} else
			best = leaf + BS - 4 - 2 * directory->pages + 2 * data_block;
		if (be16dec(best) != be16dec(page + 6) || stale == count)
			return EIO;
		if ((error = v4_data_erase(fs, page, BS, offset)))
			return error;
		be16enc(best, be16dec(page + 6));
		be32enc(index + 4, 0);
		be16enc(leaf + 14, stale + 1);
		if (data_block && be16dec(page + 6) == BS - 16)
			return v4_reclaim_empty_data(tx, directory, inode_bytes,
			    leaf, summary, data_block, node);
		return 0;
	}
	return ENOENT;
}

static int
v4_dir_erase_staged(struct v4_tx *tx, struct node *parent, uint8_t *inode,
    struct componentname *name, uint64_t inode_number, unsigned entry_type)
{
	struct volume *fs = tx->fs;
	if (inode[5] == LOCAL)
		return v4_shortform_erase(fs, parent, inode, name, inode_number, entry_type);
	if (!parent->size || parent->size % BS || parent->size > (uint64_t)DA_ROOT * BS)
		return EOPNOTSUPP;
	struct v4_directory directory = {.fs = fs, .inode = parent,
	    .transaction = tx, .incremental = true, .pages = parent->size / BS};
	uint64_t root_disk;
	unsigned run;
	int error = v4_dir_mapping(&directory, DA_ROOT, &root_disk, &run);
	if (error)
		return error;
	if (!root_disk) {
		uint8_t *page;
		if (directory.pages != 1)
			return EIO;
		if ((error = v4_indexed_page(tx, &directory, 0, 0x5000, &page)))
			return error;
		return v4_block_erase(fs, page, name, inode_number, entry_type);
	}
	/* Detect Leaf1 vs node from the staged page if already present. */
	uint8_t *probe = NULL;
	unsigned magic = 0;
	for (unsigned i = 0; i < tx->count; i++)
		if (tx->item[i].sector == root_disk * 8) {
			magic = be16dec(tx->item[i].data + 8);
			break;
		}
	if (!magic) {
		if ((error = read_block(fs, root_disk, &probe)))
			return error;
		magic = be16dec(probe + 8);
		g_free(probe);
	}
	uint8_t *page;
	if (magic == V4_LEAF1) {
		if ((error = v4_indexed_page(tx, &directory, DA_ROOT, 0x6800, &page)))
			return error;
		if (be64dec(page))
			return EIO;
		return v4_indexed_erase_leaf(tx, &directory, inode, page, false,
		    name, inode_number, entry_type);
	}
	if (magic == V4_LEAFN) {
		if ((error = v4_indexed_page(tx, &directory, DA_ROOT, 0x7000, &page)) ||
		    (error = v4_da_validate(&directory, page, 0, DA_ROOT)))
			return error;
		struct v4_da_path root = {page, DA_ROOT, 0};
		error = v4_indexed_erase_leaf(tx, &directory, inode, page, true,
		    name, inode_number, entry_type);
		return error ? error : v4_da_after_erase(tx, &directory, inode, &root, 0);
	}
	if (magic != V4_NODE)
		return EOPNOTSUPP;
	if ((error = v4_indexed_page(tx, &directory, DA_ROOT, 0x7800, &page)))
		return error;
	unsigned top = be16dec(page + 14);
	if (!top || top > V4_DA_DEPTH)
		return EIO;
	struct v4_da_path path[V4_DA_DEPTH + 1];
	path[top] = (struct v4_da_path){page, DA_ROOT, 0};
	uint32_t hash = name_hash(name);
	for (unsigned level = top; level; level--) {
		struct v4_da_path *parent = &path[level];
		page = parent->page;
		if ((error = v4_da_validate(&directory, page, level, parent->logical_block)))
			return error;
		unsigned count = be16dec(page + 12), slot = 0;
		while (slot + 1 < count && be32dec(page + 16 + 8 * slot) < hash)
			slot++;
		if (hash > be32dec(page + 16 + 8 * slot))
			return ENOENT;
		if ((error = v4_da_child(tx, &directory, parent, level, slot, &path[level - 1])))
			return error;
	}
	/* Follow the actual next path when equal hashes span leaves. */
	for (unsigned hops = 0; hops < V4_MAX_ITEMS; hops++) {
		page = path[0].page;
		error = v4_indexed_erase_leaf(tx, &directory, inode, page, true,
		    name, inode_number, entry_type);
		if (!error)
			return v4_da_after_erase(tx, &directory, inode, path, top);
		if (error != ENOENT)
			return error;
		if (!be32dec(page) || v4_da_high(page) > hash)
			return ENOENT;
		struct v4_da_path next[V4_DA_DEPTH + 1];
		bool found;
		if ((error = v4_da_peer_path(tx, &directory, path, 0, top,
		    true, next, &found)))
			return error;
		if (!found || be32dec(next[0].page + 16) > hash)
			return ENOENT;
		memcpy(path, next, (top + 1) * sizeof(*path));
	}
	return EOPNOTSUPP;
}

/* Use the current private inode fork for both erases in a replacement.
 * The live vnode is refreshed only after the namespace commit. */
static int
v4_dir_erase(struct v4_tx *tx, struct node *parent, uint8_t *inode,
    struct componentname *name, uint64_t inode_number, unsigned entry_type)
{
	struct node *staged = malloc(sizeof(*staged) + tx->fs->isize,
	    M_XRO, M_WAITOK);
	memcpy(staged, parent, sizeof(*staged));
	v4_refresh_inode(tx->fs, staged, inode);
	int error = v4_dir_erase_staged(tx, staged, inode, name, inode_number,
	    entry_type);
	free(staged, M_XRO);
	return error;
}

/* Return an inode to its existing 64-inode INOBT chunk. Empty chunks
 * remain allocated (Linux accepts free chunks). Never infer a chunk
 * from the AGI's advisory newino hint. */
static int
v4_release_inode(struct v4_tx *tx, uint64_t inode_number)
{
	struct volume *fs = tx->fs;
	unsigned shift = fs->aglog + fs->inoplog;
	unsigned ag = inode_number >> shift;
	uint64_t relative = inode_number - ((uint64_t)ag << shift);
	if (relative > UINT32_MAX)
		return EIO;
	/* Linux may align a V4 inode chunk to fewer than 64 inode
	 * numbers (e.g. 32 with 256-byte inodes). Search for the actual
	 * INOBT predecessor and compute the free bit relative to its key. */
	unsigned relative_inode = relative;
	uint8_t *agi, *sb, *page;
	int error = v4_header(tx, ag, true, &agi);
	if (error || (error = v4_get(tx, 0, 0x9000, &sb)))
		return error;
	unsigned height = be32dec(agi + 24), block = be32dec(agi + 20);
	unsigned free_inodes = be32dec(agi + 28);
	uint64_t total_free = be64dec(sb + 136);
	if (!height || height > V4_IB_HEIGHT || free_inodes >= be32dec(agi + 16) ||
	    be32dec(sb) != XROOT || total_free >= be64dec(sb + 128))
		return EIO;
	unsigned expected_key = 0;
	bool check_key = false;
	for (unsigned level = height - 1;; level--) {
		unsigned before = tx->count;
		if ((error = v4_ib_read(tx, ag, block, level, &page)))
			return error;
		unsigned count = be16dec(page + 6);
		if (!count || (check_key && be32dec(page + 16) != expected_key))
			return EIO;
		unsigned slot = 0, stride = level ? 4 : 16;
		while (slot + 1 < count && be32dec(page + 16 + (slot + 1) * stride) <= relative_inode)
			slot++;
		uint8_t *record = page + 16 + slot * stride;
		if (level) {
			expected_key = be32dec(record);
			if (expected_key > relative_inode)
				return EIO;
			check_key = true;
			block = be32dec(page + V4_IB_PTR + slot * 4);
			v4_sp_drop_read(tx, before);
			continue;
		}
		uint64_t mask = be64dec(record + 8);
		unsigned available = be32dec(record + 4);
		unsigned chunk_start = be32dec(record);
		if (relative_inode < chunk_start || relative_inode - chunk_start >= 64 ||
		    available != __builtin_popcountll(mask) || available >= 64)
			return EIO;
		unsigned bit = relative_inode - chunk_start;
		if (mask & (1ULL << bit))
			return EIO;
		be64enc(record + 8, mask | (1ULL << bit));
		be32enc(record + 4, available + 1);
		be32enc(agi + 28, free_inodes + 1);
		be64enc(sb + 136, total_free + 1);
		return 0;
	}
}

static int
v4_change_ctime(uint8_t *inode)
{
	struct timespec now;
	nanotime(&now);
	if (now.tv_sec < INT32_MIN || now.tv_sec > INT32_MAX)
		return EOVERFLOW;
	be32enc(inode + 48, now.tv_sec);
	be32enc(inode + 52, now.tv_nsec);
	return 0;
}

static int v4_dot_entries(struct volume *, const uint8_t *, uint64_t, uint64_t *);

#include "v4shrink.inc"

/* Check the live hash entries of an empty directory. Stale entries have
 * address zero. The only possible live addresses are dot and dotdot in
 * the first data block, at offsets 16 and 32. */
static int
v4_empty_hashes(const uint8_t *entries, unsigned count, unsigned stale,
    unsigned *dot_mask)
{
	unsigned live = 0;
	if (stale > count)
		return EIO;
	for (unsigned slot = 0; slot < count; slot++) {
		const uint8_t *entry = entries + 8 * slot;
		unsigned address = be32dec(entry + 4);
		if (slot && be32dec(entry) < be32dec(entry - 8))
			return EIO;
		if (!address)
			continue;
		unsigned bit = address == 2 ? 1 : address == 4 ? 2 : 0;
		uint32_t expected_hash = address == 2 ? '.' : ('.' << 7) | '.';
		if (!bit || (*dot_mask & bit) || be32dec(entry) != expected_hash)
			return EIO;
		*dot_mask |= bit;
		live++;
	}
	return live == count - stale ? 0 : EIO;
}

/*
 * An empty indexed directory may still own data, index and summary
 * blocks. Validate all mappings without staging the retiring pages in
 * the log. Every live data entry must be dot or dotdot, and the hash
 * index must agree. The complete mapped fork is returned atomically
 * with the last parent entry and the inode bitmap.
 */
static int
v4_empty_indexed(struct volume *fs, struct node *node,
    struct v4_extent *extents, uint64_t parent_number)
{
	if (!node->size || node->size % BS ||
	    node->size > (uint64_t)DA_ROOT * BS || !node->count)
		return EIO;
	struct v4_directory directory = {.fs = fs, .inode = node,
	    .ext = extents, .count = node->count, .pages = node->size / BS};
	if (extents[0].off != 0)
		return EIO;
	unsigned dot_mask = 0;
	bool block_format = false, index_root = false;
	int error = 0;
	for (unsigned i = 0; !error && i < node->count; i++) {
		struct v4_extent *extent = &extents[i];
		uint64_t end = extent->off + extent->len;
		if (extent->unwritten ||
		    (end > directory.pages &&
		    !(extent->off >= DA_ROOT && end <= V4_FREE_DB) &&
		    !(extent->off >= V4_FREE_DB &&
		    end <= V4_FREE_DB + howmany(directory.pages, V4_FREE_CAP))))
			return EIO;
		for (unsigned offset = 0; !error && offset < extent->len; offset++) {
			uint64_t logical = extent->off + offset;
			uint8_t *page;
			error = read_block(fs, extent->disk + offset, &page);
			if (error)
				break;
			if (logical < directory.pages) {
				unsigned data_end = BS;
				uint32_t magic = be32dec(page);
				if (magic == V4_BLOCK && !logical && directory.pages == 1) {
					unsigned count = be32dec(page + BS - 8);
					unsigned stale = be32dec(page + BS - 4);
					if (count > (BS - 16 - 8) / 8)
						error = EIO;
					else {
						data_end = BS - 8 - count * 8;
						if (stale > count)
							error = EIO;
						else if (count - stale > 2)
							error = ENOTEMPTY;
						else
							error = v4_empty_hashes(page + data_end,
							    count, stale, &dot_mask);
					}
					block_format = true;
				} else if (magic != V4_DATA)
					error = EIO;
				unsigned tail, live;
				if (!error)
					error = v4_scan_dir(fs, page, data_end, &tail, &live, NULL);
				if (!error && live != (logical ? 0U : 2U))
					error = live > (logical ? 0U : 2U) ? ENOTEMPTY : EIO;
				if (!error && !logical) {
					uint64_t actual_parent;
					error = v4_dot_entries(fs, page, node->ino, &actual_parent);
					if (!error && actual_parent != parent_number)
						error = EIO;
				}
			} else if (block_format)
				error = EIO;
			else if (logical < V4_FREE_DB) {
				unsigned magic = be16dec(page + 8);
				unsigned count = be16dec(page + 12);
				unsigned stale_or_level = be16dec(page + 14);
				if (logical == DA_ROOT)
					index_root = true;
				if (magic == V4_NODE) {
					if (!stale_or_level || stale_or_level > V4_DA_DEPTH)
						error = EIO;
					else
						error = v4_da_validate(&directory, page,
						    stale_or_level, logical);
				} else if ((magic == V4_LEAFN || magic == V4_LEAF1) &&
				    count <= V4_DA_CAP) {
					if (magic == V4_LEAF1) {
						unsigned bests = be32dec(page + BS - 4);
						if (logical != DA_ROOT || bests > (BS - 20) / 2 ||
						    16 + count * 8 > BS - 4 - bests * 2)
							error = EIO;
					}
					if (!error)
						error = v4_empty_hashes(page + 16,
						    count, stale_or_level, &dot_mask);
				} else
					error = EIO;
			} else
				error = v4_summary_check(&directory, page, logical - V4_FREE_DB);
			g_free(page);
		}
	}
	if (!error && (dot_mask != 3 || (!block_format && !index_root)))
		error = EIO;
	return error;
}

/* Return a complete extent or bounded level-one BMAP fork. Validate
 * before changing the allocator, and never write retiring BMAP pages.
 * Deeper trees need a separate bounded retirement mechanism. */
static int
v4_retire_mapped(struct v4_tx *tx, struct node *node,
    unsigned entry_type, uint64_t parent_number)
{
	struct volume *fs = tx->fs;
	struct v4_tree tree = {0};
	if (node->count > V4_MAX_RECS)
		return EOPNOTSUPP;
	struct v4_extent *extents = malloc(MAX(node->count, 1) * sizeof(*extents),
	    M_XRO, M_WAITOK);
	int error = v4_decode(fs, node, &tree, extents);
	if (!error && entry_type == XFT_DIR)
		error = v4_empty_indexed(fs, node, extents, parent_number);
	for (unsigned i = 0; !error && i < node->count; i++) {
		uint64_t disk = extents[i].disk;
		error = v4_space(tx, disk / fs->agsize, extents[i].len, &disk, true);
	}
	for (unsigned i = 0; !error && i < tree.count; i++) {
		uint64_t disk = tree.disk[i];
		error = v4_space(tx, disk / fs->agsize, 1, &disk, true);
	}
	free(extents, M_XRO);
	return error;
}

#include "v4orphan.inc"

/* Retire the last name only if all allocated blocks fit one bounded
 * transaction. The caller has verified the vnode is not open. */
static int
v4_drop_name(struct v4_tx *tx, struct node *node, uint8_t *inode,
    unsigned entry_type, uint64_t parent_number, bool defer_retirement, bool *retired)
{
	unsigned links = be32dec(inode + 16);
	if (!links)
		return EIO;
	if (entry_type != XFT_DIR && links > 1) {
		be32enc(inode + 16, links - 1);
		return v4_change_ctime(inode);
	}
	if (defer_retirement)
		return v4_orphan_insert(tx, node, inode);
	if (entry_type == XFT_DIR && links != 2)
		return ENOTEMPTY;
	if (inode[5] == LOCAL) {
		if (node->count || be64dec(inode + 64))
			return EIO;
		if (entry_type == XFT_DIR) {
			if (inode[V4_CORE])
				return ENOTEMPTY;
			unsigned width = inode[V4_CORE + 1] ? 8 : 4;
			if (node->size != 2 + width ||
			    (width == 8 ? be64dec(inode + V4_CORE + 2) :
			    be32dec(inode + V4_CORE + 2)) != parent_number)
				return EIO;
		} else if (entry_type != XFT_SYMLINK)
			return EIO;
	} else if (inode[5] == EXTENTS || inode[5] == BTREE) {
		int error = v4_retire_mapped(tx, node, entry_type, parent_number);
		if (error)
			return error;
	} else
		return EOPNOTSUPP;
	int error = v4_release_inode(tx, node->ino);
	if (error)
		return error;
	v4_clear_retired_inode(tx->fs, inode);
	*retired = true;
	return 0;
}

static unsigned
v4_vnode_entry_type(struct vnode *vp)
{
	return vp->v_type == VREG ? XFT_REG : vp->v_type == VLNK ? XFT_SYMLINK :
	    vp->v_type == VDIR ? XFT_DIR : 0;
}

static int
v4_remove_name(struct vnode *dvp, struct vnode *victim, struct componentname *cn)
{
	struct volume *fs = VOL(dvp);
	struct node *parent = NODE(dvp), *file = NODE(victim);
	unsigned type = v4_vnode_entry_type(victim);
	bool retire = type == XFT_DIR || be32dec(file->data + 16) == 1;
	bool retired = false;
	bool defer_retirement = retire && vrefcnt(victim) > 1;
	struct v4_tx tx = {.fs = fs};
	uint8_t *directory, *inode;
	int error;
	if ((dvp->v_mount->mnt_flag & MNT_RDONLY) || cn->cn_cred->cr_uid)
		return EROFS;
	if (!type || dvp == victim || !v4_name_valid(cn) ||
	    !v4_namespace_inode(fs, parent) || !v4_namespace_inode(fs, file))
		return EOPNOTSUPP;
	if (defer_retirement && (type != XFT_REG || !write_slot(victim)))
		return EBUSY;
	if (retire && !defer_retirement && victim->v_type == VREG &&
	    (error = vinvalbuf(victim, 0, 0, 0)))
		return error;
	sx_xlock(&fs->inode_lock);
	error = fs->failed ? EIO : v4_inode(&tx, parent->ino, parent, &directory);
	if (!error)
		error = v4_inode(&tx, file->ino, file, &inode);
	if (!error)
		error = v4_dir_erase(&tx, parent, directory, cn, file->ino, type);
	if (!error)
		error = v4_drop_name(&tx, file, inode, type, parent->ino, defer_retirement, &retired);
	if (!error && type == XFT_DIR) {
		unsigned links = be32dec(directory + 16);
		if (links < 3)
			error = EIO;
		else
			be32enc(directory + 16, links - 1);
	}
	if (!error)
		error = v4_stamp(directory, false);
	if (!error && !(error = v4_commit(&tx))) {
		v4_refresh_inode(fs, parent, directory);
		v4_refresh_inode(fs, file, inode);
		if (defer_retirement)
			orphan_track(fs, file);
	}
	v4_discard(&tx);
	if (!error)
		v4_shrink_small_directory(fs, parent);
	sx_xunlock(&fs->inode_lock);
	if (!error) {
		cache_purge(victim);
		cache_purge_negative(dvp);
		if (retired) {
			vfs_hash_remove(victim);
			file->removed = true;
		}
	}
	return error;
}

/* Validate the two fixed DIR2 dot entries. Their name hashes and
 * byte addresses do not change when the parent inode changes. */
static int
v4_dot_entries(struct volume *fs, const uint8_t *page, uint64_t child,
	uint64_t *parent)
{
	uint32_t magic = be32dec(page);
	if ((magic != V4_BLOCK && magic != V4_DATA) ||
		be64dec(page + 16) != child || page[24] != 1 || page[25] != '.' ||
		(fs->ftype && page[26] != XFT_DIR) || be16dec(page + 30) != 16 ||
		!be64dec(page + 32) || page[40] != 2 || page[41] != '.' ||
		page[42] != '.' || (fs->ftype && page[43] != XFT_DIR) ||
		be16dec(page + 46) != 32)
		return EIO;
	*parent = be64dec(page + 32);
	return 0;
}

/* Read an ancestor without taking another vnode or inode_lock. The
 * caller owns the volume's exclusive namespace lock, and no transaction
 * has yet changed the ancestry. The first directory data page can be
 * mapped by any supported BMAP depth. */
static int
v4_read_parent(struct volume *fs, uint64_t number, uint64_t *parent)
{
	uint64_t disk;
	uint8_t *page;
	int error;
	if (!number || physical(fs, number >> fs->inoplog, &disk) ||
		!v4_range(fs, disk, 1))
		return EIO;
	if ((error = read_block(fs, disk, &page)))
		return error;
	const uint8_t *inode = page + (number & ((1U << fs->inoplog) - 1)) * fs->isize;
	unsigned fork_end = inode[82] ? V4_CORE + 8U * inode[82] : fs->isize;
	uint64_t size = be64dec(inode + 56);
	unsigned count = be32dec(inode + 76);
	error = EIO;
	if (be16dec(inode) != 0x494e || inode[4] != 2 ||
		(be16dec(inode + 2) & S_IFMT) != S_IFDIR || !be32dec(inode + 16) ||
		fork_end <= V4_CORE || fork_end > fs->isize)
		goto done;
	unsigned forklen = fork_end - V4_CORE;
	if (inode[5] == LOCAL) {
		unsigned width = inode[V4_CORE + 1] ? 8 : 4;
		if (count || size < 2 + width || size > forklen)
			goto done;
		*parent = width == 8 ? be64dec(inode + V4_CORE + 2) :
			be32dec(inode + V4_CORE + 2);
		error = *parent ? 0 : EIO;
	} else if (inode[5] == EXTENTS || inode[5] == BTREE) {
		if (!size || size % BS || !count ||
			(inode[5] == EXTENTS && count > forklen / 16) ||
			(inode[5] == BTREE && forklen < 20))
			goto done;
		struct node *ancestor = malloc(sizeof(*ancestor) + fs->isize,
			M_XRO, M_WAITOK | M_ZERO);
		ancestor->ino = number;
		ancestor->size = size;
		ancestor->count = count;
		ancestor->forklen = forklen;
		memcpy(ancestor->data, inode, fs->isize);
		error = map_block(fs, ancestor, 0, &disk);
		free(ancestor, M_XRO);
		if (!error && (!disk || !v4_range(fs, disk, 1)))
			error = EIO;
		if (!error) {
			uint8_t *data;
			if (!(error = read_block(fs, disk, &data))) {
				error = v4_dot_entries(fs, data, number, parent);
				g_free(data);
			}
		}
	}
done:
	g_free(page);
	return error;
}

/* Reject ancestor cycles with a constant-memory tortoise/hare walk.
 * There is no arbitrary pathname-depth cap. Check every hop of the
 * fast cursor so reaching root cannot skip the moving child. */
static int
v4_check_ancestry(struct volume *fs, uint64_t destination, uint64_t child)
{
	uint64_t slow = destination, fast = destination;
	for (;;) {
		for (unsigned hop = 0; hop < 2; hop++) {
			if (fast == child)
				return EINVAL;
			if (fast == fs->root)
				return 0;
			int error = v4_read_parent(fs, fast, &fast);
			if (error)
				return error;
		}
		int error = v4_read_parent(fs, slow, &slow);
		if (error)
			return error;
		if (slow == fast && fast != fs->root)
			return ELOOP;
	}
}

/* Re-encode the shortform parent and each child inode if the moving
 * directory crosses the 32-bit inode boundary. If the wider fields
 * no longer fit, promote to a normal one-block DIR2 representation. */
static int
v4_move_shortform(struct v4_tx *tx, struct node *child, uint8_t *inode,
	uint64_t old_parent, uint64_t new_parent)
{
	struct volume *fs = tx->fs;
	const uint8_t *old = child->data + V4_CORE;
	unsigned width = old[1] ? 8 : 4;
	if (child->size < 2 + width || child->size > child->forklen ||
		child->count || be64dec(inode + 64))
		return EIO;
	unsigned offset = 2, original_large = 0, new_large = 0;
	for (unsigned index = 0; index <= old[0]; index++) {
		if (index) {
			if (offset + 3 > child->size || !old[offset])
				return EIO;
			offset += 3 + old[offset] + fs->ftype;
		}
		if (offset + width > child->size)
			return EIO;
		uint64_t number = width == 8 ? be64dec(old + offset) :
			be32dec(old + offset);
		if (!number || (!index && number != old_parent))
			return EIO;
		original_large += number > UINT32_MAX;
		new_large += (index ? number : new_parent) > UINT32_MAX;
		offset += width;
	}
	if (offset != child->size || original_large != old[1] ||
		new_large > UINT8_MAX)
		return EIO;
	unsigned new_width = new_large ? 8 : 4;
	unsigned new_size = child->size - width * (old[0] + 1) +
		new_width * (old[0] + 1);
	if (new_size <= child->forklen) {
		uint8_t *output = inode + V4_CORE;
		memset(output, 0, child->forklen);
		output[0] = old[0];
		output[1] = new_large;
		unsigned source = 2, destination = 2;
		for (unsigned index = 0; index <= old[0]; index++) {
			unsigned length = index ? 3 + old[source] + fs->ftype : 0;
			memcpy(output + destination, old + source, length);
			destination += length;
			source += length;
			uint64_t number = index ? (width == 8 ? be64dec(old + source) :
				be32dec(old + source)) : new_parent;
			if (new_width == 8)
				be64enc(output + destination, number);
			else
				be32enc(output + destination, number);
			destination += new_width;
			source += width;
		}
		be64enc(inode + 56, destination);
		return 0;
	}
	/* The existing shortform offsets are retained exactly. Rebuild
	 * only the hash index and free ranges for the promoted block. */
	uint64_t disk;
	int error = v4_alloc(tx, child->ino >> (fs->aglog + fs->inoplog), 1, &disk);
	uint8_t *page;
	if (error || (error = v4_get(tx, disk * 8, 0x5000, &page)))
		return error;
	memset(page, 0, BS);
	if ((error = v4_expand_local(fs, child, page)))
		return error;
	be64enc(page + 32, new_parent);
	uint8_t *hashes = g_malloc(BS, M_WAITOK);
	unsigned tail = 0, live = 0;
	error = v4_scan_dir(fs, page, BS - 8, &tail, &live, hashes);
	unsigned end = BS - 8 - 8 * live;
	if (!error && tail > end)
		error = EOPNOTSUPP;
	if (!error) {
		v4_unused(page, tail, end - tail);
		unsigned scratch;
		error = v4_scan_dir(fs, page, end, &tail, &scratch, NULL);
	}
	if (!error) {
		qsort(hashes, live, 8, v4_hashcmp);
		memcpy(page + end, hashes, 8 * live);
		be32enc(page + BS - 8, live);
		be32enc(page + BS - 4, 0);
		struct v4_tree tree = {0};
		struct v4_extent extent = {0, disk, 1, false};
		error = v4_encode(tx, &tree, child, inode, &extent, 1, BS);
		if (!error)
			memcpy(inode + 40, child->data + 40, 8);
	}
	g_free(hashes);
	return error;
}

static int
v4_move_directory(struct v4_tx *tx, struct node *child, uint8_t *inode,
	uint64_t old_parent, uint64_t new_parent)
{
	struct volume *fs = tx->fs;
	if (inode[5] == LOCAL)
		return v4_move_shortform(tx, child, inode, old_parent, new_parent);
	if (inode[5] != EXTENTS && inode[5] != BTREE)
		return EOPNOTSUPP;
	uint64_t disk, parent;
	int error = map_block(fs, child, 0, &disk);
	if (error || !disk || !v4_range(fs, disk, 1))
		return error ? error : EIO;
	uint8_t *original, *staged;
	if ((error = read_block(fs, disk, &original)))
		return error;
	uint32_t magic = be32dec(original);
	error = v4_dot_entries(fs, original, child->ino, &parent);
	g_free(original);
	if (error || parent != old_parent)
		return error ? error : EIO;
	if ((error = v4_get(tx, disk * 8, magic == V4_BLOCK ? 0x5000 : 0x5800, &staged)))
		return error;
	if ((error = v4_dot_entries(fs, staged, child->ino, &parent)) || parent != old_parent)
		return error ? error : EIO;
	be64enc(staged + 32, new_parent);
	return 0;
}

/* A same-parent rename uses a temporary node snapshot if the source
 * or replacement was in a shortform fork. No home buffer is modified
 * until the complete remove / insert / victim retirement is committed. */
static int
v4_rename_name(struct vop_rename_args *ap)
{
	struct vnode *from = ap->a_fdvp, *to = ap->a_tdvp;
	struct vnode *source = ap->a_fvp, *victim = ap->a_tvp;
	struct volume *fs = VOL(from);
	struct node *old_parent = NODE(from), *new_parent = NODE(to), *file = NODE(source);
	unsigned type = v4_vnode_entry_type(source);
	unsigned victim_type = victim ? v4_vnode_entry_type(victim) : 0;
	bool cross = from != to, retired = false, source_locked = false;
	bool defer_retirement = false;
	struct v4_tx tx = {.fs = fs};
	uint8_t *origin, *destination, *inode, *replaced = NULL;
	struct node *staged = NULL;
	int error;

	if (from->v_mount != to->v_mount)
		return EXDEV;
	if ((from->v_mount->mnt_flag & MNT_RDONLY) || ap->a_tcnp->cn_cred->cr_uid)
		return EROFS;
	if (source == victim)
		return 0;
	if (source == from || source == to || victim == from || victim == to)
		return EINVAL;
	if (victim && type == XFT_DIR && victim_type != XFT_DIR)
		return ENOTDIR;
	if (victim && type != XFT_DIR && victim_type == XFT_DIR)
		return EISDIR;
	if (!type || (victim && !victim_type) ||
	    !v4_name_valid(ap->a_fcnp) || !v4_name_valid(ap->a_tcnp) ||
	    !v4_namespace_inode(fs, old_parent) ||
	    !v4_namespace_inode(fs, new_parent) || !v4_namespace_inode(fs, file) ||
	    (victim && !v4_namespace_inode(fs, NODE(victim))))
		return EOPNOTSUPP;
	if (victim && (victim_type == XFT_DIR || be32dec(NODE(victim)->data + 16) == 1)) {
		defer_retirement = vrefcnt(victim) > 1;
		if (defer_retirement && (victim_type != XFT_REG || !write_slot(victim)))
			return EBUSY;
		if (!defer_retirement && victim->v_type == VREG && (error = vinvalbuf(victim, 0, 0, 0)))
			return error;
	}
	if (cross && vn_lock(from, LK_EXCLUSIVE | LK_NOWAIT))
		return EBUSY;
	if (vn_lock(source, LK_EXCLUSIVE | LK_NOWAIT)) {
		error = EBUSY;
		goto unlock_parent;
	}
	source_locked = true;

	sx_xlock(&fs->inode_lock);
	error = fs->failed ? EIO : v4_inode(&tx, old_parent->ino, old_parent, &origin);
	if (!error) {
		if (cross)
			error = v4_inode(&tx, new_parent->ino, new_parent, &destination);
		else
			destination = origin;
	}
	if (!error)
		error = v4_inode(&tx, file->ino, file, &inode);
	if (!error && victim)
		error = v4_inode(&tx, NODE(victim)->ino, NODE(victim), &replaced);
	/* Ancestry and dotdot are checked before staging directory entries.
	 * Adjust link counts in the same journal transaction, including an
	 * empty replacement directory whose link in the new parent is lost. */
	if (!error && type == XFT_DIR && cross)
		error = v4_check_ancestry(fs, new_parent->ino, file->ino);
	if (!error && type == XFT_DIR && cross)
		error = v4_move_directory(&tx, file, inode, old_parent->ino, new_parent->ino);
	if (!error && type == XFT_DIR) {
		unsigned old_links = be32dec(origin + 16);
		unsigned new_links = be32dec(destination + 16);
		if ((cross && old_links < 3) || (victim && new_links < 3) ||
		    (cross && !victim && new_links == UINT32_MAX))
			error = EIO;
		else if (cross) {
			be32enc(origin + 16, old_links - 1);
			if (!victim)
				be32enc(destination + 16, new_links + 1);
		} else if (victim)
			be32enc(origin + 16, old_links - 1);
	}
	if (!error)
		error = v4_dir_erase(&tx, old_parent, origin, ap->a_fcnp, file->ino, type);
	if (!error && victim)
		error = v4_dir_erase(&tx, new_parent, destination, ap->a_tcnp,
		    NODE(victim)->ino, victim_type);
	if (!error && victim)
		error = v4_drop_name(&tx, NODE(victim), replaced, victim_type,
		    new_parent->ino, defer_retirement, &retired);
	if (!error) {
		staged = malloc(sizeof(*staged) + fs->isize, M_XRO, M_WAITOK);
		memcpy(staged, new_parent, sizeof(*staged));
		v4_refresh_inode(fs, staged, destination);
		error = v4_dir_insert(&tx, staged, destination, ap->a_tcnp, file->ino, type);
	}
	if (!error)
		error = v4_stamp(origin, false);
	if (!error && cross)
		error = v4_stamp(destination, false);
	if (!error)
		error = v4_change_ctime(inode);
	if (!error && !(error = v4_commit(&tx))) {
		v4_refresh_inode(fs, old_parent, origin);
		if (cross)
			v4_refresh_inode(fs, new_parent, destination);
		v4_refresh_inode(fs, file, inode);
		if (victim) {
			v4_refresh_inode(fs, NODE(victim), replaced);
			if (defer_retirement)
				orphan_track(fs, NODE(victim));
		}
	}
	if (staged)
		free(staged, M_XRO);
	v4_discard(&tx);
	sx_xunlock(&fs->inode_lock);
	if (!error) {
		cache_purge(source);
		cache_purge_negative(to);
		if (victim) {
			cache_purge(victim);
			if (retired) {
				vfs_hash_remove(victim);
				NODE(victim)->removed = true;
			}
		}
	}
	if (source_locked)
		VOP_UNLOCK(source);
unlock_parent:
	if (cross)
		VOP_UNLOCK(from);
	return error;
}
