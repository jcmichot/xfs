/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Retire a V5 data fork in a single namespace transaction. Indexed
 * directories have high logical offsets; BMAP pages and data can be in
 * different allocation groups. Validate the entire fork before staging
 * any allocator updates, and never free only a prefix of a victim.
 */
#define RETIRE_EXTENTS 2048U
#define RETIRE_UNWRITTEN (1ULL << 61)
#define RETIRE_BMAP_PAGES 128U
#define RETIRE_GROUPS 32U
#define RETIRE_DIR_PAGES 8192U

struct retire_extent {
	uint64_t logical, disk;
	unsigned length;
};

struct retire_walk {
	struct retire_extent *extents;
	unsigned count, allocated, records, metadata;
	uint64_t previous_end, blocks;
	/* Independent sibling chains at each external BMAP level. */
	uint64_t last[9], next[9];
};

struct retire_directory {
	struct changes *groups;
	unsigned count;
	uint64_t released;
};

/* A retiring directory must have no live hash entries except dot and
 * dotdot. These addresses are in eight-byte directory units. */
static int
retire_hashes(const uint8_t *entries, unsigned count, unsigned stale,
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
		unsigned bit = address == 8 ? 1 : address == 10 ? 2 : 0;
		uint32_t expected_hash = address == 8 ? '.' : ('.' << 7) ^ '.';
		if (!bit || (*dot_mask & bit) || be32dec(entry) != expected_hash)
			return EIO;
		*dot_mask |= bit;
		live++;
	}
	return live == count - stale ? 0 : EIO;
}

static int
retire_data_check(const uint8_t *data, unsigned end, uint64_t logical,
    uint64_t child, uint64_t parent)
{
	unsigned live = 0;
	if (end < 64 || end > BS || end % 8)
		return EIO;
	for (unsigned offset = 64; offset < end;) {
		const uint8_t *entry = data + offset;
		bool unused = be16dec(entry) == 0xffff;
		unsigned length;
		if (unused)
			length = be16dec(entry + 2);
		else {
			if (end - offset < 16 || !entry[8] || !be64dec(entry))
				return EIO;
			length = roundup2(12U + entry[8], 8);
		}
		if (length < 8 || length % 8 || length > end - offset ||
		    be16dec(entry + length - 2) != offset)
			return EIO;
		if (!unused) {
			live++;
			if (logical || offset > 80)
				return ENOTEMPTY;
			if (offset == 64) {
				if (be64dec(entry) != child || entry[8] != 1 ||
				    entry[9] != '.' || entry[10] != XFT_DIR)
					return EIO;
			} else if (offset == 80) {
				if (be64dec(entry) != parent || entry[8] != 2 ||
				    entry[9] != '.' || entry[10] != '.' ||
				    entry[11] != XFT_DIR)
					return EIO;
			} else
				return EIO;
		}
		offset += length;
	}
	return live == (logical ? 0U : 2U) ? 0 : EIO;
}

static bool
retire_mapped(const struct retire_extent *extents, unsigned count,
    uint64_t logical)
{
	for (unsigned i = 0; i < count; i++)
		if (logical >= extents[i].logical &&
		    logical - extents[i].logical < extents[i].length)
			return true;
	return false;
}

/* Read an extent record without touching its data. Logical offsets
 * in this driver are in filesystem blocks, not disk sectors. */
static int
retire_record(struct volume *fs, struct retire_walk *walk,
    const uint8_t *record, bool directory, uint64_t pages)
{
	if (walk->records >= walk->count)
		return EIO;
	struct retire_extent *extent = &walk->extents[walk->records];
	uint64_t key = be64dec(record);
	uint64_t logical = (key & INT64_MAX) >> 9;
	unsigned length = be64dec(record + 8) & 0x1fffff;
	uint64_t end = logical + length;
	if ((directory && key >> 63) || !length || logical < walk->previous_end ||
	    extent_physical(fs, record, &extent->disk))
		return EIO;
	if (directory && ((!walk->records && logical) ||
	    (end > pages &&
	    !(logical >= DA_ROOT && end <= FREE_DB) &&
	    !(logical >= FREE_DB && end <= FREE_DB + howmany(pages, DA_BESTS)))))
		return EIO;
	/* The reverse-map offset carries an unwritten bit independently
	 * of the BMAP record's state bit. Keep it when checking ownership. */
	extent->logical = logical | (key >> 63 ? RETIRE_UNWRITTEN : 0);
	extent->length = length;
	walk->previous_end = end;
	walk->records++;
	return 0;
}

