/* SPDX-License-Identifier: BSD-2-Clause */
/* Free space uses two leaf roots. Regular-file growth can split
 * the reverse map and mapping tree within a single transaction. */
#define RMAP_MAX ((BS - 56) / 24)
#define RM_FANOUT ((BS - 56) / 44)
struct rm_child {
	unsigned slot;
	uint8_t *page;
	uint64_t disk;
	bool dirty;
};
struct bm_frame {
	uint8_t *page, *peer;
	uint64_t disk, peer_disk;
	bool dirty;
};
struct da_buffer {
	uint8_t *p;
	uint64_t disk;
	unsigned type, bytes;
};
struct changes {
	/* Directory growth whose caller logs all changed RMAP children. */
	bool directory_page;
	/* Leaf1 promotion allocates a LeafN and a free-space page together;
	 * finish the reverse map only after separating their logical keys. */
	bool directory_pair;
	/* New remote symlink: the inode is still a free slot on disk.
	 * Stage its first block without publishing the inode page. */
	bool new_inode;
	uint64_t avoid_base;
	/* Directory page reservations share the BMAP and allocator commit. */
	struct da_buffer *reserve;
	unsigned reserved;
	struct bm_frame path[19]; /* levels 1..9, adjacent pages 10..18 */
	unsigned slot[10];
	uint64_t upper;
	bool punch;
	bool root_dirty;
	bool cow;
	unsigned cow_index, leaf_count;
	uint8_t *ref;
	uint64_t ref_disk;
	uint8_t *bm, *right;
	struct rm_child *rm;
	uint64_t right_disk, pair;
	unsigned children, changed, rm_height, rm_target;
	/* Explicit AGF root addresses for Linux-created trees. Zero
	 * retains the native fixed-position allocator's original layout. */
	unsigned bno_root, cnt_root, rmap_root;
	bool fl_dirty;
	bool flatten_rmap; /* Bounded height-2 RMAP rewrite during file trim. */
	unsigned rm_capacity;
	uint64_t bm_disk;
	uint8_t *ag, *bno, *cnt, *rmap, *page;
	uint64_t iblock, base;
	uint8_t *other;
	bool convert, shrink, hole, noalloc;
	uint64_t logical;
	unsigned second;
	uint64_t newsize;
};

static unsigned
rmap_root_block(const struct changes *changes)
{
	return changes->rmap_root ? changes->rmap_root : 5;
}

static unsigned
bno_root_block(const struct changes *changes)
{
	return changes->bno_root ? changes->bno_root : 1;
}

static unsigned
cnt_root_block(const struct changes *changes)
{
	return changes->cnt_root ? changes->cnt_root : 2;
}

/* A Linux AG may retain a promoted root at a different block even
 * after shrinking back to one leaf. All mutation paths must use the
 * checked AGF addresses, not the native formatter's initial layout. */
static bool
agf_roots(struct changes *c, const uint8_t *agf, unsigned length)
{
	unsigned bno = be32dec(agf + 16), cnt = be32dec(agf + 20);
	unsigned rmap = be32dec(agf + 24);
	if (!bno || bno >= length || !cnt || cnt >= length ||
	    !rmap || rmap >= length || bno == cnt || bno == rmap || cnt == rmap)
		return false;
	c->bno_root = bno;
	c->cnt_root = cnt;
	c->rmap_root = rmap;
	return true;
}

static bool
rmap_child_block(const struct changes *changes, unsigned block,
    unsigned ag_length)
{
	/* Block 5 can be a child after Linux promotes the original root. */
	return block >= 5 && block < ag_length &&
	    block != rmap_root_block(changes) &&
	    block != bno_root_block(changes) &&
	    block != cnt_root_block(changes);
}

static void seal_block(uint8_t *p, unsigned len, unsigned off)
{
	le32enc(p + off, 0);
	le32enc(p + off, ~calculate_crc32c(~0U, p, len));
}

/* Log the modified prefix of a metadata buffer as a bitmap of 128-byte
 * regions. Only contiguous prefixes are emitted by this allocator. */
static uint8_t *log_prefix(uint8_t *p, uint32_t tid, uint64_t sector,
			   unsigned sectors, unsigned flags, const uint8_t *src,
			   unsigned bytes)
{
	p = xw_op(p, tid, 24, 0);
	le16enc(p, 0x123c);
	le16enc(p + 2, 2);
	le16enc(p + 4, flags);
	le16enc(p + 6, sectors);
	le64enc(p + 8, sector);
	le32enc(p + 16, 1);
	le32enc(p + 20, bytes == BS ? UINT32_MAX : (1U << (bytes / 128)) - 1);
	p = xw_op(p + 24, tid, bytes, 0);
	memcpy(p, src, bytes);
	return p + bytes;
}

#include "chain.inc"
/* Finalize an XFS transaction. The caller
 * owns the home buffers and must reserve space before staging data. */
