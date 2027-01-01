/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Legacy DIR2 creation, from a local fork to XD2B, then Leaf1 and LeafN.
 * Keep existing byte offsets stable, including holes left by Linux.
 * Directory data addresses in the hash index are in units of eight bytes.
 */
#define V4_BLOCK 0x58443242
#define V4_DATA 0x58443244
#define V4_LEAF1 0xd2f1

struct v4_directory {
	struct v4_tree tree;
	struct v4_tx *transaction;
	struct v4_extent *ext;
	struct volume *fs;
	struct node *inode;
	int mapping_error;
	bool incremental;
	unsigned count, capacity, pages, home, indices, data_blocks, summaries;
	unsigned entry_type;
	bool changed;
};

static unsigned
v4_entry_size(struct volume *fs, unsigned len)
{
	return roundup2(11U + fs->ftype + len, 8);
}

static void
v4_unused(uint8_t *p, unsigned off, unsigned bytes)
{
	if (!bytes)
		return;
	memset(p + off, 0, bytes);
	be16enc(p + off, 0xffff);
	be16enc(p + off + 2, bytes);
	be16enc(p + off + bytes - 2, off);
}

static void
v4_entry(struct volume *fs, uint8_t *p, unsigned off, uint64_t ino, const void *name,
	 unsigned len, unsigned type)
{
	unsigned bytes = v4_entry_size(fs, len);
	uint8_t *r = p + off;
	memset(r, 0, bytes);
	be64enc(r, ino);
	r[8] = len;
	memcpy(r + 9, name, len);
	if (fs->ftype)
		r[9 + len] = type;
	be16enc(r + bytes - 2, off);
}

/* Regenerate the three longest free ranges. For XD2B also rebuild all
 * live hash entries, dropping stale slots without moving any names. */
static int
v4_scan_dir(struct volume *fs, uint8_t *p, unsigned end, unsigned *tail,
	    unsigned *live, uint8_t *index)
{
	if (end > BS || end < 16 || end % 8)
		return EIO;
	memset(p + 4, 0, 12);
	*live = 0;
	*tail = 16;
	for (unsigned off = 16; off < end;) {
		uint8_t *r = p + off;
		bool unused = be16dec(r) == 0xffff;
		if (!unused && (end - off < 16 || !r[8] || !be64dec(r)))
			return EIO;
		unsigned bytes = unused ? be16dec(r + 2) : v4_entry_size(fs, r[8]);
		if (bytes < 8 || bytes % 8 || bytes > end - off ||
		    be16dec(r + bytes - 2) != off)
			return EIO;
		if (unused) {
			for (unsigned i = 4; i < 16; i += 4) {
				if (be16dec(p + i + 2) >= bytes)
					continue;
				memmove(p + i + 4, p + i, 12 - i);
				be16enc(p + i, off);
				be16enc(p + i + 2, bytes);
				break;
			}
		} else {
			if (index) {
				struct componentname cn = {
				    .cn_nameptr = (char *)r + 9, .cn_namelen = r[8]};
				be32enc(index + 8 * *live, name_hash(&cn));
				be32enc(index + 8 * *live + 4, off / 8);
			}
			(*live)++;
			*tail = off + bytes;
		}
		off += bytes;
	}
	return 0;
}

static int
v4_hashcmp(const void *x, const void *y)
{
	return memcmp(x, y, 8);
}

/* Locate the first extent ending after the logical block. The extent
 * array is sorted by logical block; holes are not materialized. */
static unsigned
v4_dir_extent_slot(const struct v4_directory *directory, uint64_t logical_block)
{
	unsigned first = 0, last = directory->count;
	while (first < last) {
		unsigned middle = first + (last - first) / 2;
		const struct v4_extent *extent = directory->ext + middle;
		if (extent->off + extent->len <= logical_block)
			first = middle + 1;
		else
			last = middle;
	}
	return first;
}

/* For a deep BMAP the small extent array is only an overlay of newly
 * allocated pages. On-disk mappings remain immutable during the edit;
 * staged BMAP updates are applied after all directory pages are prepared. */
static int
v4_dir_mapping(struct v4_directory *directory, uint64_t logical_block,
    uint64_t *disk, unsigned *run)
{
	unsigned slot = v4_dir_extent_slot(directory, logical_block);
	*disk = 0;
	*run = 1;
	if (slot < directory->count && directory->ext[slot].off <= logical_block) {
		struct v4_extent *extent = directory->ext + slot;
		*disk = extent->disk + logical_block - extent->off;
		*run = extent->len - (logical_block - extent->off);
	} else if (directory->incremental) {
		int error = directory->transaction ?
		    v4_map_staged(directory->transaction, directory->inode, logical_block, disk, run) :
		    map_run(directory->fs, directory->inode, logical_block, disk, run);
		if (error)
			return error;
	}
	if (*disk && !v4_range(directory->fs, *disk, 1))
		return EIO;
	return 0;
}