/* Walk every child of a compact inode root or external long-format
 * BMAP node. Verify the child minimum and complete sibling chains;
 * descending level and bounded page count also prevent cycles. */
static int
retire_bmap(struct volume *fs, struct node *node, struct retire_walk *walk,
    const uint8_t *keys, unsigned level, unsigned nr, unsigned capacity,
    bool directory, uint64_t pages)
{
	if (!level || level > 9 || !nr || nr > capacity)
		return EIO;
	for (unsigned i = 0; i < nr; i++) {
		uint64_t key = be64dec(keys + 8 * i);
		uint64_t ptr = be64dec(keys + 8 * (capacity + i)), disk;
		if ((i && key <= be64dec(keys + 8 * (i - 1))) ||
		    physical(fs, ptr, &disk) || !disk)
			return EIO;
		if (walk->count + walk->metadata >= walk->allocated)
			return EOPNOTSUPP;
		/* Reject a repeated metadata block before descending. */
		for (unsigned j = 0; j < walk->metadata; j++)
			if (walk->extents[walk->count + j].disk == disk)
				return EIO;
		unsigned child_level = level - 1;
		uint8_t *p;
		int error = read_block(fs, disk, &p);
		if (error)
			return error;
		unsigned child_count = be16dec(p + 6);
		uint64_t left = be64dec(p + 8), right = be64dec(p + 16);
		if (be32dec(p) != 0x424d4133 || be16dec(p + 4) != child_level ||
		    !child_count || child_count > BM_LIMIT ||
		    !valid_crc(p, BS, 64) || be64dec(p + 24) != disk * 8 ||
		    memcmp(p + 40, fs->uuid, 16) || be64dec(p + 56) != node->ino ||
		    left != walk->last[child_level] ||
		    (left != UINT64_MAX && walk->next[child_level] != ptr) ||
		    (child_level ? be64dec(p + 72) :
		    (be64dec(p + 72) & INT64_MAX) >> 9) != key) {
			g_free(p);
			return EIO;
		}
		walk->last[child_level] = ptr;
		walk->next[child_level] = right;
		walk->extents[walk->count + walk->metadata++] =
		    (struct retire_extent){.logical = BM_OWNER, .disk = disk, .length = 1};
		if (child_level)
			error = retire_bmap(fs, node, walk, p + 72, child_level,
			    child_count, BM_LIMIT, directory, pages);
		else
			for (unsigned j = 0; !error && j < child_count; j++)
				error = retire_record(fs, walk, p + 72 + 16 * j,
				    directory, pages);
		g_free(p);
		if (error)
			return error;
	}
	return 0;
}

/* Collect disjoint data extents and their BMAP metadata. Verify
 * all reverse owners, the complete extent count and di_nblocks. */