static int finish_transaction(struct volume *fs, uint8_t *h, uint8_t *p,
			      uint32_t tid, unsigned regions)
{
	unsigned pos = fs->next, sectors = fs->logblocks * 8;
	if (!fs->cycle || fs->cycle >= 0xfeedbabd || sectors < 136 ||
	    pos >= sectors) {
		g_free(h);
		return ENOSPC;
	}
	uint64_t lsn = ((uint64_t)fs->cycle << 32) | pos;
	uint8_t *d = h + 512;
	p = xw_op(p, tid, 0, 2);
	bool multi = p - d > 64512 || fs->chain;
#ifdef XFS_TEST_CHAIN
	multi = multi || p - d > CHAIN_PAYLOAD;
#endif
	if (multi) {
		int err = chain_emit(fs, d, p - d, regions + 3, tid);
		g_free(h);
		return err;
	}
	unsigned length = roundup2((unsigned)(p - d), 512);
	/* The extended cycle array consumes a second header sector.
	 * Allocate a separate record so callers need no extra staging slack. */
	unsigned payload = p - d;
#ifdef XFS_TEST_EXTENDED
	/* Exercise the sector boundary with deterministic padding. */
	if (fs->stop_after)
		length = MAX(length, 40960U);
#endif
	if (fs->replay && be32dec(fs->replay + 12) > length &&
	    be32dec(fs->replay + 12) <= 64512 &&
	    !(be32dec(fs->replay + 12) % 512))
		length = be32dec(fs->replay + 12);
	unsigned heads = length > 32768 ? 2 : 1;
	if (heads == 2) {
		uint8_t *wide = g_malloc(length + 1024, M_WAITOK | M_ZERO);
		memcpy(wide + 1024, d, payload);
		g_free(h);
		h = wide;
		d = h + 1024;
		be32enc(h + 512, fs->cycle + (pos + 1 >= sectors));
	}
	unsigned total = length + heads * 512;
	be32enc(h, 0xfeedbabe);
	be32enc(h + 4, fs->cycle);
	be32enc(h + 8, 2);
	be32enc(h + 12, length);
	be64enc(h + 16, lsn);
	be64enc(h + 24, lsn);
	be32enc(h + 36, fs->prev);
	be32enc(h + 40, regions + 3);
	be32enc(h + 300, 1);
	memcpy(h + 304, fs->log_uuid, 16);
	be32enc(h + 320, heads * 32768);
	for (unsigned j = 0; j < length / 512; j++) {
		memcpy(j < 64 ? h + 44 + 4 * j : h + 516 + 4 * (j - 64),
		       d + j * 512, 4);
		/* Linux stamps each sector with its physical cycle before CRC.
		 */
		be32enc(d + j * 512, fs->cycle + (pos + heads + j >= sectors));
	}
	uint32_t crc = calculate_crc32c(~0U, h, 328);
	if (heads == 2)
		crc = calculate_crc32c(crc, h + 512, 260);
	le32enc(h + 32, ~calculate_crc32c(crc, d, length));
	if (fs->replay) {
		bool same = be32dec(fs->replay + 12) == length &&
			    !memcmp(fs->replay, h, total);
		g_free(h);
		if (!same)
			return EIO;
		fs->prev = pos;
		fs->next = (pos + total / 512) % sectors;
		fs->cycle += fs->next <= pos;
		return 0;
	}
	int e = g_io_flush(fs->cp);
	unsigned first = MIN(total, (sectors - pos) * 512);
	if (!e)
		e = g_write_data(fs->cp, fs->logbase * BS + (uint64_t)pos * 512,
				 h, first);
	if (!e && first < total)
		e = g_write_data(fs->cp, fs->logbase * BS, h + first,
				 total - first);
	if (!e)
		e = g_io_flush(fs->cp);
	g_free(h);
	if (e)
		return e;
	fs->prev = pos;
	fs->next = (pos + total / 512) % sectors;
	fs->cycle += fs->next <= pos;
	fs->logged = true;
#ifndef XFS_TEST_PARTIAL
	if (fs->stop_after) {
		printf("xfs: layout COMMIT durable, stopping before home "
		       "writes\n");
		return EIO;
	}
#endif
	return 0;
}

/* File deletion shares these log items with truncation. */
static uint8_t *log_trees(uint8_t *p, uint32_t tid, struct changes *c)
{
	uint8_t *group = c->base ? c->other : c->ag;
	if (c->fl_dirty)
		p = log_prefix(p, tid, c->base * 8 + 3, 1, 0x3000, group + 1536,
			       512);
	/* Grow logged prefixes with the number of records. Include a
	 * vacated slot on shrink, capped at the end of the leaf. */
	unsigned rb =
	    MIN(BS, roundup2(56 + 24U * (1 + be16dec(c->rmap + 6)), 128));
	p = log_prefix(p, tid, (c->base + rmap_root_block(c)) * 8, 8, 0x2000, c->rmap,
		       c->pair ? BS : MAX(rb, 1024U));
	if (c->pair)
		for (unsigned i = 0; i < c->children; i++)
			if (c->rm[i].dirty)
				p = log_prefix(
				    p, tid, c->rm[i].disk * 8, 8, 0x2000,
				    c->rm[i].page,
				    roundup2(
					be16dec(c->rm[i].page + 4)
					    ? BS
					    : 56 + 24 * be16dec(c->rm[i].page +
								6),
					128));
	if (!c->convert) {
		unsigned bytes = MIN(BS, MAX(256U,
		    roundup2(56 + 8U * (1 + be16dec(c->bno + 6)), 128)));
		p = log_prefix(p, tid, (c->base + bno_root_block(c)) * 8, 8, 0x2000, c->bno,
			       bytes);
		p = log_prefix(p, tid, (c->base + cnt_root_block(c)) * 8, 8, 0x2000, c->cnt,
			       bytes);
		p = log_prefix(p, tid, c->base * 8 + 1, 1, 0x2800, group + 512,
			       128);
	}
	return p;
}
static int write_trees(struct volume *fs, struct changes *c, uint64_t lsn)
{
	int e;
	uint8_t *group = c->base ? c->other : c->ag;
	if (c->pair)
		for (unsigned i = 0; i < c->children; i++) {
			if (!c->rm[i].dirty)
				continue;
			be64enc(c->rm[i].page + 24, lsn);
			seal_block(c->rm[i].page, BS, 52);
			if ((e = g_write_data(fs->cp, c->rm[i].disk * BS,
					      c->rm[i].page, BS)))
				return e;
		}
	uint8_t *tree[] = {c->rmap, c->bno, c->cnt};
	unsigned blocks[] = {rmap_root_block(c), bno_root_block(c), cnt_root_block(c)};
	for (unsigned i = 0; i < (c->convert ? 1U : 3U); i++) {
		be64enc(tree[i] + 24, lsn);
		seal_block(tree[i], BS, 52);
		if ((e = g_write_data(fs->cp, (c->base + blocks[i]) * BS,
				      tree[i], BS)))
			return e;
	}
	if (!c->convert) {
		if (c->fl_dirty) {
			uint8_t *fl = group + 1536;
			be64enc(fl + 24, lsn);
			seal_block(fl, 512, 32);
			if ((e = g_write_data(fs->cp, c->base * BS + 1536, fl,
					      512)))
				return e;
		}
		be64enc(group + 512 + 208, lsn);
		seal_block(group + 512, 512, 216);
		if (c->base && (e = g_write_data(fs->cp, c->base * BS + 512,
						 group + 512, 512)))
			return e;
	}
	return 0;
}
static uint8_t *creation_item(uint8_t *, uint32_t, uint8_t *, uint64_t, unsigned);