static bool
v4_dir_mapped(struct v4_directory *directory, uint64_t logical_block)
{
	uint64_t disk;
	unsigned run;
	int error = v4_dir_mapping(directory, logical_block, &disk, &run);
	if (error) {
		directory->mapping_error = error;
		return false;
	}
	return disk != 0;
}

/* Allocate at a logical directory offset. The caller budgets space for
 * data, free summary, leaf and one split per internal level. */
static int
v4_dir_page(struct v4_tx *tx, struct v4_directory *d, uint64_t off, unsigned type,
	    bool create, uint8_t **out)
{
	unsigned i = v4_dir_extent_slot(d, off);
	uint64_t disk;
	unsigned run;
	int e = v4_dir_mapping(d, off, &disk, &run);
	if (e)
		return e;
	if (create) {
		if (d->count >= d->capacity)
			return EOPNOTSUPP;
		if (disk)
			return EIO;
		if ((e = v4_alloc(tx, d->home, 1, &disk)))
			return e;
		memmove(d->ext + i + 1, d->ext + i, (d->count - i) * sizeof(*d->ext));
		d->ext[i] = (struct v4_extent){off, disk, 1, false};
		d->count++;
		d->changed = true;
	} else if (!disk)
		return EIO;
	if ((e = v4_get(tx, disk * 8, type, out)))
		return e;
	if (create)
		memset(*out, 0, BS);
	return 0;
}

/* Shortform dot entries are implicit. Convert real entry offsets exactly. */
static int
v4_expand_local(struct volume *fs, struct node *n, uint8_t *p)
{
	const uint8_t *sf = n->data + V4_CORE;
	unsigned width = sf[1] ? 8 : 4;
	if (n->size < 2 + width)
		return EIO;
	uint64_t parent = width == 8 ? be64dec(sf + 2) : be32dec(sf + 2);
	be32enc(p, V4_BLOCK);
	v4_entry(fs, p, 16, n->ino, ".", 1, 2);
	v4_entry(fs, p, 32, parent, "..", 2, 2);
	unsigned pos = 2 + width, tail = 48;
	for (unsigned i = 0; i < sf[0]; i++) {
		if (pos + 3 > n->size)
			return EIO;
		unsigned len = sf[pos], off = be16dec(sf + pos + 1);
		unsigned bytes = v4_entry_size(fs, len);
		pos += 3;
		if (!len || off < tail || off % 8 || off + bytes > BS - 8 ||
		    pos + len + fs->ftype + width > n->size)
			return EIO;
		v4_unused(p, tail, off - tail);
		const uint8_t *id = sf + pos + len + fs->ftype;
		uint64_t ino = width == 8 ? be64dec(id) : be32dec(id);
		v4_entry(fs, p, off, ino, sf + pos, len, fs->ftype ? id[-1] : 0);
		pos += len + fs->ftype + width;
		tail = off + bytes;
	}
	if (pos != n->size)
		return EIO;
	v4_unused(p, tail, BS - 8 - tail);
	return 0;
}

static int
v4_place(struct volume *fs, uint8_t *page, unsigned end, struct componentname *cn,
	 uint64_t ino, unsigned entry_type, unsigned *off)
{
	unsigned bytes = v4_entry_size(fs, cn->cn_namelen);
	unsigned left = be16dec(page + 6), pos = be16dec(page + 4);
	if (left < bytes || pos < 16 || pos + left > end)
		return EIO;
	v4_entry(fs, page, pos, ino, cn->cn_nameptr, cn->cn_namelen, entry_type);
	v4_unused(page, pos + bytes, left - bytes);
	*off = pos;
	unsigned tail, live;
	return v4_scan_dir(fs, page, end, &tail, &live, NULL);
}

#include "v4node.inc"