static int
retire_fork_check(struct volume *fs, struct node *node, bool directory,
    struct retire_walk *walk)
{
	uint64_t pages = node->size / BS;
	if (!node->count || node->count > RETIRE_EXTENTS ||
	    (directory && (!node->size || node->size % BS || pages > DA_ROOT)))
		return EOPNOTSUPP;
	int error = 0;
	walk->count = node->count;
	if (node->data[5] == EXTENTS) {
		if (walk->count > node->forklen / 16)
			return EIO;
		for (unsigned i = 0; !error && i < walk->count; i++)
			error = retire_record(fs, walk, node->data + CORE + 16 * i,
			    directory, pages);
	} else if (node->data[5] == BTREE) {
		if (node->forklen < 20)
			return EIO;
		for (unsigned i = 0; i < nitems(walk->last); i++)
			walk->last[i] = walk->next[i] = UINT64_MAX;
		error = retire_bmap(fs, node, walk, node->data + CORE + 4,
		    be16dec(node->data + CORE), be16dec(node->data + CORE + 2),
		    (node->forklen - 4) / 16, directory, pages);
		for (unsigned i = 0; !error && i < nitems(walk->next); i++)
			if (walk->next[i] != UINT64_MAX)
				error = EIO;
	} else
		return EOPNOTSUPP;
	if (error)
		return error;
	if (walk->records != walk->count)
		return EIO;
	for (unsigned i = 0; i < walk->count + walk->metadata; i++) {
		struct retire_extent *extent = &walk->extents[i];
		error = owner_check(fs, extent->disk, extent->length,
		    node->ino, extent->logical);
		if (error)
			return error;
		for (unsigned j = 0; j < i; j++)
			if (extent->disk < walk->extents[j].disk + walk->extents[j].length &&
			    walk->extents[j].disk < extent->disk + extent->length)
				return EIO;
		if (extent->length > fs->blocks - walk->blocks)
			return EIO;
		walk->blocks += extent->length;
	}
	if (walk->blocks != be64dec(node->data + 64))
		return EIO;
	if (directory && walk->blocks > RETIRE_DIR_PAGES)
		return EOPNOTSUPP;
	return 0;
}

/* Validate all directory metadata before releasing any allocation. The
 * preceding fork walk already checked the data and BMAP reverse owners. */
static int
retire_directory_check(struct volume *fs, struct node *node,
    uint64_t parent, struct retire_extent *extents, unsigned extent_count)
{
	uint64_t pages = node->size / BS;
	unsigned dot_mask = 0;
	bool block_format = false, index_root = false;
	int error = 0;
	for (unsigned i = 0; !error && i < extent_count; i++) {
		struct retire_extent *extent = &extents[i];
		for (unsigned j = 0; !error && j < extent->length; j++) {
			uint64_t logical = extent->logical + j, disk = extent->disk + j;
			uint8_t *data;
			error = read_block(fs, disk, &data);
			if (error)
				break;
			if (logical < pages || logical >= FREE_DB) {
				if (!valid_crc(data, BS, 4) || be64dec(data + 8) != disk * 8 ||
				    memcmp(data + 24, fs->uuid, 16) ||
				    be64dec(data + 40) != node->ino)
					error = EIO;
				else if (logical < pages) {
					uint32_t magic = be32dec(data);
					unsigned end = BS, count = 0, stale = 0;
					if (magic == 0x58444233 && !logical && pages == 1) {
						count = be32dec(data + BS - 8);
						stale = be32dec(data + BS - 4);
						if (count > (BS - 64 - 8) / 8 || stale > count)
							error = EIO;
						else
							end = BS - 8 - count * 8;
						block_format = true;
					} else if (magic != 0x58444433)
						error = EIO;
					if (!error)
						error = retire_data_check(data, end, logical, node->ino, parent);
					if (!error && block_format)
						error = retire_hashes(data + end, count, stale, &dot_mask);
				} else {
					unsigned valid = be32dec(data + 52), used = be32dec(data + 56);
					uint64_t first = (logical - FREE_DB) * DA_BESTS;
					if (block_format || be32dec(data) != DIR_FREE ||
					    be32dec(data + 48) != first || first >= pages ||
					    valid > DA_BESTS || valid > pages - first || used > valid)
						error = EIO;
					unsigned live = 0;
					for (unsigned slot = 0; !error && slot < valid; slot++) {
						unsigned best = be16dec(data + 64 + 2 * slot);
						if (best != UINT16_MAX) {
							if (best > BS - 64 || best % 8)
								error = EIO;
							live++;
						}
					}
					if (!error && live != used)
						error = EIO;
				}
			} else {
				unsigned magic = be16dec(data + 8), count = be16dec(data + 56);
				unsigned stale_or_level = be16dec(data + 58);
				if (block_format || !valid_crc(data, BS, 12) ||
				    be64dec(data + 16) != disk * 8 ||
				    memcmp(data + 32, fs->uuid, 16) ||
				    be64dec(data + 48) != node->ino || count > (BS - 64) / 8)
					error = EIO;
				else if (magic == DA_NODE) {
					if (!count || !stale_or_level || stale_or_level > 8)
						error = EIO;
					for (unsigned slot = 0; !error && slot < count; slot++) {
						const uint8_t *record = data + 64 + slot * 8;
						unsigned pointer = be32dec(record + 4);
						if ((slot && be32dec(record) < be32dec(record - 8)) ||
						    pointer <= DA_ROOT || pointer >= FREE_DB ||
						    pointer == logical ||
						    !retire_mapped(extents, extent_count, pointer))
							error = EIO;
					}
				} else if (magic == DA_LEAF1 || magic == DA_LEAFN) {
					if (magic == DA_LEAF1) {
						unsigned bests = be32dec(data + BS - 4);
						if (logical != DA_ROOT || bests > (BS - 68) / 2 ||
						    64 + count * 8 > BS - 4 - bests * 2)
							error = EIO;
					}
					if (!error)
						error = retire_hashes(data + 64, count, stale_or_level, &dot_mask);
				} else
					error = EIO;
				if (logical == DA_ROOT)
					index_root = true;
			}
			g_free(data);
		}
	}
	if (!error && (dot_mask != 3 || (!block_format && !index_root)))
		error = EIO;
	return error;
}