/* Allocation metadata shared by file growth and allocating renames.
 * The inode page belongs to the caller, including shared parent pages. */
static uint8_t *log_growth(uint8_t *p, uint32_t tid, struct changes *c)
{
	p = log_trees(p, tid, c);
	if (c->ref)
		p = log_prefix(p, tid, c->ref_disk * 8, 8, 0x2000, c->ref, BS);
	if (c->right)
		p = log_prefix(p, tid, c->right_disk * 8, 8, 0x2000, c->right,
			       BS);
	if (c->bm)
		p = log_prefix(p, tid, c->bm_disk * 8, 8, 0x2000, c->bm,
			       roundup2(72 + 16 * be16dec(c->bm + 6), 128));
	if (!c->convert)
		p = log_prefix(p, tid, 0, 1, 0x9000, c->ag, 384);
	return p;
}

static int write_growth(struct volume *fs, struct changes *c, uint64_t lsn)
{
	int e;
	if (c->ref) {
		be64enc(c->ref + 24, lsn);
		seal_block(c->ref, BS, 52);
		if ((e = g_write_data(fs->cp, c->ref_disk * BS, c->ref, BS)))
			return e;
	}
	if (c->right) {
		be64enc(c->right + 32, lsn);
		seal_block(c->right, BS, 64);
		if ((e = g_write_data(fs->cp, c->right_disk * BS, c->right,
				      BS)))
			return e;
	}
	if (c->bm) {
		be64enc(c->bm + 32, lsn);
		seal_block(c->bm, BS, 64);
		if ((e = g_write_data(fs->cp, c->bm_disk * BS, c->bm, BS)))
			return e;
	}
	if ((e = write_trees(fs, c, lsn)))
		return e;
	if (!c->convert) {
		be64enc(c->ag + 240, lsn);
		seal_block(c->ag, 512, 224);
		if ((e = g_write_data(fs->cp, 0, c->ag, c->base ? 512 : 1024)))
			return e;
	}
	return 0;
}
/* Data is stable before the metadata commit. Until all home writes
 * complete, Linux may replay this entire transaction from the log. */