/* Compact a Leaf1 index in place. Its free byte summaries grow backwards. */
static int
v4_leaf_insert(struct v4_tx *tx, struct v4_directory *d, uint8_t *leaf,
	       uint8_t *converted, struct componentname *cn, uint64_t ino)
{
	struct volume *fs = tx->fs;
	if (be16dec(leaf + 8) != V4_LEAF1 || be64dec(leaf))
		return EOPNOTSUPP;
	unsigned pages = d->pages, nr = be16dec(leaf + 12), used = 0;
	if (!pages || pages > (BS - 20) / 2 || be32dec(leaf + BS - 4) != pages ||
	    16 + 8 * nr + 2 * pages + 4 > BS)
		return EIO;
	uint8_t *best = leaf + BS - 4 - 2 * pages;
	for (unsigned i = 0; i < nr; i++) {
		uint8_t *r = leaf + 16 + 8 * i;
		if (!be32dec(r + 4))
			continue;
		if (be32dec(r + 4) / (BS / 8) >= pages)
			return EIO;
		if (i != used)
			memcpy(leaf + 16 + used * 8, r, 8);
		used++;
	}
	if (nr - used != be16dec(leaf + 14))
		return EIO;
	unsigned need = v4_entry_size(fs, cn->cn_namelen), db = pages;
	unsigned first_hole = pages;
	for (unsigned slot = 0; slot < pages; slot++) {
		unsigned available = be16dec(best + 2 * slot);
		if (available == V4_FREE_HOLE) {
			if (first_hole == pages)
				first_hole = slot;
		} else if (available > BS - 16 || available % 8)
			return EIO;
		else if (available >= need) {
			db = slot;
			break;
		}
	}
	if (db == pages)
		db = first_hole;
	bool allocate = db == pages || be16dec(best + 2 * db) == V4_FREE_HOLE;
	if (16 + 8 * (used + 1) + 2 * (pages + (db == pages)) + 4 > BS)
		return v4_promote_node(tx, d, leaf, used, cn, ino);
	uint8_t *data;
	unsigned tail, live, off;
	int e;
	if (allocate) {
		if ((e = v4_dir_page(tx, d, db, 0x5800, true, &data)))
			return e;
		be32enc(data, V4_DATA);
		v4_unused(data, 16, BS - 16);
		if (db == pages) {
			memmove(best - 2, best, 2 * pages);
			best -= 2;
			be32enc(leaf + BS - 4, ++d->pages);
		}
		d->data_blocks++;
	} else if (converted && db == 0)
		data = converted;
	else if ((e = v4_dir_page(tx, d, db, 0x5800, false, &data)))
		return e;
	if (be32dec(data) != V4_DATA)
		return EIO;
	if ((e = v4_scan_dir(fs, data, BS, &tail, &live, NULL)))
		return e;
	if (!allocate && be16dec(data + 6) != be16dec(best + 2 * db))
		return EIO;
	if ((e = v4_place(fs, data, BS, cn, ino, d->entry_type, &off)))
		return e;
	be16enc(best + 2 * db, be16dec(data + 6));
	uint8_t *r = leaf + 16 + 8 * used;
	be32enc(r, name_hash(cn));
	be32enc(r + 4, (db * BS + off) / 8);
	qsort(leaf + 16, used + 1, 8, v4_hashcmp);
	be16enc(leaf + 12, used + 1);
	be16enc(leaf + 14, 0);
	return 0;
}

static int
v4_block_insert(struct v4_tx *tx, struct v4_directory *d, uint8_t *p,
		struct componentname *cn, uint64_t ino, uint8_t *index)
{
	struct volume *fs = tx->fs;
	unsigned nr = be32dec(p + BS - 8), stale = be32dec(p + BS - 4);
	if (be32dec(p) != V4_BLOCK || nr > (BS - 24) / 8 || stale > nr)
		return EIO;
	unsigned tail, live, off;
	int e = v4_scan_dir(fs, p, BS - 8 - 8 * nr, &tail, &live, index);
	if (e || (nr && live != nr - stale))
		return EIO;
	unsigned end = BS - 8 - 8 * (live + 1);
	if (tail <= end) {
		v4_unused(p, tail, end - tail);
		unsigned scratch;
		if ((e = v4_scan_dir(fs, p, end, &tail, &scratch, NULL)))
			return e;
		if (be16dec(p + 6) >= v4_entry_size(fs, cn->cn_namelen)) {
			if ((e = v4_place(fs, p, end, cn, ino, d->entry_type, &off)))
				return e;
			be32enc(index + live * 8, name_hash(cn));
			be32enc(index + live * 8 + 4, off / 8);
			qsort(index, live + 1, 8, v4_hashcmp);
			memcpy(p + end, index, 8 * (live + 1));
			be32enc(p + BS - 8, live + 1);
			be32enc(p + BS - 4, 0);
			return 0;
		}
	}
	/* Move the index to the directory leaf address space. Reclaim the
	 * previous index and trailer as free bytes in data block zero. */
	uint8_t *leaf;
	if ((e = v4_dir_page(tx, d, DA_ROOT, 0x6800, true, &leaf)))
		return e;
	for (unsigned j = 0; j < tx->count; j++)
		if (tx->item[j].data == p)
			tx->item[j].type = 0x5800;
	be32enc(p, V4_DATA);
	v4_unused(p, tail, BS - tail);
	if ((e = v4_scan_dir(fs, p, BS, &tail, &live, index)))
		return e;
	be16enc(leaf + 8, V4_LEAF1);
	be16enc(leaf + 12, live);
	memcpy(leaf + 16, index, live * 8);
	be32enc(leaf + BS - 4, 1);
	be16enc(leaf + BS - 6, be16dec(p + 6));
	d->indices = 1;
	return v4_leaf_insert(tx, d, leaf, p, cn, ino);
}