/* Prepare an allocation-group snapshot with the supported roots and
 * reverse-map path. Take root addresses from the validated Linux AGF,
 * not the original mkfs positions. BNO and CNT must still be leaves. */
static int
retire_group(struct volume *fs, struct changes *group,
    const struct retire_extent *extents, unsigned count, uint64_t owner)
{
	uint64_t base = group->base;
	unsigned ag = base / fs->agsize;
	unsigned length = MIN((uint64_t)fs->agsize, fs->blocks - base);
	int error;
	if ((error = read_block(fs, 0, &group->ag)) ||
	    (base && (error = read_block(fs, base, &group->other))))
		return error;
	uint8_t *agf = (base ? group->other : group->ag) + 512;
	unsigned height = be32dec(agf + 36);
	if (!valid_crc(group->ag, 512, 224) || !valid_crc(agf, 512, 216) ||
	    be32dec(agf) != 0x58414746 || be32dec(agf + 8) != ag ||
	    be32dec(agf + 12) != length || memcmp(agf + 64, fs->uuid, 16))
		return EIO;
	if (be32dec(agf + 28) != 1 || be32dec(agf + 32) != 1 ||
	    !height || height > 16)
		return EOPNOTSUPP;
	if (!agf_roots(group, agf, length))
		return EIO;
	if ((error = read_block(fs, base + group->bno_root, &group->bno)) ||
	    (error = read_block(fs, base + group->cnt_root, &group->cnt)) ||
	    (error = read_block(fs, base + group->rmap_root, &group->rmap)))
		return error;
	if (!leaf_ok(fs, group->bno, base + group->bno_root, 0x41423342) ||
	    !leaf_ok(fs, group->cnt, base + group->cnt_root, 0x41423343))
		return EIO;
	struct ranges ranges __attribute__((cleanup(ranges_cleanup))) = {0};
	if ((error = read_ranges(group, agf, &ranges, fs->agsize)))
		return error;
	group->shrink = true;
	/* A directory's extents can span different RMAP leaves. Reuse the
	 * checked height-two editor when the entire tree fits the bounded
	 * journal window. For deeper/larger trees the targeted path remains
	 * available if all of the owners happen to be in the same leaf. */
	group->flatten_rmap = height == 2 && be32dec(agf + 80) <= 49;
	for (unsigned i = 0; i < count; i++)
		if (extents[i].disk / fs->agsize == ag) {
			group->rm_target = extents[i].disk - base;
			break;
		}
	if ((error = rm_stage(fs, group, agf)))
		return error;
	/* Reverse maps may combine adjacent BMAP pages (or neighboring
	 * data extents). Return the whole record only if every block is
	 * covered by the disjoint, validated fork. */
	uint64_t expected = 0, returned = 0;
	for (unsigned i = 0; i < count; i++)
		if (extents[i].disk / fs->agsize == ag)
			expected += extents[i].length;
	for (unsigned slot = 0; slot < be16dec(group->rmap + 6);) {
		const uint8_t *record = group->rmap + 56 + slot * 24;
		uint64_t disk = base + be32dec(record), flags = be64dec(record + 16);
		unsigned len = be32dec(record + 4);
		uint64_t covered = 0;
		if (be64dec(record + 8) != owner) {
			slot++;
			continue;
		}
		for (unsigned i = 0; i < count; i++) {
			const struct retire_extent *extent = &extents[i];
			if (extent->disk < disk || extent->disk - disk >= len)
				continue;
			uint64_t delta = extent->disk - disk;
			if (extent->length > len - delta ||
			    (flags == BM_OWNER ? extent->logical != BM_OWNER :
			    extent->logical != flags + delta))
				return EIO;
			covered += extent->length;
		}
		if (!covered) {
			slot++;
			continue;
		}
		if (covered != len)
			return EOPNOTSUPP;
		error = drop_owner(group, &ranges, disk, len, owner, flags);
		if (error)
			return error;
		returned += len;
		/* drop_owner shifted the next record into this slot. */
	}
	if (returned != expected)
		return EOPNOTSUPP;
	if (!returned || be64dec(group->ag + 144) > fs->blocks - returned)
		return EIO;
	be64enc(group->ag + 144, be64dec(group->ag + 144) + returned);
	write_ranges(group, agf, &ranges);
	return rm_finish(fs, group, agf);
}