static int layout_commit(struct volume *fs, struct changes *c, uint8_t *ip)
{
	unsigned pos = fs->next, tid = 0x0b000000U + pos;
	uint64_t lsn = ((uint64_t)fs->cycle << 32) | pos;
	unsigned extra = 0;
	for (unsigned i = 1; i <= 18; i++)
		extra += c->path[i].dirty + (c->path[i].peer != NULL);
	uint8_t *h = g_malloc(
		    (12 + c->reserved * 2 + extra * 2 + 2 * c->changed) * BS,
		    M_WAITOK),
		*d = h + 512;
	memset(h, 0, (12 + c->reserved * 2 + extra * 2 + 2 * c->changed) * BS);
	unsigned regions =
	    2 * c->reserved + 2 * c->fl_dirty + 2 * extra + (c->ref ? 2 : 0) +
	    2 * c->changed + (c->right ? 2 : 0) + (c->convert ? 5 : 13) +
	    (c->bm ? 2 : 0) -
	    (!be64dec(ip + 24) || (c->leaf_count && !c->root_dirty));
	uint8_t *p = xw_op(d, tid, 0, 1);
	p = xw_op(p, tid, 16, 0);
	memcpy(p, "NART", 4);
	le32enc(p + 4, 40);
	le32enc(p + 8, tid);
	le32enc(p + 12, regions);
	p = creation_item(p + 16, tid, ip, c->iblock,
			  c->root_dirty	  ? 72 + 16 * be16dec(ip + CORE + 2)
			  : c->leaf_count ? 0
			  : c->right	  ? 104
			  : c->bm	  ? 88
					  : 16 * be64dec(ip + 24));
	p = log_growth(p, tid, c);
	for (unsigned i = 1; i <= 18; i++) {
		struct bm_frame *f = &c->path[i];
		if (f->dirty)
			p = log_prefix(p, tid, f->disk * 8, 8, 0x2000, f->page,
				       BS);
		if (f->peer)
			p = log_prefix(p, tid, f->peer_disk * 8, 8, 0x2000,
				       f->peer, BS);
	}
	for (unsigned i = 0; i < c->reserved; i++) {
		struct da_buffer *z = &c->reserve[i];
		p = log_prefix(p, tid, z->disk * 8, 8, z->type, z->p, z->bytes);
	}
	int e = finish_transaction(fs, h, p, tid, regions);
	if (e)
		return e;
	for (unsigned i = 0; i < c->reserved; i++) {
		struct da_buffer *z = &c->reserve[i];
		bool data = z->type == 0x5800 || z->type == 0x6000;
		be64enc(z->p + (data ? 16 : 24), lsn);
		seal_block(z->p, BS, data ? 4 : 12);
		if ((e = g_write_data(fs->cp, z->disk * BS, z->p, BS)))
			return e;
	}
#ifdef XFS_TEST_PARTIAL
	if (fs->stop_after) {
		(void)g_io_flush(fs->cp);
		printf("xfs: stopped after %u directory home writes before "
		       "allocator checkpoint\n",
		       c->reserved);
		return EIO;
	}
#endif
	be64enc(ip + 112, lsn);
	seal_block(ip, 512, 100);
	for (unsigned i = 1; i <= 18; i++) {
		struct bm_frame *f = &c->path[i];
		for (unsigned j = 0; j < 2; j++) {
			uint8_t *q = j ? f->peer : (f->dirty ? f->page : NULL);
			if (!q)
				continue;
			be64enc(q + 32, lsn);
			seal_block(q, BS, 64);
			e = g_write_data(
			    fs->cp, (j ? f->peer_disk : f->disk) * BS, q, BS);
			if (e)
				return e;
		}
	}
	if ((e = write_growth(fs, c, lsn)))
		return e;
	e = g_write_data(fs->cp, c->iblock * BS, c->page, BS);
	return e ? e : g_io_flush(fs->cp);
}

static bool leaf_ok(struct volume *fs, uint8_t *p, uint64_t block,
		    uint32_t magic)
{
	return be32dec(p) == magic && !be16dec(p + 4) &&
	       be64dec(p + 8) == UINT64_MAX && be64dec(p + 16) == block * 8 &&
	       !memcmp(p + 32, fs->uuid, 16) &&
	       be32dec(p + 48) == block / fs->agsize && valid_crc(p, BS, 52);
}

#include "space.inc"
#include "cow.inc"
#include "rmapwrite.inc"
#include "bmapwrite.inc"
#include "deep.inc"
#include "balance.inc"
#include "dirpunch.inc"
#include "agselect.inc"
/* The caller holds the per-volume update lock. Work on private copies
 * and make them visible to metadata readers only after the commit. */