/* Insert only the new mappings into the mutable inode root and its
 * selected external BMAP branches. No whole-tree rewrite or fixed
 * total extent limit is needed. The ordinary V4 BMAP split routine
 * updates low keys, sibling pointers and inode block counts. */
static int
v4_dir_commit_mappings(struct v4_tx *tx, struct v4_directory *directory,
    uint8_t *inode_bytes)
{
	struct v4_extent *records = g_malloc((V4_BMAP_CAP + 1) * sizeof(*records), M_WAITOK);
	int error = 0;
	for (unsigned index = 0; index < directory->count; index++) {
		struct v4_extent extent = directory->ext[index];
		struct v4_branch branch = {0};
		if ((error = v4_branch_read(tx, directory->inode, inode_bytes, &branch,
		    extent.off, records)))
			break;
		unsigned count = branch.old_record_count, slot = 0;
		while (slot < count && records[slot].off < extent.off)
			slot++;
		if ((slot && records[slot - 1].off + records[slot - 1].len > extent.off) ||
		    (slot < count && extent.off + extent.len > records[slot].off)) {
			error = EIO;
			break;
		}
		memmove(records + slot + 1, records + slot, (count - slot) * sizeof(*records));
		records[slot] = extent;
		struct v4_tree tree = {.branch = &branch};
		error = v4_encode(tx, &tree, directory->inode, inode_bytes, records,
		    count + 1, (uint64_t)directory->pages * BS);
		if (error)
			break;
	}
	g_free(records);
	return error;
}

/* Linux may use a single LeafN as the fixed root until it splits.
 * Select the correct log buffer type from either the private image or
 * the validated home block, before v4_get enforces type identity. */
static int
v4_node_root_page(struct v4_tx *tx, struct v4_directory *directory, uint8_t **out)
{
	uint64_t disk;
	unsigned run, magic = 0;
	int error = v4_dir_mapping(directory, DA_ROOT, &disk, &run);
	if (error || !disk)
		return error ? error : EIO;
	for (unsigned slot = 0; slot < tx->count; slot++)
		if (tx->item[slot].sector == disk * 8 &&
		    tx->item[slot].bytes == BS) {
			magic = be16dec(tx->item[slot].data + 8);
			break;
		}
	if (!magic) {
		uint8_t *page;
		if ((error = read_block(tx->fs, disk, &page)))
			return error;
		magic = be16dec(page + 8);
		g_free(page);
	}
	if (magic != V4_NODE && magic != V4_LEAFN)
		return EOPNOTSUPP;
	return v4_dir_page(tx, directory, DA_ROOT,
	    magic == V4_NODE ? 0x7800 : 0x7000, false, out);
}