static int
prepare_fork_retirement(struct volume *fs, struct node *node,
    uint64_t parent, bool directory, struct retire_directory *retired)
{
	if (!node->count || node->count > RETIRE_EXTENTS)
		return EOPNOTSUPP;
	struct retire_walk walk = {.allocated = node->count +
	    (node->data[5] == BTREE ? RETIRE_BMAP_PAGES : 0)};
	walk.extents = g_malloc(walk.allocated * sizeof(*walk.extents),
	    M_WAITOK | M_ZERO);
	int error = retire_fork_check(fs, node, directory, &walk);
	if (!error && directory)
		error = retire_directory_check(fs, node, parent, walk.extents,
		    walk.count);
	if (error)
		goto out;
	unsigned count = walk.count + walk.metadata;
	unsigned capacity = MIN(count, RETIRE_GROUPS);
	retired->groups = g_malloc(capacity * sizeof(*retired->groups),
	    M_WAITOK | M_ZERO);
	for (unsigned i = 0; i < count; i++) {
		uint64_t base = walk.extents[i].disk / fs->agsize * fs->agsize;
		unsigned group = 0;
		while (group < retired->count && retired->groups[group].base != base)
			group++;
		if (group == retired->count) {
			if (group == capacity) {
				error = EOPNOTSUPP;
				goto out;
			}
			retired->groups[group].base = base;
			retired->count++;
			error = retire_group(fs, &retired->groups[group],
			    walk.extents, count, node->ino);
			if (error)
				goto out;
		}
	}
	retired->released = walk.blocks;
out:
	g_free(walk.extents);
	return error;
}

static unsigned
retired_regions(const struct retire_directory *retired)
{
	unsigned regions = 0;
	for (unsigned i = 0; i < retired->count; i++) {
		const struct changes *group = &retired->groups[i];
		regions += 8 + 2 * group->fl_dirty + 2 * group->changed;
	}
	return regions;
}

static void
drop_retired_directory(struct volume *fs, struct retire_directory *retired,
    int error)
{
	for (unsigned i = 0; i < retired->count; i++) {
		struct changes *group = &retired->groups[i];
		/* The common namespace commit owns the final AG0 superblock. */
		if (group->ag)
			g_free(group->ag);
		group->ag = NULL;
		release_changes(fs, *group, error);
	}
	if (retired->groups)
		g_free(retired->groups);
}