static int layout_prepare(struct volume *fs, struct node *n, struct changes *c,
			  unsigned add, uint8_t **out, uint64_t *target)
{
	int e;
	if (!fs->cycle || fs->cycle >= 0xfeedbabd || fs->logblocks < 17 ||
	    fs->next >= fs->logblocks * 8)
		return ENOSPC;
	if ((e = physical(fs, n->ino >> 3, &c->iblock)) || c->iblock < 16 ||
	    c->iblock % fs->agsize < 16 ||
	    (e = owner_check(fs, c->iblock, 1, (uint64_t)-7, 0)))
		return EOPNOTSUPP;
	/* Stage the external leaf before looking up the final extent.
	 * For sparse files EOF and allocated block counts differ. */
	bool file = (be16dec(n->data + 2) & S_IFMT) == S_IFREG;
	bool symlink = (be16dec(n->data + 2) & S_IFMT) == S_IFLNK;
	bool tree_rmap = file || symlink || (c->reserve && c->punch) || (c->directory_page &&
	    (add == 1 || (c->directory_pair && add == 2)) && !c->reserve && !c->shrink && !c->cow &&
	    (be16dec(n->data + 2) & S_IFMT) == S_IFDIR);
	if (file && !c->cow && !c->hole && !c->shrink && n->size && n->count &&
	    be64dec(n->data + 64) != howmany(n->size, BS) &&
	    !(be16dec(n->data + 90) & 2)) {
		c->hole = true;
		c->logical = howmany(n->size, BS);
	}
	bool edge = false;
	if ((file || c->reserve) && n->data[5] == BTREE) {
		unsigned roots = be16dec(n->data + CORE + 2);
		if (n->forklen < 20 || !roots || roots > (n->forklen - 4) / 16)
			return EIO;
		edge = c->reserve || c->punch || be16dec(n->data + CORE) > 1 ||
		       (c->hole && n->count >= BM_LIMIT) ||
		       (c->shrink && (roots > 2 || n->count > 2 * BM_LIMIT));
	}
	if (edge) {
		if ((e = deep_leaf(fs, n, c, add)))
			return e;
	} else if (file && !c->cow &&
		   (n->data[5] == BTREE || n->count >= n->forklen / 16) &&
		   (!c->shrink || n->data[5] == BTREE)) {
		if ((e = bm_stage(fs, n, c)))
			return e;
		if (!c->hole && !c->shrink) {
			c->hole = true;
			c->logical = howmany(n->size, BS);
		}
	}
	if (n->data[5] == BTREE && !c->bm)
		return EOPNOTSUPP;
	/* Keep an existing fork in its group so that a later truncate
	 * remains a single-AG transaction. For a new file, rotate the first
	 * choice and search every full-size group with supported AGF roots. */
	uint64_t local_count = c->leaf_count ? c->leaf_count : n->count;
	uint64_t first = n->ino % fs->agcount;
	if (n->count) {
		const uint8_t *record = (c->bm ? c->bm + 72 : n->data + CORE) +
		    16 * (c->cow ? c->cow_index : local_count - 1);
		uint64_t physical_start;
		if (extent_physical(fs, record, &physical_start))
			return EIO;
		first = physical_start / fs->agsize;
	}
	/* Keep directory data and hash pages in separate full AGs so
	 * both can grow contiguously even with alternating insertions.
	 * Keep AG0 available for aligned inode chunks. Ordinary files
	 * still fall back to any supported group on a small volume. */
	/* Four-AG images also have room for separate directory streams.
	 * Interleaving directory blocks with AG0 inode chunks can exhaust
	 * the reverse-map leaf even with a large free tail. */
	if (fs->agcount >= 4) {
		if ((be16dec(n->data + 2) & S_IFMT) == S_IFDIR)
			first = (c->hole && c->logical >= DA_ROOT) ? 2 : 1;
		else if (fs->agcount >= 8 && !n->count)
			first = 3 + n->ino % (fs->agcount - 3);
	}
	/* Prefer the inode AG for a new file outside AG0. This keeps
	 * large Linux directory trees out of the initial data allocation. */
	if (file && !n->count && c->iblock >= fs->agsize)
		first = c->iblock / fs->agsize;
	if (c->reserve) {
		first = fs->agcount - 1;
		/* Use the preceding full AG if the final group is truncated. */
		if (first && fs->blocks % fs->agsize)
			first--;
	}
	if (c->reserve && c->punch) {
		uint64_t disk;
		if (map_block(fs, n, c->logical, &disk) || !disk)
			return EIO;
		first = disk / fs->agsize;
		c->rm_target = disk % fs->agsize;
	}
	bool search = !n->count || (c->reserve && !c->punch);
	if (first >= fs->agcount)
		return EIO;
	if ((e = read_block(fs, 0, &c->ag)))
		return e;
	uint8_t *group = NULL;
	unsigned groupno = 0, group_length = 0;
	for (unsigned step = 0; step < (search ? fs->agcount : 1); step++) {
		groupno = (first + step) % fs->agcount;
		c->base = (uint64_t)groupno * fs->agsize;
		if (c->new_inode && c->base == c->avoid_base)
			continue;
		/* The last AG can be shorter than the nominal stride. */
		group_length = MIN((uint64_t)fs->agsize, fs->blocks - c->base);
		if (group_length < 16)
			continue;
		if (c->base && (e = read_block(fs, c->base, &c->other)))
			return e;
		group = c->base ? c->other : c->ag;
		uint8_t *hdr = group + 512;
		if (be32dec(hdr) != 0x58414746 || be32dec(hdr + 12) != group_length ||
		    be32dec(hdr + 8) != groupno || !valid_crc(hdr, 512, 216) ||
		    memcmp(hdr + 64, fs->uuid, 16) || !agf_roots(c, hdr, group_length))
			return EIO;
		if (search && c->reserve) {
			bool usable;
			if ((e = reservation_group(fs, c, hdr, add, &usable)))
				return e;
#ifdef XFS_TEST_AG
			if (!step)
				usable = false;
#endif
			if (usable) {
#ifdef XFS_TEST_AG
				printf("xfs: allocation fallback AG %u to %u\n",
				       (unsigned)first, groupno);
#endif
				break;
			}
		} else if (!search ||
			   (be32dec(hdr + 56) > add &&
			    be32dec(hdr + 28) == 1 && be32dec(hdr + 32) == 1 &&
			    (be32dec(hdr + 36) == 1 ||
			     (tree_rmap && be32dec(hdr + 36) > 1 &&
			      be32dec(hdr + 36) <= 16))))
			break;
		if (c->other)
			g_free(c->other);
		c->other = NULL;
		group = NULL;
	}
	if (!group)
		return ENOSPC;
	uint8_t *a = group + 512;
	if (be32dec(a + 28) != 1 || be32dec(a + 32) != 1 ||
	    !be32dec(a + 36) || be32dec(a + 36) > 16 ||
	    (!tree_rmap && be32dec(a + 36) != 1))
		return EOPNOTSUPP;
	if ((e = read_block(fs, c->base + bno_root_block(c), &c->bno)) ||
	    (e = read_block(fs, c->base + cnt_root_block(c), &c->cnt)) ||
	    (e = read_block(fs, c->base + rmap_root_block(c), &c->rmap)) ||
	    (e = read_block(fs, c->iblock, &c->page)))
		return e;
	uint8_t *ip = c->page + (n->ino % 8) * 512;
	if (!valid_crc(ip, 512, 100) ||
	    (c->new_inode ? (be16dec(ip) != 0x494e || ip[4] != 3 ||
	     be16dec(ip + 2) || be64dec(ip + 152) != n->ino ||
	     memcmp(ip + 160, fs->uuid, 16)) : memcmp(n->data, ip, 512)) ||
	    !valid_crc(c->ag, 512, 224) || !valid_crc(a, 512, 216) ||
	    be32dec(a) != 0x58414746 || be32dec(a + 8) != groupno ||
	    be32dec(a + 12) != group_length ||
	    be32dec(a + 16) != bno_root_block(c) ||
	    be32dec(a + 20) != cnt_root_block(c) ||
	    be32dec(a + 24) != rmap_root_block(c) ||
	    be32dec(a + 28) != 1 || be32dec(a + 32) != 1 ||
	    (!tree_rmap && be32dec(a + 36) != 1) ||
	    !leaf_ok(fs, c->bno, c->base + bno_root_block(c), 0x41423342) ||
	    !leaf_ok(fs, c->cnt, c->base + cnt_root_block(c), 0x41423343) ||
	    (!tree_rmap && !leaf_ok(fs, c->rmap, c->base + rmap_root_block(c), 0x524d4233)))
		return EIO;
	if (c->new_inode)
		memcpy(ip, n->data, 512);
	c->rm_capacity = RMAP_MAX;
	struct ranges ranges __attribute__((cleanup(ranges_cleanup))) = {0};
	if ((e = read_ranges(c, a, &ranges, fs->agsize)))
		return e;
	/* Select the free interval before descending. A simultaneous BMAP
	 * split also needs a tail owner, so keep that transaction on the tail.
	 */
	unsigned allocation_index = ranges.count - 1;
	if (file && !c->shrink && !c->cow && !c->convert &&
	    ((c->hole && c->leaf_count && c->leaf_count < BM_LIMIT) ||
	     (!c->bm && n->data[5] == EXTENTS && n->count < n->forklen / 16)) &&
	    be32dec(a + 36) > 1) {
		for (unsigned k = 0; k + 1 < ranges.count; k++) {
			if (ranges.item[k].start >= 24 &&
			    ranges.item[k].length >= add) {
				allocation_index = k;
				c->rm_target = ranges.item[k].start;
				break;
			}
		}
	}
	if ((file || symlink) && c->shrink && !c->punch && n->count && !c->leaf_count &&
	    be32dec(a + 36) > 1) {
		const uint8_t *records = c->bm ? c->bm + 72 : n->data + CORE;
		uint64_t disk;
		if (extent_physical(fs, records + 16 * (local_count - 1), &disk))
			return EIO;
		if (disk >= c->base && disk - c->base < group_length)
			c->rm_target = disk - c->base;
	}
	c->flatten_rmap = file && c->shrink && !c->reserve &&
	    be32dec(a + 36) == 2 && be32dec(a + 80) <= 49;
	if (tree_rmap && (e = rm_stage(fs, c, a)))
		return e;
	struct interval *tail = ranges.item + ranges.count - 1;
	unsigned free_start = tail->start, avail = tail->length;
	unsigned nr = be16dec(c->rmap + 6);
	if (!nr || nr > c->rm_capacity || (be64dec(ip + 120) & 24) != 24 ||
	    be64dec(ip + 24) != n->count)
		return EOPNOTSUPP;
	uint64_t used = n->data[5] == LOCAL ? 0 : howmany(n->size, BS);
	if (c->cow || c->hole || c->shrink)
		used = be64dec(ip + 64);
	uint8_t *fork = c->bm ? c->bm + 72 : ip + CORE;
	uint8_t *last =
	    fork +
	    (n->count ? 16 * (c->cow ? c->cow_index : local_count - 1) : 0);
	uint64_t l = n->count ? be64dec(last) : 0,
		 b = n->count ? be64dec(last + 8) : 0;
	unsigned len = b & 0x1fffff;
	uint64_t phys = 0;
	if (n->count && extent_physical(fs, last, &phys))
		return EIO;
	c->convert = l == (1ULL << 63);
	unsigned position = local_count;
	uint64_t logical = used;
	if (c->hole || c->shrink) {
		/* Count allocated blocks independently from logical offsets. */
		uint64_t total = 0;
		uint64_t end = 0;
		for (unsigned i = 0; i < local_count; i++) {
			uint8_t *ex = fork + 16 * i;
			uint64_t key = be64dec(ex), start = key >> 9;
			unsigned length = be64dec(ex + 8) & 0x1fffff;
			if (key >> 63 || (key & 511) || !length || start < end)
				return EOPNOTSUPP;
			end = start + length;
			total += length;
			if (c->hole) {
				if (start >= c->logical + add)
					position = MIN(position, i);
				else if (end > c->logical)
					return EOPNOTSUPP;
			}
		}
		if ((!c->leaf_count &&
		     total + (c->right_disk ? 2 : n->data[5] == BTREE) !=
			 used) ||
		    avail <= add)
			return EOPNOTSUPP;
		logical = c->logical;
		/* Directory data and LeafN blocks are inserted before higher
		 * address regions. Compare the immediate predecessor, not the
		 * last mapping (usually the free-space block). Extend its rmap
		 * and extent together when both address ranges are adjacent. */
		if (c->hole && position && position < n->count &&
		    (be16dec(ip + 2) & S_IFMT) == S_IFDIR) {
			last = fork + 16 * (position - 1);
			l = be64dec(last);
			b = be64dec(last + 8);
			len = b & 0x1fffff;
			if (extent_physical(fs, last, &phys))
				return EIO;
		}
	} else if (c->convert) {
		if (n->count != 1 || n->size || add > len || phys < c->base ||
		    phys + len > c->base + free_start)
			return EFBIG;
	} else if ((l >> 63) || (l & 511) ||
		   (!c->cow && (l >> 9) + len != used) ||
		   be64dec(ip + 64) != used || avail <= add)
		return EFBIG;
	uint8_t *match = NULL;
	for (unsigned i = 0; i < nr; i++) {
		uint8_t *r = c->rmap + 56 + i * 24;
		unsigned start = be32dec(r), count = be32dec(r + 4);
		if (!count || start >= free_start || count > free_start - start)
			return EIO;
		for (unsigned k = 0; k < ranges.count; k++) {
			struct interval z = ranges.item[k];
			if (start < z.start + z.length &&
			    z.start < start + count)
				return EIO;
		}
		if (n->count && c->base + start == phys && count == len &&
		    be64dec(r + 8) == n->ino &&
		    be64dec(r + 16) == (c->convert ? (1ULL << 61) : (l >> 9)))
			match = r;
	}
	if (c->shrink) {
		if (c->convert)
			return EOPNOTSUPP;
		if ((e = c->reserve && c->punch
			     ? dir_punch(fs, n, c, &ranges, ip)
			 : c->punch	 ? punch_record(fs, c, &ranges, ip)
			 : c->leaf_count ? edge_trim(fs, c, &ranges, ip)
					 : trim_fork(fs, c, &ranges, ip, used)))
			return e;
		write_ranges(c, a, &ranges);
	} else if (c->convert) {
		if (!match)
			return EIO;
		*target = phys;
		be64enc(match + 16, 0);
		be32enc(match + 4, add);
		be64enc(last, 0);
		extent_store(fs, last, phys, add);
		if (add < len) {
			if (nr >= c->rm_capacity || n->forklen < 32)
				return ENOSPC;
			/* Split the unwritten extent and its reverse mapping in
			 * lockstep. */
			uint8_t *next = match + 24;
			memmove(next + 24, next,
				(c->rmap + 56 + nr * 24) - next);
			be32enc(next, phys - c->base + add);
			be32enc(next + 4, len - add);
			be64enc(next + 8, n->ino);
			be64enc(next + 16, (1ULL << 61) | add);
			be16enc(c->rmap + 6, nr + 1);
			be64enc(last + 16, (1ULL << 63) | ((uint64_t)add << 9));
			extent_store(fs, last + 16, phys + add, len - add);
			be64enc(ip + 24, 2);
		} else
			be16enc(ip + 90, be16dec(ip + 90) & ~2U);
	} else {
		/* Prefer a returned interior range for the first extent. Keep
		 * small metadata-adjacent ranges below block 24 untouched. */
		unsigned index = allocation_index;
		if (!n->count && !c->rm_height) {
			for (unsigned k = 0; k + 1 < ranges.count; k++)
				if (ranges.item[k].start >= 24 &&
				    ranges.item[k].length >= add) {
					index = k;
					break;
				}
		}
		struct interval *chosen = ranges.item + index;
		free_start = chosen->start;
		*target = c->base + free_start;
		if (c->cow) {
			/* Reserve before returning private fragments to avoid
			 * merging them with the space being allocated. */
			if (chosen->length <= add)
				return ENOSPC;
			chosen->start += add;
			chosen->length -= add;
			if ((e = cow_remap(fs, c, a, ip, match, phys - c->base,
					   len, free_start, &ranges)))
				return e;
		} else if (n->count && phys + len == *target &&
			   (l >> 9) + len == logical) {
			if (!match)
				return EIO;
			/* A carry into the startblock field would redirect data. */
			if (add > 0x1fffffU - len)
				return EFBIG;
			be32enc(match + 4, len + add);
			be64enc(last + 8, b + add);
		} else {
			if (nr == c->rm_capacity ||
			    local_count >=
				(c->bm ? ((file || c->reserve) ? 2 * BM_LIMIT
							       : BM_LIMIT)
				       : n->forklen / 16))
				return ENOSPC;
			/* Insert the owner record in physical order even when
			 * reusing a hole before the final allocated block. */
			unsigned idx = 0;
			while (idx < nr &&
			       be32dec(c->rmap + 56 + idx * 24) < free_start)
				idx++;
			uint8_t *r = c->rmap + 56 + idx * 24,
				*ex = fork + 16 * position;
			memmove(ex + 16, ex, 16 * (local_count - position));
			memmove(r + 24, r, 24 * (nr - idx));
			be32enc(r, free_start);
			be32enc(r + 4, add);
			be64enc(r + 8, n->ino);
			be64enc(r + 16, logical);
			be16enc(c->rmap + 6, nr + 1);
			be64enc(ex, (uint64_t)logical << 9);
			extent_store(fs, ex, *target, add);
			be64enc(ip + 24, n->count + 1);
		}
		if (be64dec(c->ag + 144) < add)
			return EIO;
		be64enc(c->ag + 144, be64dec(c->ag + 144) - add);
		if (!c->cow) {
			chosen->start += add;
			chosen->length -= add;
			if (!chosen->length) {
				memmove(chosen, chosen + 1,
					(ranges.count - index - 1) *
					    sizeof(*chosen));
				ranges.count--;
			}
		}
		write_ranges(c, a, &ranges);
		be64enc(ip + 64, c->cow ? used : used + add);
	}
	be64enc(ip + 104, be64dec(ip + 104) + 1);
	struct timespec t;
	nanotime(&t);
	uint64_t stamp =
	    ((uint64_t)t.tv_sec + 2147483648ULL) * 1000000000 + t.tv_nsec;
	be64enc(ip + 40, stamp);
	be64enc(ip + 48, stamp);
	if (c->leaf_count) {
		if (!c->shrink && be64dec(ip + 24) > n->count) {
			if (!position)
				update_minimum(c, ip);
			if (c->leaf_count == BM_LIMIT) {

				if ((e = read_ranges(c, a, &ranges,
						     fs->agsize)) ||
				    (e = split_leaf(fs, c, &ranges, ip)))
					return e;
				write_ranges(c, a, &ranges);
			} else
				be16enc(c->bm + 6, c->leaf_count + 1);
		}
	} else if ((file || (c->directory_page && !c->directory_pair)) && c->bm &&
	    (e = bm_finish(fs, n, c, ip, ip)))
		return e;
	if (tree_rmap && !c->directory_pair && (e = rm_finish(fs, c, a)))
		return e;
	*out = ip;
	return 0;
}