static int
v4_dir_insert(struct v4_tx *tx, struct node *n, uint8_t *ip, struct componentname *cn,
	      uint64_t ino, unsigned entry_type)
{
	struct volume *fs = tx->fs;
	struct v4_directory d = {.fs = fs, .inode = n, .transaction = tx,
	    .home = n->ino >> (fs->aglog + fs->inoplog), .entry_type = entry_type};
	/* A large BMAP or an inode root near its capacity uses incremental
	 * mapping updates. Small and local forks keep the existing encoder. */
	unsigned root_entries = be16dec(n->data + V4_CORE + 2);
	d.incremental = n->data[5] == BTREE &&
	    (be16dec(n->data + V4_CORE) > 1 || root_entries >= V4_MAX_LEAVES ||
	     root_entries >= (n->forklen - 4) / 16 || n->count > V4_MAX_RECS);
	bool local = n->data[5] == LOCAL;
	if (local) {
		int e = v4_insert(fs, n, cn, ip, ino, entry_type);
		if (e != EOPNOTSUPP)
			return e;
	} else if (!n->size || n->size % BS || n->size > (uint64_t)DA_ROOT * BS ||
		   !n->count || (!d.incremental && n->count > V4_MAX_RECS))
		return EOPNOTSUPP;
	d.capacity = (d.incremental ? 0 : n->count) + V4_DA_DEPTH + 4;
	d.ext = malloc(d.capacity * sizeof(*d.ext), M_XRO, M_WAITOK);
	uint8_t *p;
	int e = 0;
	bool node = false;
	if (local) {
		d.pages = d.data_blocks = 1;
		if ((e = v4_dir_page(tx, &d, 0, 0x5000, true, &p)) ||
		    (e = v4_expand_local(fs, n, p)))
			goto done;
	} else if (d.incremental) {
		d.pages = n->size / BS;
		/* Discover individual mappings on demand. The fixed root can
		 * be a DA node or an unsplit LeafN. */
		if ((e = v4_node_root_page(tx, &d, &p)))
			goto done;
		node = true;
	} else {
		d.count = n->count;
		if ((e = v4_read_tree_staged(fs, tx, n, &d.tree, d.ext)))
			goto done;
		d.pages = n->size / BS;
		uint64_t logical_end = 0;
		uint64_t directory_inode_block;
		if (physical(fs, n->ino >> fs->inoplog, &directory_inode_block)) {
			e = EIO;
			goto done;
		}
		/* Separate logical data, DA and XD2F address spaces. The
		 * summary count is not the highest logical summary page. */
		for (unsigned i = 0; i < d.count; i++) {
			struct v4_extent *extent = d.ext + i;
			uint64_t end = extent->off + extent->len;
			if (extent->unwritten || extent->off < logical_end ||
			    (directory_inode_block >= extent->disk &&
			     directory_inode_block - extent->disk < extent->len)) {
				e = EIO;
				goto done;
			}
			for (unsigned leaf = 0; leaf < d.tree.count; leaf++) {
				uint64_t block = d.tree.disk[leaf];
				if (block >= extent->disk && block - extent->disk < extent->len) {
					e = EIO;
					goto done;
				}
			}
			if (end <= d.pages)
				d.data_blocks += extent->len;
			else if (extent->off >= DA_ROOT && end <= V4_FREE_DB)
				d.indices += extent->len;
			else if (extent->off >= V4_FREE_DB &&
			    end <= V4_FREE_DB + howmany(d.pages, V4_FREE_CAP))
				d.summaries += extent->len;
			else {
				e = EOPNOTSUPP;
				goto done;
			}
			logical_end = end;
		}
		node = d.summaries != 0;
		if (!d.data_blocks || !v4_dir_mapped(&d, 0) ||
		    (d.indices && !v4_dir_mapped(&d, DA_ROOT)) ||
		    (!node && (d.indices > 1 ||
		      (!d.indices && (d.pages != 1 || d.data_blocks != 1)))) ||
		    (node && !d.indices) ||
		    be64dec(ip + 64) != (uint64_t)d.data_blocks + d.indices + d.summaries + d.tree.count) {
			e = EIO;
			goto done;
		}
		/* No directory extent may duplicate another physical range. */
		struct v4_extent *sorted = g_malloc(d.count * sizeof(*sorted), M_WAITOK);
		memcpy(sorted, d.ext, d.count * sizeof(*sorted));
		qsort(sorted, d.count, sizeof(*sorted), v4_by_disk);
		for (unsigned i = 1; i < d.count; i++)
			if (sorted[i].disk < sorted[i - 1].disk + sorted[i - 1].len)
				e = EIO;
		g_free(sorted);
		if (e)
			goto done;
		e = node ? v4_node_root_page(tx, &d, &p) :
		    v4_dir_page(tx, &d, d.indices ? DA_ROOT : 0,
		    d.indices ? 0x6800 : 0x5000, false, &p);
		if (e)
			goto done;
	}
	if (node)
		e = v4_node_insert(tx, &d, p, cn, ino);
	else if (d.indices)
		e = v4_leaf_insert(tx, &d, p, NULL, cn, ino);
	else {
		uint8_t *index = g_malloc(BS, M_WAITOK);
		e = v4_block_insert(tx, &d, p, cn, ino, index);
		g_free(index);
	}
	if (!e && d.mapping_error)
		e = d.mapping_error;
	if (!e && d.changed) {
		if (d.incremental)
			e = v4_dir_commit_mappings(tx, &d, ip);
		else
			e = v4_encode(tx, &d.tree, n, ip, d.ext, d.count, (uint64_t)d.pages * BS);
	}
done:
	free(d.ext, M_XRO);
	return e;
}