static void release_changes(struct volume *fs, struct changes c, int e)
{
	for (unsigned i = 1; i <= 18; i++) {
		struct bm_frame *f = &c.path[i];
		for (unsigned j = 0; j < 2; j++) {
			uint8_t *q = j ? f->peer : f->page;
			if (!q)
				continue;
			uint64_t b = j ? f->peer_disk : f->disk;
			if (e || (!j && !f->dirty))
				g_free(q);
			else
				drop_line(publish(
				    fs->cache,
				    &fs->cache
					 ->meta[(b ^ (b >> 9)) % META_LINES],
				    b, BS, q));
		}
	}
	if (c.rm) {
		for (unsigned i = 0; i < c.children; i++) {
			struct rm_child *child = &c.rm[i];
			if (!child->page)
				continue;
			if (e || !child->dirty)
				g_free(child->page);
			else {
				uint64_t b = child->disk;
				drop_line(publish(
				    fs->cache,
				    &fs->cache
					 ->meta[(b ^ (b >> 9)) % META_LINES],
				    b, BS, child->page));
			}
		}
		g_free(c.rm);
	}
	uint8_t *pages[] = {c.ref, c.right, c.bm,   c.ag,   c.bno,
			    c.cnt, c.rmap,  c.page, c.other};
	uint64_t blocks[] = {c.ref_disk, c.right_disk, c.bm_disk,
			     0,		 c.base + bno_root_block(&c), c.base + cnt_root_block(&c),
			     c.base + rmap_root_block(&c), c.iblock,     c.base};
	for (unsigned i = 0; i < nitems(pages); i++)
		if (pages[i]) {
			if (e)
				g_free(pages[i]);
			else {
				uint64_t b = blocks[i];
				struct line **slot =
				    &fs->cache
					 ->meta[(b ^ (b >> 9)) % META_LINES];
				drop_line(
				    publish(fs->cache, slot, b, BS, pages[i]));
			}
		}
}
static int layout_write(struct vnode *vp, struct uio *u)
{
	struct volume *fs = VOL(vp);
	struct node *n = NODE(vp);
	if (n->pending || u->uio_offset != n->size ||
	    u->uio_resid > 1024 * 1024 || !u->uio_resid)
		return EFBIG;
	unsigned bytes = u->uio_resid;
	unsigned off = n->size % BS, prefix = off ? BS - off : 0;
	if (bytes <= prefix)
		return EINVAL;
	unsigned rounded = roundup2(bytes - prefix, BS);
	struct changes c = {0};
	uint8_t *buf = g_malloc(rounded, M_WAITOK), *ip = NULL, *old = NULL;
	uint64_t target = 0;
	uint64_t prev = 0;
	int e = 0;
	memset(buf, 0, rounded);
	if (prefix) {
		uint64_t logical = n->size / BS;
		if (map_block(fs, n, logical, &prev) || !prev ||
		    owner_check(fs, prev, 1, n->ino, logical))
			e = EIO;
		if (!e)
			e = read_block(fs, prev, &old);
		if (!e)
			e = uiomove(old + off, prefix, u);
	}
	if (!e)
		e = uiomove(buf, bytes - prefix, u);
	if (!e)
		e = vinvalbuf(vp, 0, 0, 0);
	sx_xlock(&fs->inode_lock);
	if (!e)
		e = fs->failed
			? EIO
			: layout_prepare(fs, n, &c, rounded / BS, &ip, &target);
	if (!e) {
		be64enc(ip + 56, n->size + bytes);
		if (old)
			e = g_write_data(fs->cp, prev * BS, old, BS);
		unsigned limit =
		    MIN(maxphys, vp->v_mount->mnt_iosize_max) & ~(BS - 1);
		if (!limit)
			e = EINVAL;
		for (unsigned j = 0; !e && j < rounded; j += limit)
			e = g_write_data(fs->cp, (uint64_t)target * BS + j,
					 buf + j, MIN(limit, rounded - j));
		if (!e)
			e = layout_commit(fs, &c, ip);
		if (e)
			fs->failed = true;
	}
	if (!e) {
		n->size = be64dec(ip + 56);
		n->count = be64dec(ip + 24);
		memcpy(n->data, ip, 512);
		fs->freeblocks = be64dec(c.ag + 144);
	}
	release_changes(fs, c, e);
	sx_xunlock(&fs->inode_lock);
	if (old)
		g_free(old);
	g_free(buf);
	if (!e)
		vnode_pager_setsize(vp, n->size);
	return e;
}
